#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest
"""Exercise ISO 15118-2 DC sessions through EvController with config-sil-dc.yaml.

Run against a matching installed EVerest build (`ninja -C build install`).
"""

import asyncio
import json
from datetime import datetime, timezone
from threading import Event
from unittest.mock import Mock

import pytest

from everest.testing.core_utils.fixtures import *  # noqa: F401,F403
from evctl_config_adjustment import (  # noqa: E402
    EvControllerConfigAdjustment,
    EVCTL_DC_SESSION,
)
from everest.testing.core_utils.common import Requirement
from everest.testing.core_utils.probe_module import ProbeModule


async def _wait_for_session_event(mock, expected, timeout=45):
    """Wait for the charger to report the expected session event.

    The EV enters Charging during pre-charge. The charger reports ChargingStarted
    only after accepting power delivery.
    """
    deadline = asyncio.get_event_loop().time() + timeout
    while asyncio.get_event_loop().time() < deadline:
        seen = [c[0][0].get("event") for c in mock.call_args_list]
        if expected in seen:
            mock.reset_mock()
            return
        await asyncio.sleep(0.1)
    seen = [c[0][0].get("event") for c in mock.call_args_list]
    raise TimeoutError(f"timeout waiting for session_event {expected!r}; got {seen}")

# Without network isolation these tests share the ISO 15118 interface.
pytestmark = pytest.mark.xdist_group(name="ISO15118")


# Generous timeouts: an ISO 15118-2 DC session involves SLAC, TLS
# handshake, parameter discovery, cable check, pre-charge, and the
# energy transfer loop before the FSM lands on `Charging`.
_TIMEOUT_CHARGING = 60.0
_TIMEOUT_FINISH = 30.0


class ExternalInletMeasurement(EvControllerConfigAdjustment):
    def adjust_everest_configuration(self, config):
        adjusted = super().adjust_everest_configuration(config)
        modules = adjusted["active_modules"]
        modules["inlet_meter"] = {"module": "power_supply_DC_API", "config_module": {"cfg_communication_check_to_s": 0}}
        modules["ev_manager_driver"]["connections"]["dc_supply"] = [
            {"module_id": "inlet_meter", "implementation_id": "main"}
        ]
        return adjusted


@pytest.mark.everest_core_config("config-sil-dc.yaml")
@pytest.mark.everest_config_adaptions(ExternalInletMeasurement(overrides=EVCTL_DC_SESSION,
                                                             charger_overrides={"supported_DIN70121": False}))
def test_delayed_dc_measurement_after_stop(everest_core, evctl_test_controller, connected_mqtt_client):
    car = evctl_test_controller
    car.start()
    released = Event()

    def observe_release(_client, _userdata, msg):
        state = json.loads(msg.payload)["state"]
        if state in ("Unlocking", "Unlocked"):
            released.set()

    car.plug_in_dc_iso(payment_type="EIM")
    assert car.state_collector.wait_for_state("Charging", timeout=_TIMEOUT_CHARGING)
    assert car.state_collector.wait_for_soc_progress(timeout=_TIMEOUT_FINISH)
    car.add_message_observer("inlet_lock", observe_release)
    acquired = datetime.now(timezone.utc).isoformat()
    car.stop_session()
    assert car.state_collector.wait_for_state("Done", timeout=_TIMEOUT_FINISH)

    topic = f"{everest_core.mqtt_external_prefix}everest_api/1/power_supply_DC/inlet_meter/m2e/voltage_current"

    def report_zero(timestamp):
        payload = {"voltage_V": 0, "current_A": 0, "timestamp": timestamp}
        connected_mqtt_client.publish(topic, json.dumps(payload), qos=1).wait_for_publish(timeout=5)

    report_zero(acquired)
    assert not released.wait(timeout=1)
    assert car.ev_driver.unplug().wait("Rejected")["reason"] == "connector_locked"
    after = car.ev_driver.payload_count("world_state")
    report_zero(datetime.now(timezone.utc).isoformat())
    car.ev_driver.wait_for("world_state", lambda state: state.get("inlet_lock_state") == "Unlocked", after=after)
    car.ev_driver.unplug().wait()
    assert car.state_collector.wait_for_state("Unplugged", timeout=_TIMEOUT_FINISH)


@pytest.mark.everest_core_config("config-sil-dc.yaml")
@pytest.mark.everest_config_adaptions(EvControllerConfigAdjustment(overrides=EVCTL_DC_SESSION,
                                                       charger_overrides={"supported_DIN70121": False}))
def test_iso15118_dc_session(everest_core, evctl_test_controller):
    """Full DC ISO 15118-2 session end to end, terminated by the EV."""
    evctl_test_controller.start()
    world = evctl_test_controller.ev_driver
    for _ in range(2):
        evctl_test_controller.plug_in_dc_iso(payment_type="EIM")
        assert evctl_test_controller.state_collector.wait_for_state("Charging", timeout=_TIMEOUT_CHARGING)
        assert evctl_test_controller.state_collector.wait_for_soc_progress(timeout=_TIMEOUT_FINISH)
        after = world.payload_count("world_state")
        evctl_test_controller.plug_out_iso()
        world.wait_for(
            "world_state",
            lambda state: state["pilot"] == "Passed" and not state["inlet_locked"]
            and state.get("inlet_lock_state") == "Unlocked",
            timeout=_TIMEOUT_FINISH, after=after,
        )
        assert evctl_test_controller.state_collector.wait_for_state("Unplugged", timeout=_TIMEOUT_FINISH)


@pytest.mark.everest_core_config("config-sil-dc.yaml")
@pytest.mark.everest_config_adaptions(EvControllerConfigAdjustment(overrides=EVCTL_DC_SESSION,
                                                       charger_overrides={"supported_DIN70121": False}))
def test_iso15118_dc_session_stop_by_evse(everest_core, evctl_test_controller):
    """A driver-injected diode fault makes the EV leave Charging."""
    evctl_test_controller.start()
    evctl_test_controller.plug_in_dc_iso(payment_type="eim")

    assert evctl_test_controller.state_collector.wait_for_state(
        "Charging", timeout=_TIMEOUT_CHARGING
    ), (
        "EvController did not reach Charging; "
        f"saw {evctl_test_controller.state_collector.states}"
    )

    evctl_test_controller.inject_fault("DiodeFail")

    assert evctl_test_controller.state_collector.wait_for_state_not(
        "Charging", timeout=_TIMEOUT_FINISH
    ), (
        "EvController stayed in Charging after the driver injected DiodeFail; "
        f"saw {evctl_test_controller.state_collector.states}"
    )

    evctl_test_controller.ev_driver.wait_for(
        "world_state", lambda state: state.get("fault") == "DiodeFail",
        timeout=_TIMEOUT_FINISH,
    )


# Pause/resume is deterministic: the EV resume goes through the gated
# resume_session() path, which defers waking the SECC until the prior V2G
# session has finished tearing down. The EvController FSM adds a bounded
# fallback so a lost IsoV2GFinished resumes best-effort instead of hanging.
@pytest.mark.asyncio
@pytest.mark.probe_module(
    connections={"evse_manager": [Requirement("evse_manager", "evse")]}
)
@pytest.mark.everest_core_config("config-sil-dc.yaml")
@pytest.mark.everest_config_adaptions(EvControllerConfigAdjustment(overrides=EVCTL_DC_SESSION,
                                                       charger_overrides={"supported_DIN70121": False}))
async def test_iso15118_dc_session_paused_by_ev(everest_core, evctl_test_controller):
    """DC ISO 15118-2 session paused by the EV, then resumed.

    Watches the charger's session_event as well as the EV's own FSM state. The
    EV-side state alone cannot see this failing - see _wait_for_session_event.
    """
    evctl_test_controller.start()

    probe_module = ProbeModule(everest_core.get_runtime_session())
    session_event_mock = Mock()
    probe_module.subscribe_variable("evse_manager", "session_event", session_event_mock)
    probe_module.start()
    await probe_module.wait_to_be_ready()

    evctl_test_controller.plug_in_dc_iso(payment_type="eim")

    assert evctl_test_controller.state_collector.wait_for_state(
        "Charging", timeout=_TIMEOUT_CHARGING
    ), (
        "EvController did not reach Charging before pause; "
        f"saw {evctl_test_controller.state_collector.states}"
    )

    # Consume the initial ChargingStarted so it cannot satisfy the post-resume wait.
    await _wait_for_session_event(session_event_mock, "ChargingStarted")

    evctl_test_controller.pause_session()

    assert evctl_test_controller.state_collector.wait_for_state_not(
        "Charging", timeout=_TIMEOUT_FINISH
    ), (
        "EvController stayed in Charging after EV pause; "
        f"saw {evctl_test_controller.state_collector.states}"
    )
    await _wait_for_session_event(session_event_mock, "ChargingPausedEV")

    evctl_test_controller.resume_session()

    assert evctl_test_controller.state_collector.wait_for_state(
        "Charging", timeout=_TIMEOUT_CHARGING
    ), (
        "EvController did not resume Charging after EV resume; "
        f"saw {evctl_test_controller.state_collector.states}"
    )

    await _wait_for_session_event(session_event_mock, "ChargingStarted")

    evctl_test_controller.plug_out_iso()


@pytest.mark.everest_core_config("config-sil-dc.yaml")
@pytest.mark.everest_config_adaptions(EvControllerConfigAdjustment(overrides=EVCTL_DC_SESSION,
                                                       charger_overrides={"supported_DIN70121": False}))
def test_iso15118_dc_fault_then_clear_recovers(
    everest_core, evctl_test_controller
):
    """Clear the driver's world fault and disconnect the car through the pilot."""
    evctl_test_controller.start()
    evctl_test_controller.plug_in_dc_iso(payment_type="eim")

    assert evctl_test_controller.state_collector.wait_for_state(
        "Charging", timeout=_TIMEOUT_CHARGING
    ), f"saw {evctl_test_controller.state_collector.states}"

    evctl_test_controller.inject_fault("DiodeFail")

    evctl_test_controller.ev_driver.wait_for(
        "world_state", lambda state: state.get("fault") == "DiodeFail",
        timeout=_TIMEOUT_FINISH,
    )
    assert evctl_test_controller.state_collector.wait_for_state_not(
        "Charging", timeout=_TIMEOUT_FINISH
    ), f"saw {evctl_test_controller.state_collector.states}"

    after = evctl_test_controller.ev_driver.payload_count("world_state")
    evctl_test_controller.clear_fault()
    evctl_test_controller.ev_driver.wait_for(
        "world_state", lambda state: state.get("fault") is None,
        timeout=_TIMEOUT_FINISH, after=after,
    )
    evctl_test_controller.plug_out(abrupt=True)

    assert evctl_test_controller.state_collector.wait_for_state(
        "Unplugged", timeout=_TIMEOUT_FINISH
    ), (
        "EvController did not recover to Unplugged after clearing the fault and unplugging; "
        f"saw {evctl_test_controller.state_collector.states}"
    )


@pytest.mark.everest_core_config("config-sil-dc.yaml")
@pytest.mark.everest_config_adaptions(EvControllerConfigAdjustment(overrides=EVCTL_DC_SESSION,
                                                       charger_overrides={"supported_DIN70121": False}))
def test_iso15118_dc_unplug_from_fault(everest_core, evctl_test_controller):
    """Unplug while a world fault remains active; the car must reach Unplugged."""
    evctl_test_controller.start()
    evctl_test_controller.plug_in_dc_iso(payment_type="eim")

    assert evctl_test_controller.state_collector.wait_for_state(
        "Charging", timeout=_TIMEOUT_CHARGING
    ), f"saw {evctl_test_controller.state_collector.states}"

    evctl_test_controller.inject_fault("DiodeFail")

    evctl_test_controller.ev_driver.wait_for(
        "world_state", lambda state: state.get("fault") == "DiodeFail",
        timeout=_TIMEOUT_FINISH,
    )
    assert evctl_test_controller.state_collector.wait_for_state_not(
        "Charging", timeout=_TIMEOUT_FINISH
    ), f"saw {evctl_test_controller.state_collector.states}"

    evctl_test_controller.plug_out(abrupt=True)

    assert evctl_test_controller.state_collector.wait_for_state(
        "Unplugged", timeout=_TIMEOUT_FINISH
    ), (
        "EvController did not return to Unplugged after unplug-from-fault; "
        f"saw {evctl_test_controller.state_collector.states}"
    )
