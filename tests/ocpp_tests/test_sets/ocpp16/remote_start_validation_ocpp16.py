# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest

"""A module connected to remote_start_validator decides on RemoteStartTransaction.req."""

from copy import deepcopy
from queue import Queue
from typing import Dict
from unittest.mock import Mock

import pytest

# fmt: off
from everest.testing.core_utils import EverestConfigAdjustmentStrategy
from everest.testing.ocpp_utils.central_system import CentralSystem

from everest_test_utils import *
from everest_test_utils_probe_modules import probe_module
# fmt: on

from ocpp.v16.enums import RemoteStartStopStatus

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
@pytest.mark.probe_module
@pytest.mark.everest_config_adaptions(RemoteStartValidatorConfigurationAdjustment())
@pytest.mark.parametrize("connector_id, evse_ids", [(1, [1]), (None, [])], ids=["with_connector", "without_connector"])
@pytest.mark.parametrize("status", ["Accepted", "Rejected"])
async def test_remote_start_is_decided_by_the_validator(status, connector_id, evse_ids, central_system: CentralSystem,
                                                        probe_module):
    validator = Mock(return_value={"status": status})
    results = Queue()
    probe_module.implement_command(VALIDATOR, "validate_remote_start", validator)
    probe_module.implement_command(VALIDATOR, "remote_start_result", lambda arg: results.put(arg["result"]))
    probe_module.start()
    await probe_module.wait_to_be_ready()
    charge_point = await central_system.wait_for_chargepoint()

    request = {"id_tag": "DEADBEEF"}
    if connector_id is not None:
        request["connector_id"] = connector_id
    response = await charge_point.remote_start_transaction_req(**request)

    validator.assert_called_once()
    validated = validator.call_args.args[0]["request"]
    request_id = validated.pop("request_id")
    assert request_id
    assert validated == {
        "timeout_ms": TIMEOUT_MS,
        "ocpp_version": "v16",
        "id_token": {"value": "DEADBEEF", "type": "Central"},
        "evse_ids": evse_ids,
        "has_charging_profile": False,
    }
    expected = RemoteStartStopStatus.accepted if status == "Accepted" else RemoteStartStopStatus.rejected
    assert response.status == expected
    assert results.get(timeout=10) == {"request_id": request_id, "status": status}
