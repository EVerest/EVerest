# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest

"""A module decides on RequestStartTransaction with the remote start validation of the ocpp interface."""

import threading
from copy import deepcopy
from queue import Empty, Queue
from typing import Dict, Optional

import pytest

# fmt: off
from everest.testing.core_utils import EverestConfigAdjustmentStrategy
from everest.testing.core_utils.common import Requirement
from everest.testing.ocpp_utils.central_system import CentralSystem

from test_sets.everest_test_utils import *  # Needs to be before the datatypes below since it overrides the v201 Action enum with the v16 one
from test_sets.everest_test_utils_probe_modules import probe_module
from ocpp.v201.datatypes import IdTokenType
from ocpp.v201.enums import IdTokenEnumType, RequestStartStopStatusEnumType
# fmt: on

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
    """Answers every remote start validation request with the given verdict, or not at all."""

    def __init__(self, probe_module, verdict: Optional[dict]):
        self.requests = Queue()
        self.results = Queue()
        self.used = Queue()
        self._probe_module = probe_module
        self._verdict = verdict
        probe_module.subscribe_variable("ocpp", "remote_start_validation_request", self._on_request)
        probe_module.subscribe_variable("ocpp", "remote_start_result", self.results.put)

    def _on_request(self, request):
        self.requests.put(request)
        if self._verdict is not None:
            threading.Thread(target=self.send_verdict, args=(request["request_id"], self._verdict)).start()

    def send_verdict(self, request_id: str, verdict: dict):
        target = self._probe_module._setup.connections["ocpp"][0]
        self.used.put(self._probe_module._mod.call_command(
            target, "remote_start_verdict", {"verdict": {"request_id": request_id, **verdict}}))


async def start(probe_module, verdict: Optional[dict]) -> Validator:
    probe_module.start()
    await probe_module.wait_to_be_ready()
    return Validator(probe_module, verdict)


@pytest.mark.asyncio
@pytest.mark.ocpp_version("ocpp2.0.1")
@pytest.mark.probe_module(connections={"ocpp": [Requirement("ocpp", "ocpp_generic")]})
@pytest.mark.everest_config_adaptions(RemoteStartValidationConfigurationAdjustment())
@pytest.mark.parametrize("evse_id", [1, None], ids=["with_evse", "without_evse"])
@pytest.mark.parametrize("verdict", [
    {"status": "Accepted"},
    {"status": "Rejected", "status_info": {"reason_code": "SiteBusy", "additional_info": "try again later"}},
], ids=["accepted", "rejected"])
async def test_remote_start_is_decided_by_the_verdict(verdict, evse_id, central_system: CentralSystem,
                                                      probe_module):
    validator = await start(probe_module, verdict)
    charge_point = await central_system.wait_for_chargepoint()

    request = {"id_token": IdTokenType(id_token="DEADBEEF", type=IdTokenEnumType.iso14443), "remote_start_id": 42}
    if evse_id is not None:
        request["evse_id"] = evse_id
    response = await charge_point.request_start_transaction_req(**request)

    validated = validator.requests.get(timeout=10)
    request_id = validated.pop("request_id")
    assert request_id
    assert validated == {
        "ocpp_version": "v201",
        "id_token": {"value": "DEADBEEF", "type": "ISO14443"},
        **({"evse_id": evse_id} if evse_id is not None else {}),
        "remote_start_id": 42,
    }
    assert validator.used.get(timeout=10) is True
    if verdict["status"] == "Accepted":
        assert response.status == RequestStartStopStatusEnumType.accepted
    else:
        assert response.status == RequestStartStopStatusEnumType.rejected
        assert response.status_info == verdict["status_info"]
    assert validator.results.get(timeout=10) == {"request_id": request_id, **verdict}


@pytest.mark.asyncio
@pytest.mark.ocpp_version("ocpp2.0.1")
@pytest.mark.probe_module(connections={"ocpp": [Requirement("ocpp", "ocpp_generic")]})
@pytest.mark.everest_config_adaptions(RemoteStartValidationConfigurationAdjustment())
async def test_remote_start_is_rejected_without_a_verdict_in_time(central_system: CentralSystem, probe_module):
    validator = await start(probe_module, None)
    charge_point = await central_system.wait_for_chargepoint()

    response = await charge_point.request_start_transaction_req(
        id_token=IdTokenType(id_token="DEADBEEF", type=IdTokenEnumType.iso14443), remote_start_id=42, evse_id=1)

    assert response.status == RequestStartStopStatusEnumType.rejected
    assert response.status_info["reason_code"] == "ValidationTimeout"
    request_id = validator.requests.get(timeout=10)["request_id"]
    result = validator.results.get(timeout=10)
    assert result["request_id"] == request_id
    assert result["status"] == "Rejected"
    assert result["status_info"]["reason_code"] == "ValidationTimeout"

    # a verdict that comes too late is not used
    validator.send_verdict(request_id, {"status": "Accepted"})
    assert validator.used.get(timeout=10) is False


@pytest.mark.asyncio
@pytest.mark.ocpp_version("ocpp2.0.1")
@pytest.mark.probe_module(connections={"ocpp": [Requirement("ocpp", "ocpp_generic")]})
async def test_remote_start_is_not_validated_by_default(central_system: CentralSystem, probe_module):
    validator = await start(probe_module, {"status": "Rejected"})
    charge_point = await central_system.wait_for_chargepoint()

    response = await charge_point.request_start_transaction_req(
        id_token=IdTokenType(id_token="DEADBEEF", type=IdTokenEnumType.iso14443), remote_start_id=42, evse_id=1)

    assert response.status == RequestStartStopStatusEnumType.accepted
    with pytest.raises(Empty):
        validator.requests.get(timeout=1)
