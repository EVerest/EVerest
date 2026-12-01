# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest

import json
from unittest.mock import Mock

import pytest

from everest.testing.core_utils.common import Requirement
from everest.testing.core_utils.fixtures import *
from everest.testing.core_utils.probe_module import ProbeModule
from ev_iso15118d20_common import wait_for_match


@pytest.mark.asyncio
@pytest.mark.everest_core_config("config-test-ev-board-support-api.yaml")
@pytest.mark.probe_module(connections={"board": [Requirement("board", "main")]})
async def test_external_board_forwards_inlet_voltage_and_acquisition_time(everest_core, connected_mqtt_client):
    everest_core.start(standalone_module="probe")
    probe = ProbeModule(everest_core.get_runtime_session())
    readings = Mock()
    probe.subscribe_variable("board", "inlet_voltage", readings)
    probe.start()
    await probe.wait_to_be_ready()

    sample = {"voltage_V": 0, "timestamp": "2026-01-02T03:04:05.123456789Z", "circuit": "DC"}
    topic = f"{everest_core.mqtt_external_prefix}everest_api/1/ev_board_support/board/m2e/inlet_voltage"
    # The adapter subscribes in its ready(), which can run after the probe is ready, so publish until it forwards.
    for _ in range(20):
        connected_mqtt_client.publish(topic, json.dumps(sample), qos=1).wait_for_publish(timeout=5)
        try:
            await wait_for_match(readings, lambda reading: reading == sample, timeout=0.5)
            break
        except TimeoutError:
            pass
    else:
        pytest.fail("inlet_voltage was never forwarded")
