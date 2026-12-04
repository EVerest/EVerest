#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest
"""Exercise DC ISO 15118-20 negotiation and charging with config-sil-dc-d20.yaml.

Run against a matching installed EVerest build (`ninja -C build install`).
"""

import pytest

from everest.testing.core_utils.fixtures import *  # noqa: F401,F403
from evctl_config_adjustment import (  # noqa: E402
    EvControllerConfigAdjustment,
    EVCTL_DC_SESSION,
)

# Without network isolation these tests share the ISO 15118 interface.
pytestmark = pytest.mark.xdist_group(name="ISO15118")


# Allow for SLAC, TLS, cable check and pre-charge under CI load.
_TIMEOUT_CHARGING = 90.0


@pytest.mark.everest_core_config("config-sil-dc-d20.yaml")
@pytest.mark.everest_config_adaptions(EvControllerConfigAdjustment(overrides=EVCTL_DC_SESSION))
def test_dc_iso_d20_basic_session_end_to_end(everest_core, evctl_test_controller):
    """Reach Charging and check the state history for V2GNegotiating."""
    evctl_test_controller.start()
    evctl_test_controller.run_scenario("DcIsoD20Basic")

    assert evctl_test_controller.state_collector.wait_for_state(
        "Charging", timeout=_TIMEOUT_CHARGING
    ), (
        "EvController did not reach Charging; "
        f"saw {evctl_test_controller.state_collector.states}"
    )

    states_seen = evctl_test_controller.state_collector.states
    assert "V2GNegotiating" in states_seen, (
        "EvController did not pass through V2GNegotiating; "
        f"saw {states_seen}"
    )
