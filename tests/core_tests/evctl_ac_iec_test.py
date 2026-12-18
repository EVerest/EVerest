#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest
"""Exercise basic IEC 61851 charging over CP/PWM with config-sil.yaml.

Run against a matching installed EVerest build (`ninja -C build install`).
"""

from time import monotonic, sleep

import pytest

from everest.testing.core_utils.fixtures import *  # noqa: F401,F403
from evctl_config_adjustment import EvControllerConfigAdjustment

# Without network isolation these tests share the ISO 15118 interface.
pytestmark = pytest.mark.xdist_group(name="ISO15118")


# Basic AC needs only the CP/PWM handshake.
_TIMEOUT_CHARGING = 30.0
_TIMEOUT_FINISH = 30.0


# plug() exercises the installation defaults without first configuring a car.
@pytest.mark.everest_core_config("config-sil.yaml")
@pytest.mark.everest_config_adaptions(EvControllerConfigAdjustment())
def test_bare_plug_synthesizes_a_session_from_the_config_defaults(
    everest_core, evctl_test_controller
):
    """Plug with no patch_car first; the FSM still leaves Unplugged."""
    evctl_test_controller.start()

    assert evctl_test_controller.state_collector.wait_for_state(
        "Unplugged", timeout=_TIMEOUT_FINISH
    ), "EvController did not report Unplugged after start"

    evctl_test_controller.plug()

    assert evctl_test_controller.state_collector.wait_for_state_not(
        "Unplugged", timeout=_TIMEOUT_CHARGING
    ), (
        "a bare plug left the FSM in Unplugged, so no session was synthesized from the "
        f"config defaults; saw {evctl_test_controller.state_collector.states}"
    )

    evctl_test_controller.plug_out()

    assert evctl_test_controller.state_collector.wait_for_state(
        "Unplugged", timeout=_TIMEOUT_FINISH
    ), (
        "EvController did not return to Unplugged after unplug; "
        f"saw {evctl_test_controller.state_collector.states}"
    )


@pytest.mark.everest_core_config("config-sil.yaml")
@pytest.mark.everest_config_adaptions(EvControllerConfigAdjustment())
def test_ac_iec_basic_session(everest_core, evctl_test_controller):
    """AcIecBasic: plug in, reach Charging via the BSP path, then unplug."""
    evctl_test_controller.start()
    evctl_test_controller.patch_car(
        {"protocols": ["IEC61851"], "services": ["AC"],
         "ac": {"charging_current_a": 32, "max_current_a": 32, "max_charge_power_w": 22080, "phases": 3}}
    )
    evctl_test_controller.plug()

    assert evctl_test_controller.state_collector.wait_for_state(
        "Charging", timeout=_TIMEOUT_CHARGING
    ), (
        "EvController did not reach Charging under AcIecBasic; "
        f"saw {evctl_test_controller.state_collector.states}"
    )

    assert evctl_test_controller.state_collector.wait_for_soc_progress(
        min_increase=0.01, timeout=_TIMEOUT_CHARGING
    ), "SoC did not advance while in Charging under AcIecBasic"

    evctl_test_controller.plug_out()

    assert evctl_test_controller.state_collector.wait_for_state(
        "Unplugged", timeout=_TIMEOUT_FINISH
    ), (
        "EvController did not return to Unplugged after unplug; "
        f"saw {evctl_test_controller.state_collector.states}"
    )


@pytest.mark.everest_core_config("config-sil.yaml")
@pytest.mark.everest_config_adaptions(EvControllerConfigAdjustment())
def test_ac_iec_pause_resume(everest_core, evctl_test_controller):
    """AcIecPauseResume: charge, pause, resume, then unplug.

    Mirrors the DC ISO-2 pause/resume smoke but on the AC IEC route,
    which leaves Charging on a PWM pause rather than an ISO 15118
    pause-from-charger.
    """
    evctl_test_controller.start()
    evctl_test_controller.patch_car(
        {"protocols": ["IEC61851"], "services": ["AC"],
         "ac": {"charging_current_a": 32, "max_current_a": 32, "max_charge_power_w": 22080, "phases": 3}}
    )
    evctl_test_controller.plug()

    assert evctl_test_controller.state_collector.wait_for_state(
        "Charging", timeout=_TIMEOUT_CHARGING
    ), (
        "EvController did not reach Charging before pause; "
        f"saw {evctl_test_controller.state_collector.states}"
    )

    evctl_test_controller.pause_session()

    assert evctl_test_controller.state_collector.wait_for_state_not(
        "Charging", timeout=_TIMEOUT_FINISH
    ), (
        "EvController stayed in Charging after AC IEC pause; "
        f"saw {evctl_test_controller.state_collector.states}"
    )

    evctl_test_controller.resume_session()

    assert evctl_test_controller.state_collector.wait_for_state(
        "Charging", timeout=_TIMEOUT_CHARGING
    ), (
        "EvController did not resume Charging after AC IEC resume; "
        f"saw {evctl_test_controller.state_collector.states}"
    )

    evctl_test_controller.plug_out()

    assert evctl_test_controller.state_collector.wait_for_state(
        "Unplugged", timeout=_TIMEOUT_FINISH
    ), (
        "EvController did not return to Unplugged after unplug; "
        f"saw {evctl_test_controller.state_collector.states}"
    )


@pytest.mark.everest_core_config("config-sil-two-evse.yaml")
def test_second_car_charges_on_basic_ac(evctl_test_controller):
    car = evctl_test_controller
    car.start()
    car.plug_in(connector_id=2)
    car.swipe("DEADBEEF", connectors=[2])

    deadline = monotonic() + _TIMEOUT_CHARGING
    while car.last_observed_state(connector_id=2) != "Charging":
        assert monotonic() < deadline, car.last_observed_state(connector_id=2)
        sleep(0.1)
    assert car.query_state(connector_id=1) == "Unplugged"
    car.plug_in(connector_id=1)
    car.swipe("CAFE1234", connectors=[1])
    assert car.state_collector.wait_for_state("Charging", timeout=_TIMEOUT_CHARGING)
    assert car.query_state(connector_id=2) == "Charging"
    car.plug_out(connector_id=2)
    assert car.query_state(connector_id=1) == "Charging"
    car.plug_out(connector_id=1)
