# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest

"""UnlockConnectorResponse is sent once the connector lock confirmed the unlock with its lock_state."""

import threading
import time
from copy import deepcopy
from typing import Dict, Optional

import pytest

# fmt: off
from everest.testing.core_utils import EverestConfigAdjustmentStrategy
from everest.testing.ocpp_utils.central_system import CentralSystem

from test_sets.everest_test_utils import *  # Needs to be before the enums below since it overrides the v201 Action enum with the v16 one
from test_sets.everest_test_utils_probe_modules import probe_module
from ocpp.v201.enums import UnlockStatusEnumType
# fmt: on

LOCK_IMPLEMENTATION = "connector_lock"
CONFIRMATION_TIMEOUT_S = 3
FEEDBACK_DELAY_S = 1


class ProbeConnectorLockConfigurationAdjustment(EverestConfigAdjustmentStrategy):
    def adjust_everest_configuration(self, everest_config: Dict):
        adjusted_config = deepcopy(everest_config)
        evse_manager = adjusted_config["active_modules"]["connector_1"]
        evse_manager["connections"]["connector_lock"] = [
            {"module_id": "probe", "implementation_id": LOCK_IMPLEMENTATION}]
        config = evse_manager.setdefault("config_module", {})
        config["connector_unlock_confirmation_timeout_ms"] = CONFIRMATION_TIMEOUT_S * 1000
        return adjusted_config


async def start_connector_lock(probe_module, state_after_unlock: Optional[str]):
    """Provides a connector lock that reports state_after_unlock a moment after each unlock command, or nothing."""

    def report():
        time.sleep(FEEDBACK_DELAY_S)
        probe_module.publish_variable(LOCK_IMPLEMENTATION, "lock_state", state_after_unlock)

    def unlock(_args):
        if state_after_unlock is not None:
            threading.Thread(target=report).start()

    probe_module.implement_command(LOCK_IMPLEMENTATION, "lock", lambda _args: None)
    probe_module.implement_command(LOCK_IMPLEMENTATION, "unlock", unlock)
    probe_module.start()
    await probe_module.wait_to_be_ready()


async def unlock_connector(central_system: CentralSystem):
    charge_point = await central_system.wait_for_chargepoint()
    started = time.monotonic()
    response = await charge_point.unlock_connector_req(evse_id=1, connector_id=1)
    return response.status, time.monotonic() - started


@pytest.mark.asyncio
@pytest.mark.ocpp_version("ocpp2.0.1")
@pytest.mark.everest_core_config("everest-config-ocpp201.yaml")
@pytest.mark.probe_module
@pytest.mark.everest_config_adaptions(ProbeConnectorLockConfigurationAdjustment())
async def test_unlock_connector_waits_for_the_unlocked_report(central_system: CentralSystem, probe_module):
    await start_connector_lock(probe_module, "Unlocked")

    status, duration = await unlock_connector(central_system)

    assert status == UnlockStatusEnumType.unlocked
    assert FEEDBACK_DELAY_S <= duration < CONFIRMATION_TIMEOUT_S


@pytest.mark.asyncio
@pytest.mark.ocpp_version("ocpp2.0.1")
@pytest.mark.everest_core_config("everest-config-ocpp201.yaml")
@pytest.mark.probe_module
@pytest.mark.everest_config_adaptions(ProbeConnectorLockConfigurationAdjustment())
async def test_unlock_connector_fails_without_the_unlocked_report(central_system: CentralSystem, probe_module):
    await start_connector_lock(probe_module, None)

    status, duration = await unlock_connector(central_system)

    assert status == UnlockStatusEnumType.unlock_failed
    assert duration >= CONFIRMATION_TIMEOUT_S
