# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest

"""A module connected to remote_start_validator decides on RequestStartTransaction."""

import time
from copy import deepcopy
from queue import Queue
from typing import Dict
from unittest.mock import Mock

import pytest

# fmt: off
from everest.testing.core_utils import EverestConfigAdjustmentStrategy
from everest.testing.ocpp_utils.central_system import CentralSystem

from test_sets.everest_test_utils import *  # Needs to be before the datatypes below since it overrides the v201 Action enum with the v16 one
from test_sets.everest_test_utils_probe_modules import probe_module
from ocpp.v201.datatypes import IdTokenType
from ocpp.v201.enums import IdTokenEnumType, RequestStartStopStatusEnumType
# fmt: on

VALIDATOR = "ProbeModuleRemoteStartValidator"
TIMEOUT_MS = 3000


class RemoteStartValidatorConfigurationAdjustment(EverestConfigAdjustmentStrategy):
    def adjust_everest_configuration(self, everest_config: Dict):
        adjusted_config = deepcopy(everest_config)
        ocpp = adjusted_config["active_modules"]["ocpp"]
        ocpp["connections"]["remote_start_validator"] = [{"module_id": "probe", "implementation_id": VALIDATOR}]
        ocpp.setdefault("config_module", {})["RemoteStartValidationTimeoutMs"] = TIMEOUT_MS
        return adjusted_config


@pytest.mark.asyncio
@pytest.mark.ocpp_version("ocpp2.0.1")
@pytest.mark.probe_module
@pytest.mark.everest_config_adaptions(RemoteStartValidatorConfigurationAdjustment())
@pytest.mark.parametrize("evse_id, evse_ids", [(1, [1]), (None, [])], ids=["with_evse", "without_evse"])
@pytest.mark.parametrize("verdict", [
    {"status": "Accepted"},
    {"status": "Rejected", "status_info": {"reason_code": "SiteBusy", "additional_info": "try again later"}},
], ids=["accepted", "rejected"])
async def test_remote_start_is_decided_by_the_validator(verdict, evse_id, evse_ids, central_system: CentralSystem,
                                                        probe_module):
    validator = Mock(return_value=verdict)
    results = Queue()
    probe_module.implement_command(VALIDATOR, "validate_remote_start", validator)
    probe_module.implement_command(VALIDATOR, "remote_start_result", lambda arg: results.put(arg["result"]))
    probe_module.start()
    await probe_module.wait_to_be_ready()
    charge_point = await central_system.wait_for_chargepoint()

    request = {"id_token": IdTokenType(id_token="DEADBEEF", type=IdTokenEnumType.iso14443), "remote_start_id": 42}
    if evse_id is not None:
        request["evse_id"] = evse_id
    response = await charge_point.request_start_transaction_req(**request)

    validator.assert_called_once()
    validated = validator.call_args.args[0]["request"]
    request_id = validated.pop("request_id")
    assert request_id
    assert validated == {
        "timeout_ms": TIMEOUT_MS,
        "ocpp_version": "v201",
        "id_token": {"value": "DEADBEEF", "type": "ISO14443"},
        "evse_ids": evse_ids,
        "remote_start_id": 42,
        "has_charging_profile": False,
    }
    if verdict["status"] == "Accepted":
        assert response.status == RequestStartStopStatusEnumType.accepted
    else:
        assert response.status == RequestStartStopStatusEnumType.rejected
        assert response.status_info == verdict["status_info"]
    assert results.get(timeout=10) == {"request_id": request_id, **verdict}


@pytest.mark.asyncio
@pytest.mark.ocpp_version("ocpp2.0.1")
@pytest.mark.probe_module
@pytest.mark.everest_config_adaptions(RemoteStartValidatorConfigurationAdjustment())
async def test_remote_start_is_rejected_when_the_validator_is_too_slow(central_system: CentralSystem, probe_module):
    def slow_validator(arg):
        time.sleep(TIMEOUT_MS / 1000 + 2)
        return {"status": "Accepted"}

    results = Queue()
    probe_module.implement_command(VALIDATOR, "validate_remote_start", slow_validator)
    probe_module.implement_command(VALIDATOR, "remote_start_result", lambda arg: results.put(arg["result"]))
    probe_module.start()
    await probe_module.wait_to_be_ready()
    charge_point = await central_system.wait_for_chargepoint()

    response = await charge_point.request_start_transaction_req(
        id_token=IdTokenType(id_token="DEADBEEF", type=IdTokenEnumType.iso14443), remote_start_id=42, evse_id=1)

    assert response.status == RequestStartStopStatusEnumType.rejected
    assert response.status_info["reason_code"] == "ValidationTimeout"
    result = results.get(timeout=10)
    assert result["status"] == "Rejected"
    assert result["status_info"]["reason_code"] == "ValidationTimeout"
