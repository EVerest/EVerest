#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest
"""EvDriverSim scenario timing, rejection and explicit unplug."""

import pytest

from everest.testing.core_utils.fixtures import *  # noqa: F401,F403
from evctl_config_adjustment import EvControllerConfigAdjustment

# Without network isolation these tests share the ISO 15118 interface.
pytestmark = pytest.mark.xdist_group(name="ISO15118")


_TIMING = {
    "pause_at_ms": 5000,
    "resume_at_ms": 8000,
    "stop_after_ms": 11000,
}

_TIMEOUT_CHARGING = 30.0
_TIMEOUT_PAUSE = 15.0
_TIMEOUT_RESUME = 15.0
_TIMEOUT_STOP = 15.0
_TIMEOUT_UNPLUG = 15.0


@pytest.mark.everest_core_config("config-sil.yaml")
@pytest.mark.everest_config_adaptions(EvControllerConfigAdjustment())
def test_pause_resume_with_timing_override(everest_core, evctl_test_controller):
    evctl_test_controller.start()

    evctl_test_controller.run_scenario("AcIecPauseResume", timing=_TIMING)

    assert evctl_test_controller.state_collector.wait_for_state(
        "Charging", timeout=_TIMEOUT_CHARGING
    ), (
        "EvController did not reach Charging after AcIecPauseResume with "
        f"timing override; saw {evctl_test_controller.state_collector.states}"
    )

    assert evctl_test_controller.state_collector.wait_for_state(
        "Paused", timeout=_TIMEOUT_PAUSE
    ), (
        "EvController did not reach Paused within the timing-override pause "
        f"window; saw {evctl_test_controller.state_collector.states}"
    )

    assert evctl_test_controller.state_collector.wait_for_state(
        "Charging", timeout=_TIMEOUT_RESUME
    ), (
        "EvController did not resume Charging after timing-override resume; "
        f"saw {evctl_test_controller.state_collector.states}"
    )

    assert evctl_test_controller.state_collector.wait_for_state(
        "Done", timeout=_TIMEOUT_STOP
    ), (
        "EvController did not end the session in Done after timing-override stop; "
        f"saw {evctl_test_controller.state_collector.states}"
    )

    world = evctl_test_controller.ev_driver
    world.wait_for("scenario_event", lambda event: event["name"] == "AcIecPauseResume" and event["kind"] == "Finished")
    assert world.world_state["pilot"] == "Passed"
    evctl_test_controller.plug_out()
    assert evctl_test_controller.state_collector.wait_for_state(
        "Unplugged", timeout=_TIMEOUT_UNPLUG
    ), (
        "EvController did not reach Unplugged after explicit unplug; "
        f"saw {evctl_test_controller.state_collector.states}"
    )


@pytest.mark.everest_core_config("config-sil.yaml")
@pytest.mark.everest_config_adaptions(EvControllerConfigAdjustment())
def test_inapplicable_timing_override_rejected(everest_core, evctl_test_controller):
    """AcIecBasic with pause_at_ms is rejected; FSM stays Unplugged.

    `AcIecBasic` has no pause phase so `pause_at_ms` is inapplicable.
    The driver must surface a `Rejected` `command_ack` for
    `run_scenario` and not advance the FSM at all.
    """
    evctl_test_controller.start()

    with pytest.raises(AssertionError, match="pause_at_ms"):
        evctl_test_controller.run_scenario(
            "AcIecBasic", timing={"pause_at_ms": 2000}
        )

    assert evctl_test_controller.state_collector.wait_for_state(
        "Unplugged", timeout=2.0
    ), (
        "FSM left Unplugged after a rejected run_scenario; scenario must not "
        f"have run; states: {evctl_test_controller.state_collector.states}"
    )
    assert "Charging" not in evctl_test_controller.state_collector.states, (
        "FSM reached Charging after a Rejected run_scenario; scenario ran "
        "despite the inapplicable timing override"
    )
