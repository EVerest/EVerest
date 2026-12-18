# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest

"""UnlockConnector.conf is sent once the connector lock confirmed the unlock with its lock_state."""

import threading
import time
from copy import deepcopy
from typing import Dict, Optional

import pytest

# fmt: off
from everest.framework import error
from everest.testing.core_utils import EverestConfigAdjustmentStrategy
from everest.testing.core_utils.controller.test_controller_interface import TestController
from everest.testing.ocpp_utils.central_system import CentralSystem
from everest.testing.ocpp_utils.charge_point_utils import TestUtility, wait_for_and_validate

from ocpp.v16.enums import ChargePointStatus, UnlockStatus

from everest_test_utils import *
from everest_test_utils_probe_modules import probe_module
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


async def start_connector_lock(probe_module, state_after_unlock: Optional[str], fails_to_unlock: bool = False):
    """Provides a connector lock that answers each unlock command a moment later: with state_after_unlock, or
    with the error ConnectorLockFailedUnlock if fails_to_unlock is set."""

    def report():
        time.sleep(FEEDBACK_DELAY_S)
        if fails_to_unlock:
            probe_module.raise_error(LOCK_IMPLEMENTATION, probe_module._mod.get_error_factory(
                LOCK_IMPLEMENTATION).create_error("connector_lock/ConnectorLockFailedUnlock", "",
                                                  "Lock motor blocked", error.Severity.High))
        else:
            probe_module.publish_variable(LOCK_IMPLEMENTATION, "lock_state", state_after_unlock)

    def unlock(_args):
        if state_after_unlock is not None or fails_to_unlock:
            threading.Thread(target=report).start()

    probe_module.implement_command(LOCK_IMPLEMENTATION, "lock", lambda _args: None)
    probe_module.implement_command(LOCK_IMPLEMENTATION, "unlock", unlock)
    probe_module.start()
    await probe_module.wait_to_be_ready()


async def unlock_connector(central_system: CentralSystem):
    charge_point = await central_system.wait_for_chargepoint()
    started = time.monotonic()
    response = await charge_point.unlock_connector_req(connector_id=1)
    return response.status, time.monotonic() - started


@pytest.mark.asyncio
@pytest.mark.probe_module
@pytest.mark.everest_config_adaptions(ProbeConnectorLockConfigurationAdjustment())
async def test_unlock_connector_waits_for_the_unlocked_report(central_system: CentralSystem, probe_module):
    await start_connector_lock(probe_module, "Unlocked")

    status, duration = await unlock_connector(central_system)

    assert status == UnlockStatus.unlocked
    assert FEEDBACK_DELAY_S <= duration < CONFIRMATION_TIMEOUT_S


@pytest.mark.asyncio
@pytest.mark.probe_module
@pytest.mark.everest_config_adaptions(ProbeConnectorLockConfigurationAdjustment())
async def test_unlock_connector_fails_without_the_unlocked_report(central_system: CentralSystem, probe_module):
    await start_connector_lock(probe_module, None)

    status, duration = await unlock_connector(central_system)

    assert status == UnlockStatus.unlock_failed
    assert duration >= CONFIRMATION_TIMEOUT_S


@pytest.mark.asyncio
@pytest.mark.probe_module
@pytest.mark.everest_config_adaptions(ProbeConnectorLockConfigurationAdjustment())
async def test_unlock_connector_fails_once_the_lock_reports_the_unlock_failure(central_system: CentralSystem,
                                                                               probe_module):
    await start_connector_lock(probe_module, None, fails_to_unlock=True)

    status, duration = await unlock_connector(central_system)

    assert status == UnlockStatus.unlock_failed
    assert FEEDBACK_DELAY_S <= duration < CONFIRMATION_TIMEOUT_S


@pytest.mark.asyncio
@pytest.mark.probe_module
@pytest.mark.everest_config_adaptions(ProbeConnectorLockConfigurationAdjustment())
async def test_unlock_connector_during_a_transaction_stops_it_and_waits_for_the_lock(
        central_system: CentralSystem, probe_module, test_controller: TestController, test_utility: TestUtility,
        test_config):
    await start_connector_lock(probe_module, "Unlocked")
    charge_point = await central_system.wait_for_chargepoint()
    test_controller.plug_in()
    assert await wait_for_and_validate(test_utility, charge_point, "StatusNotification",
                                       {"status": ChargePointStatus.preparing})
    await charge_point.remote_start_transaction_req(
        id_tag=test_config.authorization_info.valid_id_tag_1, connector_id=1)
    assert await wait_for_and_validate(test_utility, charge_point, "StartTransaction", {"connectorId": 1})
    assert await wait_for_and_validate(test_utility, charge_point, "StatusNotification",
                                       {"status": ChargePointStatus.charging})

    started = time.monotonic()
    response = await charge_point.unlock_connector_req(connector_id=1)
    duration = time.monotonic() - started

    assert response.status == UnlockStatus.unlocked
    assert FEEDBACK_DELAY_S <= duration < CONFIRMATION_TIMEOUT_S
    assert await wait_for_and_validate(test_utility, charge_point, "StopTransaction", {"reason": "UnlockCommand"})
