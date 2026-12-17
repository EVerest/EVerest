# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest

"""Error reporting over OCPP 1.6 with ReportInoperativeError false: the error that makes the EVSE inoperative is
reported with status Faulted and its own fields, in place of evse_manager/Inoperative. By default,
evse_manager/Inoperative is reported with status Faulted for as long as any error makes the EVSE inoperative."""

import asyncio
import json
import logging
from copy import deepcopy
from typing import Dict

import pytest

from everest.testing.core_utils.controller.test_controller_interface import TestController
from everest.testing.ocpp_utils.fixtures import charge_point_v16, central_system_v16
from everest.testing.ocpp_utils.charge_point_v16 import ChargePoint16
from everest.testing.ocpp_utils.charge_point_utils import TestUtility, wait_for_and_validate
from everest_test_utils import get_everest_config_path_str
from everest.testing.core_utils._configuration.everest_configuration_strategies.evse_board_support_api_configuration_strategy import \
    EvseBoardSupportApiConfigAdjustment
from everest.testing.core_utils._configuration.everest_configuration_strategies.everest_configuration_strategy import \
    EverestConfigAdjustmentStrategy
from everest.testing.core_utils._configuration.libocpp_configuration_helper import GenericOCPP16ConfigAdjustment

from ocpp.v16.enums import ChargePointErrorCode, ChargePointStatus

BSP_MODULE_ID = "bsp_1"
ERROR_TYPE = "MREC2GroundFailure"
ERROR_MESSAGE = "test error message"
CAUSED_BY_INFO = f"caused_by:evse_board_support/{ERROR_TYPE}"
MREC_VENDOR_ID = "https://chargex.inl.gov"
MREC_VENDOR_ERROR_CODE = "CX002"
GROUND_FAILURE = {
    "error_code": ChargePointErrorCode.ground_failure,
    "vendor_id": MREC_VENDOR_ID,
    "vendor_error_code": MREC_VENDOR_ERROR_CODE,
}

OVER_CURRENT_TYPE = "MREC4OverCurrentFailure"
OVER_CURRENT_CAUSED_BY_INFO = f"caused_by:evse_board_support/{OVER_CURRENT_TYPE}"[:50]
OVER_CURRENT = {
    "error_code": ChargePointErrorCode.over_current_failure,
    "vendor_id": MREC_VENDOR_ID,
    "vendor_error_code": "CX004",
}
# does not block charging
HIGH_TEMPERATURE_TYPE = "MREC3HighTemperature"
HIGH_TEMPERATURE = {
    "error_code": ChargePointErrorCode.high_temperature,
    "vendor_id": MREC_VENDOR_ID,
    "vendor_error_code": "CX003",
}

HOLD_TIME_MS = 2000
INITIAL_STATUS_NOTIFICATION_TIMEOUT_S = 60


class ReportCausesOfInoperativeConfigAdjustment(EverestConfigAdjustmentStrategy):
    def adjust_everest_configuration(self, everest_config: Dict) -> Dict:
        adjusted_config = deepcopy(everest_config)
        config_module = adjusted_config["active_modules"]["ocpp"]["config_module"]
        config_module["ReportInoperativeError"] = False
        config_module["ErrorReportHoldTimeMs"] = HOLD_TIME_MS
        return adjusted_config


async def _wait_for_connector_available(test_utility: TestUtility, charge_point_v16: ChargePoint16):
    assert await wait_for_and_validate(
        test_utility,
        charge_point_v16,
        "StatusNotification",
        {
            "connector_id": 1,
            "error_code": ChargePointErrorCode.no_error,
            "status": ChargePointStatus.available,
        },
        timeout=INITIAL_STATUS_NOTIFICATION_TIMEOUT_S,
    ), "connector 1 did not report Available after boot"


def _error_topic(test_controller: TestController, action: str) -> str:
    return f"{test_controller._mqtt_external_prefix}everest_api/1/evse_board_support/{BSP_MODULE_ID}/m2e/{action}"


def _raise_error(test_controller: TestController, error_type: str):
    test_controller.publish(
        _error_topic(test_controller, "raise_error"),
        json.dumps({"type": error_type, "message": ERROR_MESSAGE}),
    )


def _clear_error(test_controller: TestController, error_type: str):
    test_controller.publish(_error_topic(test_controller, "clear_error"), json.dumps({"type": error_type}))


async def _let_hold_time_pass():
    await asyncio.sleep(2 * HOLD_TIME_MS / 1000)


def _status_notifications(charge_point_v16: ChargePoint16) -> list:
    """Status and error code of every StatusNotification.req of connector 1, in the order sent"""
    notifications = []
    for entry in charge_point_v16.message_history.messages:
        if entry.initiator != "Chargepoint":
            continue
        message = json.loads(entry.message)
        if message[0] == 2 and message[2] == "StatusNotification" and message[3]["connectorId"] == 1:
            notifications.append((message[3]["status"], message[3]["errorCode"]))
    return notifications


def _error_reports(charge_point_v16: ChargePoint16) -> list:
    """Status, error code and info of every StatusNotification.req that reports an error, in the order sent"""
    reports = []
    for entry in charge_point_v16.message_history.messages:
        if entry.initiator != "Chargepoint":
            continue
        message = json.loads(entry.message)
        if message[0] == 2 and message[2] == "StatusNotification" and \
                message[3]["errorCode"] != ChargePointErrorCode.no_error:
            reports.append((message[3]["status"], message[3]["errorCode"], message[3].get("info")))
    return reports


async def _raise_ground_failure_and_wait_for_faulted(
    test_utility: TestUtility, charge_point_v16: ChargePoint16, test_controller: TestController
):
    await _wait_for_connector_available(test_utility, charge_point_v16)
    _raise_error(test_controller, ERROR_TYPE)
    assert await wait_for_and_validate(
        test_utility,
        charge_point_v16,
        "StatusNotification",
        {"connector_id": 1, "status": ChargePointStatus.faulted, "info": CAUSED_BY_INFO, **GROUND_FAILURE},
    ), "the ground failure was not reported as Faulted"


@pytest.mark.asyncio
@pytest.mark.everest_core_config(
    get_everest_config_path_str("everest-config-sil-ocpp.yaml")
)
@pytest.mark.everest_config_adaptions(EvseBoardSupportApiConfigAdjustment(), ReportCausesOfInoperativeConfigAdjustment())
async def test_held_blocking_error_is_reported_once_as_faulted(
    charge_point_v16: ChargePoint16,
    test_utility: TestUtility,
    test_controller: TestController,
):
    logging.info("######### test_held_blocking_error_is_reported_once_as_faulted #########")
    await _raise_ground_failure_and_wait_for_faulted(test_utility, charge_point_v16, test_controller)

    # a report of the error next to the fault would follow once the hold time has passed
    await asyncio.sleep(2 * HOLD_TIME_MS / 1000)
    faulted = (ChargePointStatus.faulted, ChargePointErrorCode.ground_failure, CAUSED_BY_INFO)
    assert _error_reports(charge_point_v16) == [faulted]

    test_utility.messages.clear()
    test_controller.publish(_error_topic(test_controller, "clear_error"), json.dumps({"type": ERROR_TYPE}))

    assert await wait_for_and_validate(
        test_utility,
        charge_point_v16,
        "StatusNotification",
        {"connector_id": 1, "status": ChargePointStatus.available, "error_code": ChargePointErrorCode.no_error},
    ), "the connector did not return to Available"
    assert _error_reports(charge_point_v16) == [faulted]


@pytest.mark.asyncio
@pytest.mark.everest_core_config(
    get_everest_config_path_str("everest-config-sil-ocpp.yaml")
)
@pytest.mark.everest_config_adaptions(EvseBoardSupportApiConfigAdjustment(), ReportCausesOfInoperativeConfigAdjustment())
@pytest.mark.ocpp_config_adaptions(
    GenericOCPP16ConfigAdjustment([("Internal", "ReportClearedErrors", True)])
)
async def test_held_blocking_error_is_reported_as_cleared_once(
    charge_point_v16: ChargePoint16,
    test_utility: TestUtility,
    test_controller: TestController,
):
    logging.info("######### test_held_blocking_error_is_reported_as_cleared_once #########")
    await _raise_ground_failure_and_wait_for_faulted(test_utility, charge_point_v16, test_controller)

    test_controller.publish(_error_topic(test_controller, "clear_error"), json.dumps({"type": ERROR_TYPE}))

    assert await wait_for_and_validate(
        test_utility,
        charge_point_v16,
        "StatusNotification",
        {
            "connector_id": 1,
            "status": ChargePointStatus.available,
            "error_code": ChargePointErrorCode.no_error,
            "info": f"{MREC_VENDOR_ERROR_CODE} resolved",
            "vendor_id": MREC_VENDOR_ID,
            "vendor_error_code": MREC_VENDOR_ERROR_CODE,
        },
    ), "the connector did not return to Available with the error reported as cleared"


@pytest.mark.asyncio
@pytest.mark.everest_core_config(
    get_everest_config_path_str("everest-config-sil-ocpp.yaml")
)
@pytest.mark.everest_config_adaptions(EvseBoardSupportApiConfigAdjustment(), ReportCausesOfInoperativeConfigAdjustment())
async def test_each_of_two_blocking_errors_is_reported_as_faulted(
    charge_point_v16: ChargePoint16,
    test_utility: TestUtility,
    test_controller: TestController,
):
    logging.info("######### test_each_of_two_blocking_errors_is_reported_as_faulted #########")
    await _raise_ground_failure_and_wait_for_faulted(test_utility, charge_point_v16, test_controller)

    test_utility.messages.clear()
    _raise_error(test_controller, OVER_CURRENT_TYPE)
    assert await wait_for_and_validate(
        test_utility,
        charge_point_v16,
        "StatusNotification",
        {"connector_id": 1, "status": ChargePointStatus.faulted, "info": OVER_CURRENT_CAUSED_BY_INFO, **OVER_CURRENT},
    ), "the over-current was not reported as Faulted"

    await _let_hold_time_pass()
    ground_failure = (ChargePointStatus.faulted, ChargePointErrorCode.ground_failure, CAUSED_BY_INFO)
    over_current = (ChargePointStatus.faulted, ChargePointErrorCode.over_current_failure, OVER_CURRENT_CAUSED_BY_INFO)
    assert _error_reports(charge_point_v16) == [ground_failure, over_current]

    # the connector stays Faulted while one of the two errors is active
    before_first_clear = _status_notifications(charge_point_v16)
    _clear_error(test_controller, ERROR_TYPE)
    await _let_hold_time_pass()
    assert _status_notifications(charge_point_v16) == before_first_clear

    test_utility.messages.clear()
    _clear_error(test_controller, OVER_CURRENT_TYPE)
    assert await wait_for_and_validate(
        test_utility,
        charge_point_v16,
        "StatusNotification",
        {"connector_id": 1, "status": ChargePointStatus.available, "error_code": ChargePointErrorCode.no_error},
    ), "the connector did not return to Available"

    await _let_hold_time_pass()
    assert _error_reports(charge_point_v16) == [ground_failure, over_current]
    assert _status_notifications(charge_point_v16) == before_first_clear + [
        (ChargePointStatus.available, ChargePointErrorCode.no_error)
    ]


@pytest.mark.asyncio
@pytest.mark.everest_core_config(
    get_everest_config_path_str("everest-config-sil-ocpp.yaml")
)
@pytest.mark.everest_config_adaptions(EvseBoardSupportApiConfigAdjustment(), ReportCausesOfInoperativeConfigAdjustment())
async def test_errors_that_do_not_block_charging_are_reported_next_to_a_blocking_error(
    charge_point_v16: ChargePoint16,
    test_utility: TestUtility,
    test_controller: TestController,
):
    logging.info("######### test_errors_that_do_not_block_charging_are_reported_next_to_a_blocking_error #########")
    await _wait_for_connector_available(test_utility, charge_point_v16)

    # an error that does not block charging keeps the status of the connector
    test_utility.messages.clear()
    _raise_error(test_controller, HIGH_TEMPERATURE_TYPE)
    assert await wait_for_and_validate(
        test_utility,
        charge_point_v16,
        "StatusNotification",
        {"connector_id": 1, "status": ChargePointStatus.available, "info": ERROR_MESSAGE, **HIGH_TEMPERATURE},
    ), "the high temperature was not reported with status Available"

    test_utility.messages.clear()
    _raise_error(test_controller, ERROR_TYPE)
    assert await wait_for_and_validate(
        test_utility,
        charge_point_v16,
        "StatusNotification",
        {"connector_id": 1, "status": ChargePointStatus.faulted, "info": CAUSED_BY_INFO, **GROUND_FAILURE},
    ), "the ground failure was not reported as Faulted"

    # raised while the connector is Faulted, it is reported with that status
    test_utility.messages.clear()
    _clear_error(test_controller, HIGH_TEMPERATURE_TYPE)
    await _let_hold_time_pass()
    _raise_error(test_controller, HIGH_TEMPERATURE_TYPE)
    assert await wait_for_and_validate(
        test_utility,
        charge_point_v16,
        "StatusNotification",
        {"connector_id": 1, "status": ChargePointStatus.faulted, "info": ERROR_MESSAGE, **HIGH_TEMPERATURE},
    ), "the high temperature was not reported with status Faulted"

    # the connector leaves Faulted with the error that is still active
    test_utility.messages.clear()
    _clear_error(test_controller, ERROR_TYPE)
    assert await wait_for_and_validate(
        test_utility,
        charge_point_v16,
        "StatusNotification",
        {"connector_id": 1, "status": ChargePointStatus.available, **HIGH_TEMPERATURE},
    ), "the connector did not return to Available with the high temperature still reported"

    test_utility.messages.clear()
    _clear_error(test_controller, HIGH_TEMPERATURE_TYPE)
    assert await wait_for_and_validate(
        test_utility,
        charge_point_v16,
        "StatusNotification",
        {"connector_id": 1, "status": ChargePointStatus.available, "error_code": ChargePointErrorCode.no_error},
    ), "the connector did not report NoError after the last error was cleared"

    await _let_hold_time_pass()
    assert _error_reports(charge_point_v16) == [
        (ChargePointStatus.available, ChargePointErrorCode.high_temperature, ERROR_MESSAGE),
        (ChargePointStatus.faulted, ChargePointErrorCode.ground_failure, CAUSED_BY_INFO),
        (ChargePointStatus.faulted, ChargePointErrorCode.high_temperature, ERROR_MESSAGE),
        (ChargePointStatus.available, ChargePointErrorCode.high_temperature, ERROR_MESSAGE),
    ]


@pytest.mark.asyncio
@pytest.mark.everest_core_config(
    get_everest_config_path_str("everest-config-sil-ocpp.yaml")
)
@pytest.mark.everest_config_adaptions(EvseBoardSupportApiConfigAdjustment())
async def test_by_default_the_connector_stays_faulted_while_the_blocking_errors_change(
    charge_point_v16: ChargePoint16,
    test_utility: TestUtility,
    test_controller: TestController,
):
    logging.info("######### test_by_default_the_connector_stays_faulted_while_the_blocking_errors_change #########")
    await _wait_for_connector_available(test_utility, charge_point_v16)

    async def wait_for_inoperative(vendor_error_code: str, info: str):
        assert await wait_for_and_validate(
            test_utility,
            charge_point_v16,
            "StatusNotification",
            {
                "connector_id": 1,
                "status": ChargePointStatus.faulted,
                "error_code": ChargePointErrorCode.other_error,
                "vendor_error_code": vendor_error_code,
                "info": info,
            },
        ), f"evse_manager/Inoperative was not reported as Faulted with {vendor_error_code}"
        test_utility.messages.clear()

    _raise_error(test_controller, ERROR_TYPE)
    await wait_for_inoperative(ERROR_TYPE, CAUSED_BY_INFO)

    _raise_error(test_controller, OVER_CURRENT_TYPE)
    await wait_for_inoperative(f"{ERROR_TYPE}, {OVER_CURRENT_TYPE}", CAUSED_BY_INFO)

    _clear_error(test_controller, ERROR_TYPE)
    await wait_for_inoperative(OVER_CURRENT_TYPE, OVER_CURRENT_CAUSED_BY_INFO)

    _clear_error(test_controller, OVER_CURRENT_TYPE)
    assert await wait_for_and_validate(
        test_utility,
        charge_point_v16,
        "StatusNotification",
        {"connector_id": 1, "status": ChargePointStatus.available, "error_code": ChargePointErrorCode.no_error},
    ), "the connector did not return to Available"

    # both errors are reported themselves, and the connector does not leave Faulted in between
    reports = _error_reports(charge_point_v16)
    assert (ChargePointStatus.available, ChargePointErrorCode.ground_failure, ERROR_MESSAGE) in reports
    assert (ChargePointStatus.faulted, ChargePointErrorCode.over_current_failure, ERROR_MESSAGE) in reports
    statuses = [status for status, _ in _status_notifications(charge_point_v16)]
    since_faulted = statuses[statuses.index(ChargePointStatus.faulted):]
    first_available = since_faulted.index(ChargePointStatus.available)
    assert ChargePointStatus.faulted not in since_faulted[first_available:]


@pytest.mark.asyncio
@pytest.mark.everest_core_config(
    get_everest_config_path_str("everest-config-sil-ocpp.yaml")
)
@pytest.mark.everest_config_adaptions(EvseBoardSupportApiConfigAdjustment())
@pytest.mark.ocpp_config_adaptions(
    GenericOCPP16ConfigAdjustment([("Internal", "ReportClearedErrors", True)])
)
async def test_by_default_inoperative_is_only_reported_as_cleared_when_it_is(
    charge_point_v16: ChargePoint16,
    test_utility: TestUtility,
    test_controller: TestController,
):
    logging.info("######### test_by_default_inoperative_is_only_reported_as_cleared_when_it_is #########")
    await _wait_for_connector_available(test_utility, charge_point_v16)

    def inoperative_reported_as_cleared() -> list:
        return [info for _, _, info in _error_reports(charge_point_v16)
                if info and info.endswith(" resolved") and not info.startswith("CX")]

    async def wait_for_inoperative(vendor_error_code: str):
        assert await wait_for_and_validate(
            test_utility,
            charge_point_v16,
            "StatusNotification",
            {
                "connector_id": 1,
                "status": ChargePointStatus.faulted,
                "error_code": ChargePointErrorCode.other_error,
                "vendor_error_code": vendor_error_code,
            },
        ), f"evse_manager/Inoperative was not reported as Faulted with {vendor_error_code}"
        test_utility.messages.clear()

    _raise_error(test_controller, ERROR_TYPE)
    await wait_for_inoperative(ERROR_TYPE)
    _raise_error(test_controller, OVER_CURRENT_TYPE)
    await wait_for_inoperative(f"{ERROR_TYPE}, {OVER_CURRENT_TYPE}")
    _clear_error(test_controller, ERROR_TYPE)
    await wait_for_inoperative(OVER_CURRENT_TYPE)

    # evse_manager/Inoperative changed twice and is still active
    await asyncio.sleep(1)
    assert inoperative_reported_as_cleared() == []

    _clear_error(test_controller, OVER_CURRENT_TYPE)
    assert await wait_for_and_validate(
        test_utility,
        charge_point_v16,
        "StatusNotification",
        {
            "connector_id": 1,
            "status": ChargePointStatus.available,
            "error_code": ChargePointErrorCode.no_error,
            "info": f"{OVER_CURRENT_TYPE} resolved",
        },
    ), "evse_manager/Inoperative was not reported as cleared with status Available"
