# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest

"""A module decides on RemoteStartTransaction.req with the remote start validation of the ocpp interface."""

import threading
from copy import deepcopy
from queue import Queue
from typing import Dict, Optional

import pytest

# fmt: off
from everest.testing.core_utils import EverestConfigAdjustmentStrategy
from everest.testing.core_utils.common import Requirement
from everest.testing.ocpp_utils.central_system import CentralSystem

from everest_test_utils import *
from everest_test_utils_probe_modules import probe_module
# fmt: on

from ocpp.v16.enums import RemoteStartStopStatus

TIMEOUT_MS = 400


class RemoteStartValidationConfigurationAdjustment(EverestConfigAdjustmentStrategy):
    def adjust_everest_configuration(self, everest_config: Dict):
        adjusted_config = deepcopy(everest_config)
        ocpp = adjusted_config["active_modules"]["ocpp"]
        config = ocpp.setdefault("config_module", {})
        config["RemoteStartValidationEnabled"] = True
        config["RemoteStartValidationTimeoutMs"] = TIMEOUT_MS
        return adjusted_config


class Validator:
    """Answers every remote start validation request with the given status, or not at all."""

    def __init__(self, probe_module, status: Optional[str]):
        self.requests = Queue()
        self.results = Queue()
        self._probe_module = probe_module
        self._status = status
        probe_module.subscribe_variable("ocpp", "remote_start_validation_request", self._on_request)
        probe_module.subscribe_variable("ocpp", "remote_start_result", self.results.put)

    def _on_request(self, request):
        self.requests.put(request)
        if self._status is not None:
            threading.Thread(target=self._send_verdict, args=(request["request_id"],)).start()

    def _send_verdict(self, request_id: str):
        target = self._probe_module._setup.connections["ocpp"][0]
        self._probe_module._mod.call_command(
            target, "remote_start_verdict", {"verdict": {"request_id": request_id, "status": self._status}})


async def start(probe_module, status: Optional[str]) -> Validator:
    probe_module.start()
    await probe_module.wait_to_be_ready()
    return Validator(probe_module, status)


@pytest.mark.asyncio
@pytest.mark.probe_module(connections={"ocpp": [Requirement("ocpp", "ocpp_generic")]})
@pytest.mark.everest_config_adaptions(RemoteStartValidationConfigurationAdjustment())
@pytest.mark.parametrize("connector_id", [1, None], ids=["with_connector", "without_connector"])
@pytest.mark.parametrize("status", ["Accepted", "Rejected"])
async def test_remote_start_is_decided_by_the_verdict(status, connector_id, central_system: CentralSystem,
                                                      probe_module):
    validator = await start(probe_module, status)
    charge_point = await central_system.wait_for_chargepoint()

    request = {"id_tag": "DEADBEEF"}
    if connector_id is not None:
        request["connector_id"] = connector_id
    response = await charge_point.remote_start_transaction_req(**request)

    validated = validator.requests.get(timeout=10)
    request_id = validated.pop("request_id")
    assert request_id
    assert validated == {
        "ocpp_version": "v16",
        "id_token": {"value": "DEADBEEF", "type": "Central"},
        **({"evse_id": connector_id} if connector_id is not None else {}),
    }
    expected = RemoteStartStopStatus.accepted if status == "Accepted" else RemoteStartStopStatus.rejected
    assert response.status == expected
    assert validator.results.get(timeout=10) == {"request_id": request_id, "status": status}


@pytest.mark.asyncio
@pytest.mark.probe_module(connections={"ocpp": [Requirement("ocpp", "ocpp_generic")]})
@pytest.mark.everest_config_adaptions(RemoteStartValidationConfigurationAdjustment())
async def test_remote_start_is_rejected_without_a_verdict_in_time(central_system: CentralSystem, probe_module):
    validator = await start(probe_module, None)
    charge_point = await central_system.wait_for_chargepoint()

    response = await charge_point.remote_start_transaction_req(id_tag="DEADBEEF", connector_id=1)

    assert response.status == RemoteStartStopStatus.rejected
    result = validator.results.get(timeout=10)
    assert result["status"] == "Rejected"
    assert result["status_info"]["reason_code"] == "ValidationTimeout"
