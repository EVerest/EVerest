#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest
"""AC target SoC and query_state over the session API."""

import pytest

from everest.testing.core_utils.fixtures import *  # noqa: F401,F403
from evctl_config_adjustment import EvControllerConfigAdjustment

# Without network isolation these tests share the ISO 15118 interface.
pytestmark = pytest.mark.xdist_group(name="ISO15118")

_TIMEOUT_CHARGING = 30.0

# The pack needs 20 Wh to climb from 78 % to the 80 % threshold, which is
# ~6.5 s at 16 A * 230 V * 3 phases. The bound is generous because the
# delivered current depends on what the EVSE side offers, and a
# single-phase 6 A fallback would still cross inside a minute.
_TIMEOUT_POLICY_FIRES = 120.0

_THRESHOLD_PCT = 80.0


@pytest.mark.everest_core_config("config-sil.yaml")
@pytest.mark.everest_config_adaptions(EvControllerConfigAdjustment())
def test_stop_session_policy_ends_the_session_at_the_threshold(
    everest_core, evctl_test_controller
):
    """The battery-full edge terminates the session with no test command."""
    evctl_test_controller.start()
    evctl_test_controller.patch_car(
        {"protocols": ["IEC61851"], "services": ["AC"],
         "ac": {"charging_current_a": 32, "max_current_a": 32, "max_charge_power_w": 22080, "phases": 3},
         "battery": {"capacity_wh": 1000, "initial_soc_pct": 78, "target_soc_pct": 80},
         "behaviors": {"at_target": "stop"}}
    )
    evctl_test_controller.plug()

    collector = evctl_test_controller.state_collector

    assert collector.wait_for_state("Charging", timeout=_TIMEOUT_CHARGING), (
        "EvController did not reach Charging; " f"saw {collector.states}"
    )

    assert collector.wait_for_soc_progress(
        min_increase=0.01, timeout=_TIMEOUT_CHARGING
    ), "SoC did not advance while in Charging"

    assert collector.wait_for_state(
        "Done", timeout=_TIMEOUT_POLICY_FIRES
    ), (
        "at_target=stop did not end the session at the "
        f"{_THRESHOLD_PCT} % threshold; saw {collector.states}"
    )

    assert not collector.faults, (
        "session ended with a fault, so the ending is not attributable to "
        f"at_target=stop; saw {collector.faults}"
    )
    assert "Unplugged" not in collector.states[collector.states.index("Charging"):], (
        "the EV reached Unplugged between Charging and Done, but the "
        f"policy alone ends the session plugged; saw {collector.states}"
    )

    soc_samples = [
        info["soc_pct"]
        for info in collector.ev_infos
        if isinstance(info.get("soc_pct"), (int, float))
    ]
    assert soc_samples, "no ev_info carried a soc_pct sample"

    assert max(soc_samples) >= _THRESHOLD_PCT - 0.5, (
        f"SoC never reached the {_THRESHOLD_PCT} % threshold; "
        f"peak was {max(soc_samples)}"
    )
    assert max(soc_samples) <= _THRESHOLD_PCT + 1.0, (
        f"SoC ran past the {_THRESHOLD_PCT} % threshold to "
        f"{max(soc_samples)}; the policy trim did not engage"
    )


@pytest.mark.everest_core_config("config-sil.yaml")
@pytest.mark.everest_config_adaptions(EvControllerConfigAdjustment())
def test_query_state_answers_over_the_real_topic(
    everest_core, evctl_test_controller
):
    """`m2e/query_state` answers on `e2m/state`, the topic a UI reads.

    The command is operator-facing (logging, current-state display), so
    its coverage has to be the wire round trip, not a cache read.
    """
    evctl_test_controller.start()

    answer = evctl_test_controller.query_state(timeout=15.0)

    assert answer is not None, (
        "m2e/query_state produced no e2m/state answer; "
        f"saw {evctl_test_controller.state_collector.states}"
    )
    assert answer == "Unplugged", (
        f"query_state answered {answer!r}, expected the idle state after "
        "start()"
    )
