import json
import logging
import threading

from everest.testing.core_utils.common import close_mqtt_client
from everest.testing.core_utils.everest_core import EverestCore
from everest.testing.core_utils.sim_registry import (
    EvControllerDriver,
    NoSimulatorError,
    SimRegistry,
)

from everest.testing.core_utils.controller.test_controller_interface import TestController


log = logging.getLogger(__name__)

# Bound on establishing the MQTT session. Generous: this is a local broker,
# and the cost of being wrong is a hard failure, not a retry.
_BROKER_CONNECT_TIMEOUT_S = 10.0

_SESSION_ENDED = {"Unplugged", "Disabled", "Done", "NoCommonMode", "Faulted"}

_PAYMENT_OPTION_MAP = {
    "contract": "Contract",
    "externalpayment": "EIM",
    "external_payment": "EIM",
    "eim": "EIM",
}


def _normalize_payment_option(payment_type: str) -> str:
    """Normalize the caller's payment spelling for CarProfile.payment."""
    key = payment_type.strip().lower()
    try:
        return _PAYMENT_OPTION_MAP[key]
    except KeyError as e:
        raise ValueError(
            f"unknown payment_type {payment_type!r}; expected one of "
            f"{sorted(set(_PAYMENT_OPTION_MAP.values()))} (case-insensitive)"
        ) from e


def _basic_ac(phases):
    return {"protocols": ["IEC61851"], "services": ["AC"], "payment": ["EIM"],
            "ac": {"max_current_a": 32, "max_charge_power_w": 22080, "charging_current_a": 32, "phases": phases}}


def _iso_profile(protocol, service, payment):
    return {"protocols": [protocol], "services": [service], "payment": [_normalize_payment_option(payment)]}


class EverestTestController(TestController):

    def __init__(self,
                 everest_core: EverestCore
                 ):
        self._everest_core = everest_core
        self._mqtt_client = None
        self._registry: SimRegistry | None = None
        self._fault_stop = threading.Event()
        self._fault_threads: list[threading.Thread] = []

    @property
    def _mqtt_external_prefix(self):
        return self._everest_core.mqtt_external_prefix

    def start(self, broker_connect_timeout: float = _BROKER_CONNECT_TIMEOUT_S):
        self._fault_stop.clear()
        self._registry = SimRegistry.connect(self._everest_core, broker_connect_timeout)
        self._mqtt_client = self._registry.client
        self._everest_core.start()
        self._registry.autostart()

    def stop(self, *exc_details):
        self._fault_stop.set()
        for thread in self._fault_threads:
            thread.join()
        self._fault_threads.clear()
        self._everest_core.stop()
        self._destroy_mqtt_client()

    def _require_registry(self) -> SimRegistry:
        if self._registry is None:
            raise NoSimulatorError(
                "test controller was not started, so no simulator has been "
                "discovered; call start() before driving the EV"
            )
        return self._registry

    def _car(self, connector_id: int) -> EvControllerDriver:
        """Return the driver for this connector or raise NoSimulatorError."""
        registry = self._require_registry()
        d = registry.ev_by_connector(connector_id)
        if d is None:
            raise NoSimulatorError(" ".join([self._no_instance(
                "EvController", connector_id, sorted(registry.drivers)), *registry.unresolved]))
        return d

    def _ev_drv(self, connector_id: int) -> EvControllerDriver:
        """`_car`, once the simulators can receive commands."""
        d = self._car(connector_id)
        # Wait on first use so start() can return before the probe modules connect.
        self._require_registry().require_ready()
        return d

    def _no_instance(self, module: str, connector_id: int, known: list) -> str:
        found = f" {module} instances found: {', '.join(known)}." if known else ""
        return (
            f"no {module} instance for connector_id={connector_id} in "
            f"{self._everest_core.everest_config_path}. This controller drives "
            f"EvController instances from the config.{found}"
        )

    def _world_drv(self, connector_id):
        driver = self._car(connector_id).world_driver
        self._require_registry().require_ready()
        return driver

    def _configure_and_plug(self, connector_id, patch):
        car = self._ev_drv(connector_id)
        world = self._world_drv(connector_id)
        car.reset_car()
        car.patch_car(patch)
        world.plug()

    def plug_in_default_car(self, connector_id=1):
        self._configure_and_plug(connector_id, {})

    def plug_in(self, connector_id=1):
        self._configure_and_plug(connector_id, _basic_ac(1))

    def plug_in_ac_iso(self, connector_id=1, payment_type="", iso15118_20=False):
        patch = _iso_profile("ISO15118_20" if iso15118_20 else "ISO15118_2", "AC", payment_type)
        patch["ac"] = {"charging_current_a": 16, "phases": 3}
        patch["session"] = {"departure_time_s": 86400, "e_amount_wh": 0}
        self._configure_and_plug(connector_id, patch)

    def plug_in_dc_iso(self, connector_id=1, payment_type="", energy_mode="DC", iso15118_20=False):
        service = energy_mode.strip().upper()
        if service not in ("DC", "DC_BPT"):
            raise ValueError(f"unknown energy_mode {energy_mode!r}; expected DC or dc_bpt (case-insensitive)")
        protocol = "ISO15118_20" if iso15118_20 or service == "DC_BPT" else "ISO15118_2"
        patch = _iso_profile(protocol, service, payment_type)
        patch["session"] = {"departure_time_s": 86400, "e_amount_wh": 0}
        if service == "DC_BPT":
            patch["dc"] = {"max_discharge_current_a": 300, "max_discharge_power_w": 150000,
                           "discharge_target_current_a": 5}
            patch["battery"] = {"discharge_min_soc_pct": 20}
        self._configure_and_plug(connector_id, patch)

    def plug_out(self, connector_id=1, abrupt=False):
        """Unplug. Ends an active session cleanly first; abrupt=True pulls the plug mid-session."""
        if abrupt:
            self._unplug(connector_id, abrupt=True)
            return
        drv = self._ev_drv(connector_id)
        states = drv.state_reports
        if states and states[-1]["state"] not in _SESSION_ENDED:
            self._stop_session(drv)
        self._unplug_when_released(connector_id)

    def plug_out_iso(self, connector_id=1):
        self._stop_session(self._ev_drv(connector_id))
        self._unplug_when_released(connector_id)

    def _unplug_when_released(self, connector_id):
        def released(state):
            return not state.get("inlet_locked") and state.get("inlet_lock_state", "Unlocked") == "Unlocked"

        world = self._world_drv(connector_id)
        after = world.payload_count("world_state")
        if not released(world.world_state or {}):
            world.wait_for("world_state", released, timeout=30, after=after)
        self._unplug(connector_id)

    def _unplug(self, connector_id, abrupt=False):
        """Unplug, then wait until the charger's board has reported CP A, so a plug that follows is a new session."""
        board = self._car(connector_id).charger_board
        after = board.count()
        unplugged_before = board.last() == "A"
        self._world_drv(connector_id).unplug(abrupt=abrupt).wait()
        if not unplugged_before:
            board.wait_for("A", after)

    def _stop_session(self, drv: EvControllerDriver):
        after = drv.payload_count("state")
        drv.stop_session()
        drv.query_state()
        drv.wait_for("state", lambda s: isinstance(s, dict) and s.get("state") in _SESSION_ENDED, timeout=30.0, after=after)

    def pause_session(self, connector_id=1):
        self._ev_drv(connector_id).pause_session()

    def resume_session(self, connector_id=1):
        self._ev_drv(connector_id).resume_session()

    def pause_iso_session(self, connector_id=1):
        self._ev_drv(connector_id).pause_session()

    def resume_iso_session_ac(self, connector_id=1):
        self._ev_drv(connector_id).resume_session()

    def resume_iso_session_dc(self, connector_id=1):
        self._ev_drv(connector_id).resume_session()

    def swipe(self, token, connectors=None):
        connectors = connectors if connectors is not None else [1]
        provided_token = {
            "id_token": {
                "value": token,
                "type": "ISO14443"
            },
            "authorization_type": "RFID",
            "connectors": connectors
        }
        self._mqtt_client.publish(
            f"{self._mqtt_external_prefix}everest_api/dummy_token_provider/cmd/provide", json.dumps(provided_token))

    def connect_websocket(self):
        self._mqtt_client.publish(
            f"{self._mqtt_external_prefix}everest_api/ocpp/cmd/connect", "on")

    def disconnect_websocket(self):
        self._mqtt_client.publish(
            f"{self._mqtt_external_prefix}everest_api/ocpp/cmd/disconnect", "off")

    def diode_fail(self, connector_id=1):
        # Inject under load, after authorization has allowed Charging.
        drv = self._ev_drv(connector_id)
        world = self._world_drv(connector_id)
        after = drv.payload_count("state")
        self._configure_and_plug(connector_id, _basic_ac(3))

        def inject_when_charging():
            while not self._fault_stop.is_set():
                try:
                    drv.wait_for("state", lambda state: isinstance(state, dict) and state.get("substate") == "Transfer",
                                 timeout=0.1, after=after)
                    break
                except AssertionError:
                    continue
            if not self._fault_stop.wait(5.0):
                world.inject_fault("DiodeFail")

        thread = threading.Thread(target=inject_when_charging, daemon=True)
        self._fault_threads.append(thread)
        thread.start()

    def raise_error(self, error_string="MREC6UnderVoltage", connector_id=1):
        raise_error_payload = {
            "error_type": error_string,
            "raise": "true"
        }

        self._mqtt_client.publish(
            f"{self._mqtt_external_prefix}everest_external/nodered/{connector_id}/carsim/error",
            json.dumps(raise_error_payload))

    def clear_error(self, error_string="MREC6UnderVoltage", connector_id=1):
        clear_error_payload = {
            "error_type": error_string,
            "raise": "false"
        }

        self._mqtt_client.publish(
            f"{self._mqtt_external_prefix}everest_external/nodered/{connector_id}/carsim/error",
            json.dumps(clear_error_payload))

    def publish(self, topic, payload):
        self._mqtt_client.publish(topic, payload)

    def _destroy_mqtt_client(self):
        if self._mqtt_client:
            close_mqtt_client(self._mqtt_client)
            self._mqtt_client = None
