#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest
"""Timed AC and DC current curves in SIL."""

import logging
from unittest.mock import Mock

import pytest
from everest.testing.core_utils.common import Requirement
from everest.testing.core_utils.probe_module import ProbeModule
from ev_iso15118d20_common import to_thread, wait_for_match, wait_for_v2g_message

from everest.testing.core_utils.fixtures import *  # noqa: F401,F403
from evctl_config_adjustment import (  # noqa: E402
    EvControllerConfigAdjustment,
    EVCTL_DC_SESSION,
)

# Without network isolation these tests share the ISO 15118 interface.
pytestmark = pytest.mark.xdist_group(name="ISO15118")


_TIMEOUT_CHARGING = 90.0
_RAMP_DURATION_S = 5.0
_TIMEOUT_RAMP_OBSERVE = 8.0


@pytest.mark.everest_core_config("config-sil-dc.yaml")
@pytest.mark.everest_config_adaptions(EvControllerConfigAdjustment(overrides=EVCTL_DC_SESSION,
                                                       charger_overrides={"supported_DIN70121": False}))
@pytest.mark.asyncio
@pytest.mark.probe_module(connections={"supply": [Requirement("powersupply_dc", "main")]})
@pytest.mark.parametrize("preset", [True, False], ids=["preset", "looping-helper"])
async def test_charging_curve_taper_end_to_end(everest_core, evctl_test_controller, preset):
    car = evctl_test_controller
    car.start()
    probe = ProbeModule(everest_core.get_runtime_session())
    readings = Mock()
    probe.subscribe_variable("supply", "voltage_current", readings)
    probe.start()
    await probe.wait_to_be_ready()

    if preset:
        await to_thread(car.run_scenario, "DcIsoTaper", timing={"stop_after_ms": 240000})
    else:
        await to_thread(car.play_charging_curve, [
            {"t_offset_ms": 0, "current_a": 16, "three_phases": False},
            {"t_offset_ms": 4000, "current_a": 8, "three_phases": False},
            {"t_offset_ms": 8000, "current_a": 8, "three_phases": False},
        ], loop=True)
        car.plug()
    assert await to_thread(car.state_collector.wait_for_state, "Charging", timeout=_TIMEOUT_CHARGING)
    readings.reset_mock()
    grid_limited_current = 22080 / 400
    expected = [grid_limited_current, 50, 20, 5] if preset else [16, 8, 16, 8]
    for current in expected:
        await wait_for_match(readings, lambda v: abs(v["current_A"] - current) < 0.6, timeout=50 if preset else 12)
        readings.reset_mock()
    await to_thread(car.plug_out_iso)


@pytest.mark.everest_core_config("config-sil.yaml")
@pytest.mark.everest_config_adaptions(EvControllerConfigAdjustment())
def test_runtime_ramp_end_to_end(everest_core, evctl_test_controller):
    """Request a five-second current ramp during AC ISO 15118-2 transfer.

    Check for SoC progress and rejected set_charging_current acknowledgments.
    """
    evctl_test_controller.start()
    acks = []
    evctl_test_controller.add_command_ack_observer(acks.append)

    evctl_test_controller.run_scenario("AcIsoBasic")

    assert evctl_test_controller.state_collector.wait_for_state(
        "Charging", timeout=_TIMEOUT_CHARGING
    ), (
        "EvController did not reach Charging under AcIsoBasic; "
        f"saw {evctl_test_controller.state_collector.states}"
    )

    pre_ramp_ack_count = len(acks)

    evctl_test_controller.ramp_to_current(
        target_a=16.0,
        three_phases=True,
        duration_s=_RAMP_DURATION_S,
    )

    # Check that charging continues while the ramp is requested.
    assert evctl_test_controller.state_collector.wait_for_soc_progress(
        min_increase=0.01, timeout=_TIMEOUT_RAMP_OBSERVE
    ), (
        "SoC did not advance during the runtime ramp window; the ramp "
        "path is not live (session not charging through the ramp)"
    )

    new_acks = acks[pre_ramp_ack_count:]
    rejected_set_current = [
        a for a in new_acks
        if a.get("command") == "set_charging_current"
        and a.get("status") == "Rejected"
    ]
    assert not rejected_set_current, (
        "ramp_to_current was rejected during AcIsoBasic Charging; "
        f"acks={rejected_set_current}"
    )


@pytest.mark.everest_core_config("config-sil.yaml")
@pytest.mark.everest_config_adaptions(EvControllerConfigAdjustment())
@pytest.mark.asyncio
@pytest.mark.probe_module(connections={
    "meter": [Requirement("connector_1_powerpath", "powermeter")],
    "charger": [Requirement("iso15118_charger", "charger")],
})
async def test_ac_ramp_reaches_measured_endpoint(everest_core, evctl_test_controller):
    car = evctl_test_controller
    car.start()
    probe = ProbeModule(everest_core.get_runtime_session())
    readings = Mock()
    messages = Mock()
    probe.subscribe_variable("charger", "v2g_messages", messages)
    probe.subscribe_variable("meter", "powermeter", readings)
    probe.start()
    await probe.wait_to_be_ready()

    async def wait_for_current(amps, timeout):
        reading = await wait_for_match(readings, lambda value: all(
            value["current_A"][line] == pytest.approx(amps, abs=0.5) for line in ("L1", "L2", "L3")
        ), timeout=timeout)
        logging.info("AC ramp meter current in A: %s", reading["current_A"])

    await to_thread(car.run_scenario, "AcIsoBasic")
    assert await to_thread(car.state_collector.wait_for_state, "Charging", timeout=_TIMEOUT_CHARGING)
    await wait_for_current(16, 20)
    readings.reset_mock()
    messages.reset_mock()
    car.ramp_to_current(target_a=8, three_phases=True, duration_s=_RAMP_DURATION_S)
    await wait_for_v2g_message(messages, "ChargingStatusRes", timeout=_TIMEOUT_RAMP_OBSERVE, min_count=2)
    await wait_for_current(8, _TIMEOUT_RAMP_OBSERVE)
    await to_thread(car.plug_out_iso)
