#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest
"""Exercise the DcIsoBpt and DcIsoMcs scenarios against Evse15118D20.

The bidirectional supply in config-sil-dc-d20.yaml enables DC_BPT.
The cMCS connector in config-sil-mcs.yaml enables MCS and MCS_BPT.
Run against a matching installed EVerest build (`ninja -C build install`).
"""

import json
import threading
import time

import pytest

from everest.testing.core_utils.fixtures import *  # noqa: F401,F403
from evctl_config_adjustment import (  # noqa: E402
    EvControllerConfigAdjustment,
    EVCTL_DC_SESSION,
)

# Without network isolation these tests share the ISO 15118 interface.
pytestmark = pytest.mark.xdist_group(name="ISO15118")


# Generous timeouts: a DC ISO 15118-20 BPT/MCS session involves SLAC,
# TLS, parameter discovery, cable check, pre-charge, then energy
# transfer before the FSM lands on `Charging`.
_TIMEOUT_CHARGING = 90.0
_TIMEOUT_BSP_EVENT = 30.0


class _BspEventCollector:
    """Capture `e2m/bsp_event` payloads from the MQTT loop thread."""

    def __init__(self, mqtt_client, topic: str) -> None:
        self._topic = topic
        self.events = []
        self._cv = threading.Condition()
        mqtt_client.add_message_observer(topic.rsplit("/", 1)[-1], self._on_message)

    def _on_message(self, _client, _userdata, msg) -> None:
        try:
            value = json.loads(msg.payload.decode())
        except (json.JSONDecodeError, UnicodeDecodeError):
            return
        if not isinstance(value, dict):
            return
        with self._cv:
            self.events.append(value)
            self._cv.notify_all()

    def wait_for_any(self, timeout: float) -> bool:
        deadline = time.time() + timeout
        with self._cv:
            while not self.events:
                remaining = deadline - time.time()
                if remaining <= 0:
                    return False
                self._cv.wait(timeout=remaining)
            return True


def _assert_not_faulted(evctl_test_controller) -> None:
    """Fail if the FSM ever transitioned through `Faulted`."""
    states = evctl_test_controller.state_collector.states
    assert "Faulted" not in states, (
        f"EvController entered Faulted during session; saw {states}"
    )


@pytest.mark.everest_core_config("config-sil-dc-d20.yaml")
@pytest.mark.everest_config_adaptions(EvControllerConfigAdjustment(overrides=EVCTL_DC_SESSION))
def test_dc_iso_bpt_end_to_end(everest_core, evctl_test_controller):
    """Dispatch the `DcIsoBpt` scenario; assert Evse15118D20 accepts BPT params."""
    evctl_test_controller.start()
    evctl_test_controller.run_scenario("DcIsoBpt")

    assert evctl_test_controller.state_collector.wait_for_state(
        "Charging", timeout=_TIMEOUT_CHARGING
    ), (
        "EvController did not reach Charging under DcIsoBpt; "
        f"saw {evctl_test_controller.state_collector.states}"
    )

    _assert_not_faulted(evctl_test_controller)

    # SoC must rise to show power transfer after BPT negotiation.
    assert evctl_test_controller.state_collector.wait_for_soc_progress(
        min_increase=0.01, timeout=_TIMEOUT_BSP_EVENT
    ), "SoC did not advance under DcIsoBpt; session not charging end to end"


@pytest.mark.everest_core_config("config-sil-mcs.yaml")
def test_dc_iso_mcs_end_to_end(everest_core, evctl_test_controller):
    """Dispatch the `DcIsoMcs` scenario; assert MCS envelope is observable."""
    evctl_test_controller.start()
    bsp_event_topic = f"{evctl_test_controller.base_e2m}/bsp_event"
    bsp_collector = _BspEventCollector(
        evctl_test_controller, bsp_event_topic
    )

    evctl_test_controller.run_scenario("DcIsoMcs")

    assert evctl_test_controller.state_collector.wait_for_state(
        "Charging", timeout=_TIMEOUT_CHARGING
    ), (
        "EvController did not reach Charging under DcIsoMcs; "
        f"saw {evctl_test_controller.state_collector.states}"
    )

    _assert_not_faulted(evctl_test_controller)

    assert bsp_collector.wait_for_any(timeout=_TIMEOUT_BSP_EVENT), (
        "EvController did not publish any bsp_event under DcIsoMcs; "
        "MCS power class envelope not observable"
    )

    assert evctl_test_controller.state_collector.wait_for_soc_progress(
        min_increase=0.01, timeout=_TIMEOUT_BSP_EVENT
    ), "SoC did not advance under DcIsoMcs; session not charging end to end"
