# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest
"""
EV simulator MQTT drivers used by the test harness.

Drives EvController and EvDriverSim, in place of the carsim command DSL,
through typed m2e topics:

    everest_api/1/ev_controller/<module_id>/m2e/<command>
    everest_api/1/ev_driver_sim/<module_id>/m2e/<command>

`SimRegistry` discovers EvController and EvDriverSim instances
in a resolved everest config. Each car is indexed by a connector_id taken from
the wiring: its ev_board_support EvDriverSim, whose ev_controller is this car,
drives a board, and the connector_id of the EvseManager whose bsp is that board
is the car's.
"""

from __future__ import annotations

import json
import logging
import os
import threading
import time
from dataclasses import dataclass
from pathlib import Path
from typing import Any, Callable, Dict, List, Optional

import yaml
import paho.mqtt.client as mqtt
from paho.mqtt import __version__ as paho_mqtt_version
from everest.testing.core_utils.common import close_mqtt_client

log = logging.getLogger(__name__)


class SimNotReadyError(AssertionError):
    """The registry did not observe a heartbeat from every simulator before the deadline.

    Derives from AssertionError so a test that trips it reports as a failure
    rather than an error, and so callers already catching AssertionError around
    the driver waits keep working.
    """


class BrokerNotConnectedError(AssertionError):
    """The harness never established its MQTT session with the broker.

    Separate from SimNotReadyError: nothing is known about the simulators yet,
    because the transport the readiness proof travels on is not up.
    """


class NoSimulatorError(AssertionError):
    """The controller has no simulator instance to drive for a connector.

    Derives from AssertionError so a test that asks for a car to be plugged in
    when no car can be reached reports as a failure rather than carrying on
    against a charge point nothing is plugged into.
    """


@dataclass
class _SubInfo:
    var: str
    payloads: List[Any]


class _MqttSimDriver:
    """MQTT publishing, subscriptions and waits shared by EV simulators."""

    def __init__(self, mqtt_client, mqtt_external_prefix: str, module_id: str, *, api: str):
        self._client = mqtt_client
        self._module_id = module_id
        self._api = api
        self._base = f"{mqtt_external_prefix}everest_api/1/{api}/{module_id}"
        self._subs: Dict[str, _SubInfo] = {}
        self._observers: Dict[str, list] = {}
        self._lock = threading.Lock()

    @property
    def module_id(self) -> str:
        return self._module_id

    def _publish(self, var: str, payload: Any = None) -> None:
        topic = f"{self._base}/m2e/{var}"
        body = json.dumps({} if payload is None else payload)
        log.debug("%s publish %s %s", self._api, topic, body)
        result = self._client.publish(topic, body)
        if result.rc != mqtt.MQTT_ERR_SUCCESS:
            raise AssertionError(f"publish {topic} failed: {mqtt.error_string(result.rc)}")

    def arm(self) -> None:
        self.subscribe_var("heartbeat")

    def subscribe_var(self, var: str) -> None:
        if var in self._subs:
            return
        topic = f"{self._base}/e2m/{var}"
        info = _SubInfo(var=var, payloads=[])
        self._subs[var] = info
        self._client.subscribe(topic)
        self._client.message_callback_add(topic, self._make_on_message(info))

    def _make_on_message(self, info: _SubInfo) -> Callable[..., None]:
        def _cb(_client, _userdata, msg):
            try:
                payload = json.loads(msg.payload.decode())
            except Exception:
                payload = msg.payload
            with self._lock:
                self._record_payload(info, payload)

            for observer in list(self._observers.get(info.var, [])):
                try:
                    observer(_client, _userdata, msg)
                except Exception:
                    log.exception("simulator message observer failed")

        return _cb

    def _record_payload(self, info: _SubInfo, payload: Any) -> None:
        """Record a received payload while the subscription lock is held."""
        info.payloads.append(payload)

    def resubscribe_all(self) -> None:
        """Restore subscriptions after a broker reconnect."""
        for var in list(self._subs):
            self._client.subscribe(f"{self._base}/e2m/{var}")

    @property
    def base_e2m(self) -> str:
        return f"{self._base}/e2m"

    def payloads(self, var: str) -> List[Any]:
        self.subscribe_var(var)
        with self._lock:
            return list(self._subs[var].payloads)

    def add_message_observer(self, var: str, observer: Callable[..., None]) -> None:
        """Observe MQTT messages after recording them; callbacks must not block."""
        self._observers.setdefault(var, []).append(observer)
        self.subscribe_var(var)

    def seen_any(self, var: str) -> bool:
        """True once at least one payload has arrived on `var`."""
        info = self._subs.get(var)
        with self._lock:
            return bool(info and info.payloads)

    def payload_count(self, var: str) -> int:
        """Payloads received on `var` so far; pass as `wait_for(after=...)`."""
        info = self._subs.get(var)
        with self._lock:
            return len(info.payloads) if info else 0

    def wait_for(self, var: str, predicate: Callable[[Any], bool], timeout: float = 10.0,
                 after: int = 0) -> Any:
        """Skip the first `after` payloads and return the first match. History is retained."""
        self.subscribe_var(var)
        info = self._subs[var]
        deadline = time.time() + timeout
        seen = after
        while True:
            expired = time.time() >= deadline
            with self._lock:
                items = info.payloads[seen:]
                seen += len(items)
            for it in items:
                if predicate(it):
                    return it
            if expired:
                break
            time.sleep(0.05)
        raise AssertionError(
            f"{self._api}[{self._module_id}] timeout waiting for {var}; last seen: {info.payloads}"
        )


class ChargerBoardEvents:
    """The CP events the charger's board publishes to its EvseManager.

    The board samples CP on its own period, so a plug that follows an unplug
    too closely can hide the unplug from the charger.
    """

    def __init__(self, mqtt_client, topic: str):
        self._client = mqtt_client
        self._topic = topic
        self._events: List[str] = []
        self._changed = threading.Condition()
        self._armed = False

    def arm(self) -> None:
        if self._armed:
            return
        self._armed = True
        self._client.subscribe(self._topic)
        self._client.message_callback_add(self._topic, self._on_message)

    def resubscribe_all(self) -> None:
        if self._armed:
            self._client.subscribe(self._topic)

    def _on_message(self, _client, _userdata, msg) -> None:
        try:
            event = json.loads(msg.payload)["data"]["data"]["event"]
        except (ValueError, KeyError, TypeError):
            return
        with self._changed:
            self._events.append(event)
            self._changed.notify_all()

    def count(self) -> int:
        with self._changed:
            return len(self._events)

    def last(self) -> Optional[str]:
        with self._changed:
            return self._events[-1] if self._events else None

    def wait_for(self, event: str, after: int, timeout: float = 10.0) -> None:
        with self._changed:
            if not self._changed.wait_for(lambda: event in self._events[after:], timeout):
                raise AssertionError(f"charger board did not report {event} within {timeout:.1f}s "
                                     f"on {self._topic}; saw {self._events[after:]}")


class EvControllerDriver(_MqttSimDriver):
    """Publish-side wrapper for a single EvController module instance."""

    def __init__(self, mqtt_client, mqtt_external_prefix: str, module_id: str):
        super().__init__(mqtt_client, mqtt_external_prefix, module_id, api="ev_controller")
        self._car_command_locks = {name: threading.Lock() for name in ("patch_car", "reset_car", "set_behaviors", "force_unlock")}
        self._outstanding_commands: Dict[str, int] = {}
        self.world_driver: Optional[EvDriverSimDriver] = None
        self.charger_board: Optional[ChargerBoardEvents] = None

    def arm(self) -> None:
        """Also record the car's state and events from boot.

        EvController publishes its first state from ready(), so a subscription
        made after EVerest has started would miss it.
        """
        super().arm()
        for var in ("state", "fault", "ev_info", "command_ack"):
            self.subscribe_var(var)

    def enable(self, value: bool = True) -> None:
        self._publish("enable", value)

    def stop_session(self, payload=None) -> None:
        self._publish("stop_session", payload)

    def pause_session(self, payload=None) -> None:
        self._publish("pause_session", payload)

    def resume_session(self, payload=None) -> None:
        self._publish("resume_session", payload)

    def query_state(self) -> None:
        self._publish("query_state", {})

    @property
    def state_reports(self) -> List[Dict[str, Any]]:
        return [s for s in self.payloads("state") if isinstance(s, dict) and isinstance(s.get("state"), str)]

    def set_present_values(self, payload: Dict[str, Any]) -> None:
        self._publish("set_present_values", payload)

    def set_soc(self, soc_pct: float) -> None:
        self.patch_car({"battery": {"initial_soc_pct": soc_pct}})

    def set_behaviors(self, patch: Dict[str, Any]) -> None:
        self._car_command("set_behaviors", patch)

    def reset_car(self) -> None:
        self._car_command("reset_car", {})

    def force_unlock(self) -> None:
        self._car_command("force_unlock", {})

    def patch_car(self, patch: Dict[str, Any]) -> None:
        self._car_command("patch_car", patch)

    def _car_command(self, command: str, payload: Dict[str, Any]) -> None:
        if self.world_driver is None:
            self._publish(command, payload)
            return

        def matches(ack):
            return (isinstance(ack, dict) and ack.get("command") == command
                    and ack.get("status") in ("Accepted", "Rejected")
                    and ack.get("request_id") == payload.get("request_id"))

        with self._lock:
            self.subscribe_var("command_ack")
        with self._car_command_locks[command]:
            if command in self._outstanding_commands:
                self.wait_for("command_ack", matches, after=self._outstanding_commands[command])
            after = self.payload_count("command_ack")
            self._publish(command, payload)
            self._outstanding_commands[command] = after
            ack = self.wait_for("command_ack", matches, after=after)
            del self._outstanding_commands[command]
            if ack["status"] == "Rejected":
                raise AssertionError(f"{command} rejected: {ack.get('reason', 'no reason provided')}")

    def set_charging_current(self, current_a: float, three_phases: bool, ramp_ms: Optional[int] = None) -> None:
        body: Dict[str, Any] = {"current_a": current_a, "three_phases": three_phases}
        if ramp_ms is not None:
            body["ramp_ms"] = ramp_ms
        self._publish("set_charging_current", body)

    def run_scenario(self, name: str, timing: Optional[Dict[str, int]] = None) -> None:
        if self.world_driver is None:
            raise NoSimulatorError("run_scenario requires EvDriverSim")
        self.world_driver.run_scenario(name, timing=timing)


class CommandAckWaiter:
    # No request id is carried on the wire, so each publish owns its reply.
    """One publish's acknowledgment, consumable once even by concurrent waiters."""

    def __init__(self, command: str):
        self._command = command
        self._lock = threading.Lock()
        self._ack: Optional[Dict[str, Any]] = None
        self._consumed = False

    def _deliver(self, ack: Dict[str, Any]) -> None:
        with self._lock:
            self._ack = ack

    def wait(self, status: str = "Accepted", timeout: float = 10.0) -> Dict[str, Any]:
        """Wait for this publish's ack; timeout consumes nothing."""
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            with self._lock:
                if not self._consumed and self._ack is not None:
                    if status == "Accepted" and self._ack.get("status") == "Rejected":
                        self._consumed = True
                        raise AssertionError(
                            f"{self._command} rejected: {self._ack.get('reason', 'no reason provided')}"
                        )
                    if self._ack.get("status") == status:
                        self._consumed = True
                        return self._ack
            time.sleep(min(0.05, max(0, deadline - time.monotonic())))
        raise AssertionError(f"timeout waiting for {self._command} command_ack")


class EvDriverSimDriver(_MqttSimDriver):
    """World-side wrapper for a single EvDriverSim module instance."""

    def __init__(self, mqtt_client, mqtt_external_prefix: str, module_id: str):
        super().__init__(mqtt_client, mqtt_external_prefix, module_id, api="ev_driver_sim")
        self._pending_acks: Dict[str, List[CommandAckWaiter]] = {}
        self._latest_ack: Dict[str, CommandAckWaiter] = {}
        self._publish_lock = threading.Lock()
        self._scenario_start_lock = threading.Lock()

    def arm(self) -> None:
        for var in ("world_state", "command_ack", "scenario_event", "heartbeat"):
            self.subscribe_var(var)

    @property
    def world_state(self) -> Optional[Dict[str, Any]]:
        with self._lock:
            info = self._subs.get("world_state")
            return info.payloads[-1] if info and info.payloads else None

    def _record_payload(self, info: _SubInfo, payload: Any) -> None:
        super()._record_payload(info, payload)
        if (info.var == "command_ack" and isinstance(payload, dict)
                and isinstance(payload.get("command"), str) and payload.get("status") in ("Accepted", "Rejected")):
            pending = self._pending_acks.get(payload["command"], [])
            if pending:
                pending.pop(0)._deliver(payload)

    def _publish(self, var: str, payload: Any = None) -> CommandAckWaiter:
        with self._publish_lock:
            self.arm()
            waiter = CommandAckWaiter(var)
            with self._lock:
                self._pending_acks.setdefault(var, []).append(waiter)
            try:
                super()._publish(var, payload)
            except Exception:
                with self._lock:
                    if waiter in self._pending_acks[var]:
                        self._pending_acks[var].remove(waiter)
                raise
            with self._lock:
                self._latest_ack[var] = waiter
            return waiter

    def wait_for_command_ack(self, command: str, status: str = "Accepted",
                             timeout: float = 10.0) -> Dict[str, Any]:
        """Wait on the latest publish of `command`; retain its returned waiter to wait on an earlier one."""
        with self._lock:
            waiter = self._latest_ack.get(command)
        if waiter is None:
            raise AssertionError(f"no {command} command published")
        return waiter.wait(status, timeout)

    def plug(self) -> CommandAckWaiter:
        return self._publish("plug")

    def unplug(self, abrupt: bool = False) -> CommandAckWaiter:
        return self._publish("unplug", {"abrupt": True} if abrupt else {})

    def inject_fault(self, fault_type: str, rcd_mA: Optional[float] = None,
                     message: Optional[str] = None) -> CommandAckWaiter:
        body: Dict[str, Any] = {"type": fault_type}
        if rcd_mA is not None:
            body["rcd_mA"] = rcd_mA
        if message is not None:
            body["message"] = message
        return self._publish("inject_fault", body)

    def clear_fault(self) -> CommandAckWaiter:
        return self._publish("clear_fault")

    def run_scenario(self, name: str, timing: Optional[Dict[str, int]] = None,
                     timeout: float = 10.0) -> Dict[str, Any]:
        """Serialize starts on this driver through Started/Rejected, releasing on timeout too.

        Finished reports completion separately. Without request ids, a same-name
        Rejected from an independent publisher, or from an earlier run on this
        driver that fails after its own start returned, can be taken as this
        start's outcome.
        """
        with self._scenario_start_lock:
            self.arm()
            after = self.payload_count("scenario_event")
            body: Dict[str, Any] = {"name": name}
            if timing:
                body["timing"] = timing
            self._publish("run_scenario", body).wait(timeout=timeout)
            event = self.wait_for(
                "scenario_event",
                lambda event: isinstance(event, dict) and event.get("name") == name
                and event.get("kind") in ("Started", "Rejected"),
                timeout=timeout, after=after,
            )
            if event["kind"] == "Rejected":
                raise AssertionError(f"run_scenario rejected: {event.get('message', 'no reason provided')}")
            return event


def _connected(module: Dict[str, Any], requirement: str) -> Optional[str]:
    connections = (module.get("connections") or {}).get(requirement) or []
    return connections[0].get("module_id") if len(connections) == 1 else None


class SimRegistry:
    """
    Indexes EV controllers and world drivers from a resolved config.
    Connector mappings front the test_controller's connector_id API.
    """

    def __init__(
        self,
        mqtt_client,
        mqtt_external_prefix: str,
        config_path: Path,
        readiness_timeout: float = 15.0,
        everest_prefix: str = "",
    ):
        self._mqtt = mqtt_client
        self._prefix = mqtt_external_prefix
        self._everest_prefix = everest_prefix
        self._boards: List[ChargerBoardEvents] = []
        self._readiness_timeout = readiness_timeout
        self._ready = False
        self._by_module: Dict[str, EvControllerDriver | EvDriverSimDriver] = {}
        self._by_connector: Dict[int, EvControllerDriver] = {}
        self.unresolved: List[str] = []
        self._load(config_path)

    @classmethod
    def connect(cls, core, timeout: float = 10.0):
        # The test's own MQTT client already uses everest_uuid; the broker drops one of two equal ids.
        client_id = f"{core.everest_uuid}-simreg"
        if paho_mqtt_version < "2.0":
            client = mqtt.Client(client_id)
        else:
            client = mqtt.Client(callback_api_version=mqtt.CallbackAPIVersion.VERSION2,
                                 client_id=client_id)
        registry = cls(client, core.mqtt_external_prefix, Path(core.everest_config_path),
                       everest_prefix=f"everest_{core.everest_uuid}/")
        connected = threading.Event()

        def on_connect(_client, _userdata, _flags, rc, *_rest):
            if rc == 0:
                registry.resubscribe()
                connected.set()

        client.on_connect = on_connect
        try:
            client.connect(os.environ.get("MQTT_SERVER_ADDRESS", "127.0.0.1"),
                           int(os.environ.get("MQTT_SERVER_PORT", "1883")))
            client.loop_start()
            if not connected.wait(timeout):
                raise BrokerNotConnectedError(f"MQTT broker connection timed out after {timeout:.1f}s")
        except Exception:
            close_mqtt_client(client)
            raise
        registry.arm()
        return registry

    @property
    def client(self):
        return self._mqtt

    def _load(self, config_path: Path) -> None:
        try:
            text = config_path.read_text()
            data = yaml.safe_load(text) or {}
        except Exception:
            log.exception("sim_registry: failed to read %s", config_path)
            return
        modules = {mid: m for mid, m in (data.get("active_modules") or {}).items() if isinstance(m, dict)}
        for mid, mblock in modules.items():
            if mblock.get("module") == "EvDriverSim":
                self._by_module[mid] = EvDriverSimDriver(self._mqtt, self._prefix, mid)
        for mid, mblock in modules.items():
            if mblock.get("module") != "EvController":
                continue
            car = EvControllerDriver(self._mqtt, self._prefix, mid)
            self._by_module[mid] = car
            world_id = _connected(mblock, "ev_board_support")
            world = self._by_module.get(world_id)
            if not isinstance(world, EvDriverSimDriver):
                self.unresolved.append(f"{mid}: ev_board_support connects to {world_id!r}, not to one EvDriverSim")
                continue
            reverse = _connected(modules[world_id], "ev_controller")
            if reverse != mid:
                self.unresolved.append(f"{mid}: {world_id}'s ev_controller connects to {reverse!r}")
                continue
            board_id = _connected(modules[world_id], "ev_board_support")
            evses = [m for m in modules.values()
                     if m.get("module") == "EvseManager" and board_id and _connected(m, "bsp") == board_id]
            if len(evses) != 1:
                share = f"{len(evses)} EvseManagers share" if evses else "no EvseManager shares"
                self.unresolved.append(f"{mid}: {share} board {board_id!r} with {world_id}, "
                                       "so the car has no connector_id")
                continue
            connector_id = evses[0]["config_module"]["connector_id"]
            if connector_id in self._by_connector:
                raise ValueError(f"{self._by_connector[connector_id].module_id} and {mid} "
                                 f"both resolve to connector_id {connector_id}")
            car.world_driver = world
            bsp = evses[0]["connections"]["bsp"][0]
            car.charger_board = ChargerBoardEvents(
                self._mqtt, f"{self._everest_prefix}modules/{bsp['module_id']}/impl/{bsp['implementation_id']}/var/event")
            self._boards.append(car.charger_board)
            self._by_connector[connector_id] = car

    @property
    def drivers(self) -> Dict[str, EvControllerDriver | EvDriverSimDriver]:
        return dict(self._by_module)

    def by_module(self, module_id: str) -> Optional[EvControllerDriver | EvDriverSimDriver]:
        return self._by_module.get(module_id)

    def ev_by_connector(self, connector_id: int) -> Optional[EvControllerDriver]:
        return self._by_connector.get(connector_id)

    def arm(self) -> None:
        """Subscribe before boot to each simulator's heartbeat and command acknowledgments,
        car state, fault and ev_info, and driver world_state and scenario_event.
        """
        for drv in self._by_module.values():
            drv.arm()
        for board in self._boards:
            board.arm()

    def resubscribe(self) -> None:
        """Re-issue every driver's subscriptions after a reconnect."""
        for drv in self._by_module.values():
            drv.resubscribe_all()
        for board in self._boards:
            board.resubscribe_all()

    def _pending_ready(self, timeout: float) -> List[str]:
        """Return the ids still missing a heartbeat after one shared timeout."""
        self.arm()
        deadline = time.time() + timeout
        pending = dict(self._by_module)
        while pending:
            for mid in [m for m, d in pending.items() if d.seen_any("heartbeat")]:
                pending.pop(mid)
            if not pending or time.time() >= deadline:
                break
            time.sleep(0.05)
        return sorted(pending)

    def require_ready(self, timeout: Optional[float] = None) -> None:
        """Wait for one heartbeat from each discovered simulator, or raise SimNotReadyError.

        The first successful check covers later helper calls. The controllers
        defer this wait until a helper needs a simulator so start() can return
        before probe modules connect.
        """
        if self._ready:
            return
        budget = self._readiness_timeout if timeout is None else timeout
        pending = self._pending_ready(budget)
        if pending:
            raise SimNotReadyError(f"No heartbeat from {', '.join(pending)} within {budget:.1f}s")
        self._ready = True

    def autostart(self) -> None:
        """Publish a best-effort enable command to each EvController.
        """
        for drv in self._by_module.values():
            if isinstance(drv, EvControllerDriver):
                drv.enable(True)
