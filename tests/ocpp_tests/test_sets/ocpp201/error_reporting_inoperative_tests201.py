# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest

"""Error reporting over OCPP 2.x with ReportInoperativeError: by default evse_manager/Inoperative is reported in a
NotifyEvent.req that names the event of its cause. With false it is not reported, and the errors that cause it are
the only events of the fault."""

import json
import logging
from copy import deepcopy
from typing import Dict

import pytest

from everest.testing.core_utils import EverestConfigAdjustmentStrategy
from everest.testing.core_utils.controller.test_controller_interface import TestController
from everest.testing.ocpp_utils.fixtures import charge_point_v201
from everest.testing.ocpp_utils.charge_point_v201 import ChargePoint201
from everest.testing.ocpp_utils.charge_point_utils import TestUtility, wait_for_and_validate
from everest_test_utils import get_everest_config_path_str
from everest.testing.core_utils._configuration.everest_configuration_strategies.evse_board_support_api_configuration_strategy import \
    EvseBoardSupportApiConfigAdjustment

BSP_MODULE_ID = "bsp_1"
INOPERATIVE_TECH_CODE = "evse_manager/Inoperative"
# both block charging
GROUND_FAILURE_TYPE = "MREC2GroundFailure"
GROUND_FAILURE_TECH_CODE = "CX002"
OVER_CURRENT_TYPE = "MREC4OverCurrentFailure"
OVER_CURRENT_TECH_CODE = "CX004"


class ReportCausesOfInoperativeConfigAdjustment(EverestConfigAdjustmentStrategy):
    def adjust_everest_configuration(self, everest_config: Dict) -> Dict:
        adjusted_config = deepcopy(everest_config)
        adjusted_config["active_modules"]["ocpp"]["config_module"]["ReportInoperativeError"] = False
        return adjusted_config


def _error_topic(test_controller: TestController, action: str) -> str:
    return f"{test_controller._mqtt_external_prefix}everest_api/1/evse_board_support/{BSP_MODULE_ID}/m2e/{action}"


def _raise_error(test_controller: TestController, error_type: str):
    test_controller.publish(_error_topic(test_controller, "raise_error"), json.dumps({"type": error_type}))


def _clear_error(test_controller: TestController, error_type: str):
    test_controller.publish(_error_topic(test_controller, "clear_error"), json.dumps({"type": error_type}))


async def _wait_for_event(test_utility: TestUtility, charge_point_v201: ChargePoint201, tech_code: str, cleared: bool):
    def validate(meta_data, msg, exp_payload):
        return msg.action == "NotifyEvent" and any(
            event_data.get("techCode") == tech_code and event_data.get("cleared") == cleared
            for event_data in msg.payload.get("eventData", [])
        )

    assert await wait_for_and_validate(
        test_utility, charge_point_v201, "NotifyEvent", {}, validate_payload_func=validate
    ), f"no NotifyEvent with techCode {tech_code} and cleared {cleared}"


async def _wait_for_status(test_utility: TestUtility, charge_point_v201: ChargePoint201, status: str):
    def validate(meta_data, msg, exp_payload):
        return msg.action == "StatusNotification" and msg.payload.get("evseId") == 1 and \
            msg.payload.get("connectorStatus") == status

    assert await wait_for_and_validate(
        test_utility, charge_point_v201, "StatusNotification", {}, validate_payload_func=validate
    ), f"EVSE 1 did not report {status}"


def _error_events(charge_point_v201: ChargePoint201) -> list:
    """The eventData of every NotifyEvent.req that reports one of the errors of these tests, in the order sent"""
    tech_codes = (INOPERATIVE_TECH_CODE, GROUND_FAILURE_TECH_CODE, OVER_CURRENT_TECH_CODE)
    events = []
    for entry in charge_point_v201.message_history.messages:
        if entry.initiator != "Chargepoint":
            continue
        message = json.loads(entry.message)
        if message[0] != 2 or message[2] != "NotifyEvent":
            continue
        events.extend(event for event in message[3]["eventData"] if event.get("techCode") in tech_codes)
    return events


@pytest.mark.asyncio
@pytest.mark.ocpp_version("ocpp2.0.1")
@pytest.mark.everest_core_config(
    get_everest_config_path_str("everest-config-ocpp201.yaml")
)
@pytest.mark.everest_config_adaptions(EvseBoardSupportApiConfigAdjustment())
async def test_by_default_inoperative_is_reported_and_names_the_event_of_its_cause(
    charge_point_v201: ChargePoint201,
    test_utility: TestUtility,
    test_controller: TestController,
):
    logging.info("######### test_by_default_inoperative_is_reported_and_names_the_event_of_its_cause #########")

    _raise_error(test_controller, GROUND_FAILURE_TYPE)
    await _wait_for_event(test_utility, charge_point_v201, INOPERATIVE_TECH_CODE, False)
    _clear_error(test_controller, GROUND_FAILURE_TYPE)
    await _wait_for_event(test_utility, charge_point_v201, INOPERATIVE_TECH_CODE, True)

    events = _error_events(charge_point_v201)
    assert [(event["techCode"], event["cleared"]) for event in events] == [
        (GROUND_FAILURE_TECH_CODE, False),
        (INOPERATIVE_TECH_CODE, False),
        (GROUND_FAILURE_TECH_CODE, True),
        (INOPERATIVE_TECH_CODE, True),
    ]
    ground_failure_event_id = events[0]["eventId"]
    assert events[1]["cause"] == ground_failure_event_id
    assert events[3]["cause"] == ground_failure_event_id


@pytest.mark.asyncio
@pytest.mark.ocpp_version("ocpp2.0.1")
@pytest.mark.everest_core_config(
    get_everest_config_path_str("everest-config-ocpp201.yaml")
)
@pytest.mark.everest_config_adaptions(
    EvseBoardSupportApiConfigAdjustment(), ReportCausesOfInoperativeConfigAdjustment()
)
async def test_inoperative_is_not_reported_when_its_causes_are_reported_in_its_place(
    charge_point_v201: ChargePoint201,
    test_utility: TestUtility,
    test_controller: TestController,
):
    logging.info("######### test_inoperative_is_not_reported_when_its_causes_are_reported_in_its_place #########")

    _raise_error(test_controller, GROUND_FAILURE_TYPE)
    await _wait_for_event(test_utility, charge_point_v201, GROUND_FAILURE_TECH_CODE, False)
    await _wait_for_status(test_utility, charge_point_v201, "Faulted")
    _raise_error(test_controller, OVER_CURRENT_TYPE)
    await _wait_for_event(test_utility, charge_point_v201, OVER_CURRENT_TECH_CODE, False)
    _clear_error(test_controller, OVER_CURRENT_TYPE)
    await _wait_for_event(test_utility, charge_point_v201, OVER_CURRENT_TECH_CODE, True)
    _clear_error(test_controller, GROUND_FAILURE_TYPE)
    await _wait_for_event(test_utility, charge_point_v201, GROUND_FAILURE_TECH_CODE, True)
    await _wait_for_status(test_utility, charge_point_v201, "Available")

    assert [(event["techCode"], event["cleared"]) for event in _error_events(charge_point_v201)] == [
        (GROUND_FAILURE_TECH_CODE, False),
        (OVER_CURRENT_TECH_CODE, False),
        (OVER_CURRENT_TECH_CODE, True),
        (GROUND_FAILURE_TECH_CODE, True),
    ]
