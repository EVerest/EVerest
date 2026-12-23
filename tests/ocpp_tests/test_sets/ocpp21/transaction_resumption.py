# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest

"""Tests for OCPP 2.1 use case E17: transactions that were active when the charging station restarted unexpectedly,
and use case B13: Reset of type ImmediateAndResume, which keeps the transactions across the restart.

The restart is simulated by stopping and starting EVerest. The CSMS keeps running, so the charging station reconnects
to the same CSMS. In everest-config-ocpp201-e17.yaml the car on connector 1 stays plugged in across the restart, as it
does when the station loses power. The car on connector 2 does not.
"""

import asyncio
import json
import sqlite3
from contextlib import closing
from copy import deepcopy
from datetime import datetime, timedelta, timezone
from pathlib import Path

import pytest

# fmt: off
from everest.testing.core_utils import EverestConfigAdjustmentStrategy
from everest.testing.core_utils.controller.test_controller_interface import TestController
from ocpp.v21.datatypes import *
from ocpp.v21.enums import *
from everest.testing.ocpp_utils.fixtures import *
from everest_test_utils import *  # Needs to be before the enums below since it overrides the v21 Action enum
from ocpp.v21.enums import ResetEnumType, ResetStatusEnumType
from everest.testing.core_utils._configuration.libocpp_configuration_helper import (
    GenericOCPP2XConfigAdjustment,
    OCPP2XConfigVariableIdentifier,
)
from everest.testing.ocpp_utils.charge_point_utils import wait_for_and_validate, TestUtility
# fmt: on

# Seconds between two updates of the last-alive time of an active transaction (EvseManager config
# resume_transaction_alive_interval_s in everest-config-ocpp201-e17.yaml and everest-config-ocpp201-e17-iso.yaml)
ALIVE_INTERVAL_S = 2

# The EvseManager whose car stays plugged in across a restart, and the key of its transaction record
CONNECTOR_1 = "connector_1"
SESSION_RECORD_KEY = f"{CONNECTOR_1}_session"


def ocpp21_config(*variables):
    """Config adjustment for the ocpp_config_adaptions marker: OCPP 2.1 with the energy register in
    TransactionEvent(Ended) and in TransactionEvent(Updated, TxResumed), plus the given (component, variable, value)
    tuples"""
    adjustments = [
        (OCPP2XConfigVariableIdentifier("InternalCtrlr", "SupportedOcppVersions", "Actual"), "ocpp2.1"),
        # TransactionEvent(Ended) carries the end meter value only if a measurand is configured here
        (OCPP2XConfigVariableIdentifier("SampledDataCtrlr", "SampledDataTxEndedMeasurands", "Actual"),
         "Energy.Active.Import.Register"),
        # TransactionEvent(Updated, TxResumed) carries the meter value with context Interruption.End
        (OCPP2XConfigVariableIdentifier("SampledDataCtrlr", "SampledDataTxUpdatedMeasurands", "Actual"),
         "Energy.Active.Import.Register"),
    ]
    for component, variable, value in variables:
        adjustments.append((OCPP2XConfigVariableIdentifier(component, variable, "Actual"), value))
    return GenericOCPP2XConfigAdjustment(adjustments)


def resumption(timeout: str, allow_energy_transfer: str = "true"):
    """TxCtrlr variables of E17 for ocpp21_config"""
    return (("TxCtrlr", "ResumptionTimeout", timeout),
            ("TxCtrlr", "AllowEnergyTransferResumption", allow_energy_transfer))


class UnidentifiedEvStaysPaused(EverestConfigAdjustmentStrategy):
    """Sets resume_transaction_unidentified_ev of both EvseManagers to false: a resumed transaction stays suspended by
    the EVSE if the EV can't be identified as the one that started it"""

    def adjust_everest_configuration(self, everest_config: dict):
        adjusted_config = deepcopy(everest_config)
        for connector in ("connector_1", "connector_2"):
            adjusted_config["active_modules"][connector]["config_module"]["resume_transaction_unidentified_ev"] = False
        return adjusted_config


def capture_transaction_event(captured: list, **expected):
    """Validation function for wait_for_and_validate that matches a TransactionEvent with the given top level fields
    or transactionInfo fields (transaction_id, not_transaction_id, stopped_reason, charging_state) and appends its
    payload to captured"""

    def validate(meta_data, msg, exp_payload):
        payload = msg.payload
        info = payload.get("transactionInfo", {})
        for key, value in expected.items():
            if key == "transaction_id":
                if info.get("transactionId") != value:
                    return False
            elif key == "not_transaction_id":
                if info.get("transactionId") == value:
                    return False
            elif key == "stopped_reason":
                if info.get("stoppedReason") != value:
                    return False
            elif key == "charging_state":
                if info.get("chargingState") != value:
                    return False
            elif payload.get(key) != value:
                return False
        captured.append(payload)
        return True

    return validate


def parse_timestamp(timestamp: str) -> datetime:
    return datetime.fromisoformat(timestamp.replace("Z", "+00:00"))


def energy_import_values(payload: dict, context: str):
    """Energy.Active.Import.Register values without phase and with the given context from a TransactionEvent"""
    values = []
    for meter_value in payload.get("meterValue", []):
        for sampled_value in meter_value.get("sampledValue", []):
            if (sampled_value.get("measurand", "Energy.Active.Import.Register") == "Energy.Active.Import.Register"
                    and "phase" not in sampled_value and sampled_value.get("context") == context):
                values.append(sampled_value["value"])
    return values


def transaction_events(charge_point) -> list:
    """Payloads of all TransactionEvent requests the charge point sent, in the order they were received"""
    return [message.payload for message in received_calls(charge_point, "TransactionEvent")]


def charging_after(charge_point, transaction_id: str, seq_no: int) -> list:
    """TransactionEvents of the transaction with chargingState Charging and a seqNo after seq_no"""
    return [event for event in transaction_events(charge_point)
            if event["transactionInfo"]["transactionId"] == transaction_id
            and event["transactionInfo"].get("chargingState") == "Charging"
            and event["seqNo"] > seq_no]


async def start_charging(central_system, test_controller, test_utility, evse_id: int):
    """Starts EVerest and a remotely started charging session on evse_id. Returns the charge point and the payload of
    TransactionEvent(Started)"""
    test_controller.start()
    charge_point = await central_system.wait_for_chargepoint(wait_for_bootnotification=True)

    await charge_point.request_start_transaction_req(
        id_token=IdTokenType(id_token="DEADBEEF", type="ISO14443"),
        remote_start_id=1,
        evse_id=evse_id,
    )
    test_controller.plug_in(connector_id=evse_id)

    started = []
    assert await wait_for_and_validate(
        test_utility, charge_point, "TransactionEvent", {},
        capture_transaction_event(started, eventType="Started"),
    )
    return charge_point, started[0]


async def wait_for_charging(charge_point, test_utility, transaction_id: str, timeout: float = 10):
    assert await wait_for_and_validate(
        test_utility, charge_point, "TransactionEvent", {},
        capture_transaction_event([], charging_state="Charging", transaction_id=transaction_id),
        timeout=timeout,
    )


async def restart(central_system, test_controller, outage_s: float, power_loss_of=None):
    """Stops EVerest, waits outage_s seconds and starts it again. Returns the charge point after the reconnect and
    the time EVerest was stopped.

    EVerest stops and starts on the same boot of the operating system, so EvseManager sees a crash. If power_loss_of
    is the everest_core fixture, the restart simulates a power loss instead (simulate_power_loss)."""
    stop_time = datetime.now(timezone.utc)
    test_controller.stop()
    if power_loss_of is not None:
        simulate_power_loss(power_loss_of)
    await asyncio.sleep(outage_s)
    test_controller.start()
    charge_point = await central_system.wait_for_chargepoint(wait_for_bootnotification=False)
    return charge_point, stop_time


def assert_ended_after_restart(ended: dict, started: dict, stop_time: datetime, stopped_reason: str = "PowerLoss"):
    """Checks a TransactionEvent(Ended) for a transaction that was interrupted by the restart (E17.FR.20, FR.21,
    FR.22). The stopped reason is PowerLoss after a power loss (TC_E_116 requires PowerLoss) and Reboot after a
    restart the charging station caused, such as a crash."""
    transaction_id = started["transactionInfo"]["transactionId"]
    assert ended["transactionInfo"]["transactionId"] == transaction_id
    assert ended["triggerReason"] == "AbnormalCondition"
    assert ended["transactionInfo"]["stoppedReason"] == stopped_reason
    assert ended["seqNo"] > started["seqNo"]

    # The transaction ends when EvseManager last knew it alive before the restart, not when EVerest started again
    ended_time = parse_timestamp(ended["timestamp"])
    started_time = parse_timestamp(started["timestamp"])
    assert ended_time >= started_time
    assert ended_time <= stop_time + timedelta(seconds=1)
    assert ended_time >= stop_time - timedelta(seconds=ALIVE_INTERVAL_S + 3)

    # The end meter value is not lower than the start meter value
    start_values = energy_import_values(started, "Transaction.Begin")
    end_values = energy_import_values(ended, "Transaction.End")
    assert end_values, f"No Transaction.End energy value in {ended}"
    if start_values:
        assert end_values[-1] >= start_values[0]


def assert_resumed_after_restart(resumed: dict, started: dict, charging_state: str):
    """Checks a TransactionEvent(Updated, TxResumed) for a transaction that was resumed after the restart (E17.FR.14):
    the charging state after the restart is part of the event"""
    assert resumed["transactionInfo"]["transactionId"] == started["transactionInfo"]["transactionId"]
    assert resumed["transactionInfo"]["chargingState"] == charging_state
    assert resumed["seqNo"] > started["seqNo"]
    # The first meter value after the interruption
    resumed_values = energy_import_values(resumed, "Interruption.End")
    assert resumed_values, f"No Interruption.End energy value in {resumed}"
    start_values = energy_import_values(started, "Transaction.Begin")
    if start_values:
        assert resumed_values[0] >= start_values[0]


async def wait_for_resumed(charge_point, test_utility, started: dict, charging_state: str, timeout: float = 30) -> dict:
    """Waits for TransactionEvent(Updated, TxResumed) of the transaction and checks it"""
    resumed = []
    assert await wait_for_and_validate(
        test_utility, charge_point, "TransactionEvent", {},
        capture_transaction_event(resumed, eventType="Updated", triggerReason="TxResumed",
                                  transaction_id=started["transactionInfo"]["transactionId"]),
        timeout=timeout,
    )
    assert_resumed_after_restart(resumed[0], started, charging_state)
    return resumed[0]


async def wait_for_ended(charge_point, test_utility, transaction_id: str, timeout: float = 30) -> dict:
    ended = []
    assert await wait_for_and_validate(
        test_utility, charge_point, "TransactionEvent", {},
        capture_transaction_event(ended, eventType="Ended", transaction_id=transaction_id),
        timeout=timeout,
    )
    return ended[0]


async def stop_resumed_transaction(charge_point, test_utility, transaction_id: str):
    """Stops the resumed transaction remotely and checks that it ends normally, which shows that EvseManager, Auth
    and OCPPmulti continued it as one session"""
    await charge_point.request_stop_transaction_req(transaction_id=transaction_id)
    ended = await wait_for_ended(charge_point, test_utility, transaction_id, timeout=10)
    assert ended["transactionInfo"]["stoppedReason"] == "Remote"


# ---- E17: transactions interrupted by a restart


@pytest.mark.asyncio
@pytest.mark.ocpp_version("ocpp2.1")
@pytest.mark.everest_core_config("everest-config-ocpp201-e17.yaml")
@pytest.mark.use_temporary_persistent_store
@pytest.mark.ocpp_config_adaptions(ocpp21_config(*resumption("0")))
@pytest.mark.parametrize("evse_id", [1, 2], ids=["car_stays_plugged_in", "car_unplugged"])
async def test_E17_ended_after_restart_resumption_disabled(
    central_system_v21: CentralSystem,
    test_controller: TestController,
    test_utility: TestUtility,
    everest_core,
    evse_id: int,
):
    """
    TC_E_114 / TC_E_115: ResumptionTimeout is 0, so the transaction is not resumed. After a power loss the charging
    station sends TransactionEvent(Ended) with triggerReason AbnormalCondition and stoppedReason PowerLoss
    (E17.FR.20, E17.FR.21), with the same transactionId and a continued seqNo.
    """
    _, started = await start_charging(central_system_v21, test_controller, test_utility, evse_id)

    # charge for longer than the last-alive interval
    await asyncio.sleep(ALIVE_INTERVAL_S * 2 + 1)

    charge_point, stop_time = await restart(central_system_v21, test_controller, outage_s=3,
                                            power_loss_of=everest_core)

    ended = await wait_for_ended(charge_point, test_utility, started["transactionInfo"]["transactionId"])
    assert_ended_after_restart(ended, started, stop_time)


@pytest.mark.asyncio
@pytest.mark.ocpp_version("ocpp2.1")
@pytest.mark.everest_core_config("everest-config-ocpp201-e17.yaml")
@pytest.mark.use_temporary_persistent_store
@pytest.mark.ocpp_config_adaptions(ocpp21_config(*resumption("0")))
async def test_E17_ended_after_crash_with_reboot(
    central_system_v21: CentralSystem,
    test_controller: TestController,
    test_utility: TestUtility,
):
    """
    As test_E17_ended_after_restart_resumption_disabled, but EVerest restarts without a power loss, as after a crash:
    the operating system did not boot again. The charging station caused the restart, so the transaction ends with
    stoppedReason Reboot (E17.FR.22), although the System module of the simulation reports the boot reason PowerUp.
    """
    _, started = await start_charging(central_system_v21, test_controller, test_utility, evse_id=1)

    await asyncio.sleep(ALIVE_INTERVAL_S * 2 + 1)

    charge_point, stop_time = await restart(central_system_v21, test_controller, outage_s=3)

    ended = await wait_for_ended(charge_point, test_utility, started["transactionInfo"]["transactionId"])
    assert_ended_after_restart(ended, started, stop_time, stopped_reason="Reboot")


@pytest.mark.asyncio
@pytest.mark.ocpp_version("ocpp2.1")
@pytest.mark.everest_core_config("everest-config-ocpp201-e17.yaml")
@pytest.mark.use_temporary_persistent_store
@pytest.mark.ocpp_config_adaptions(ocpp21_config(*resumption("5")))
async def test_E17_ended_after_restart_resumption_timeout_exceeded(
    central_system_v21: CentralSystem,
    test_controller: TestController,
    test_utility: TestUtility,
    everest_core,
):
    """
    TC_E_116: the station was off for longer than ResumptionTimeout, so the transaction is ended with
    TransactionEvent(Ended), triggerReason AbnormalCondition and stoppedReason PowerLoss (E17.FR.20, E17.FR.21),
    without TxResumed.
    """
    _, started = await start_charging(central_system_v21, test_controller, test_utility, evse_id=1)

    await asyncio.sleep(ALIVE_INTERVAL_S * 2 + 1)

    # ResumptionTimeout + 2 s
    charge_point, stop_time = await restart(central_system_v21, test_controller, outage_s=7,
                                            power_loss_of=everest_core)

    ended = await wait_for_ended(charge_point, test_utility, started["transactionInfo"]["transactionId"])
    assert_ended_after_restart(ended, started, stop_time)
    assert not any(event.get("triggerReason") == "TxResumed" for event in transaction_events(charge_point))


@pytest.mark.asyncio
@pytest.mark.ocpp_version("ocpp2.1")
@pytest.mark.everest_core_config("everest-config-ocpp201-e17.yaml")
@pytest.mark.use_temporary_persistent_store
@pytest.mark.ocpp_config_adaptions(ocpp21_config(*resumption("0"), ("TxCtrlr", "TxStartPoint", "EVConnected")))
async def test_E17_transaction_not_known_to_evse_manager_ended_before_new_transaction(
    central_system_v21: CentralSystem,
    test_controller: TestController,
    test_utility: TestUtility,
):
    """
    With TxStartPoint EVConnected a transaction starts when the car is plugged in, before EvseManager knows a
    transaction (it stores one only after authorization). After the restart OCPPmulti ends it at that time and
    without a meter value from before the restart, since only EvseManager knows when it was last alive. The car is
    still plugged in, so a new transaction starts. TransactionEvent(Ended) of the interrupted transaction is sent
    before TransactionEvent(Started) of the new one, and the new one has another transactionId (TC_E_116 allows a new
    transaction if TxStartPoint is EVConnected).
    """
    test_controller.start()
    charge_point = await central_system_v21.wait_for_chargepoint(wait_for_bootnotification=True)
    test_controller.plug_in(connector_id=1)

    started = []
    assert await wait_for_and_validate(
        test_utility, charge_point, "TransactionEvent", {},
        capture_transaction_event(started, eventType="Started"),
    )
    transaction_id = started[0]["transactionInfo"]["transactionId"]

    await asyncio.sleep(ALIVE_INTERVAL_S * 2 + 1)

    charge_point, stop_time = await restart(central_system_v21, test_controller, outage_s=3)

    ended = await wait_for_ended(charge_point, test_utility, transaction_id)
    new_started = []
    assert await wait_for_and_validate(
        test_utility, charge_point, "TransactionEvent", {},
        capture_transaction_event(new_started, eventType="Started", not_transaction_id=transaction_id),
    )

    assert ended["triggerReason"] == "AbnormalCondition"
    assert ended["transactionInfo"]["stoppedReason"] == "PowerLoss"
    assert ended["seqNo"] > started[0]["seqNo"]
    assert parse_timestamp(ended["timestamp"]) > stop_time

    events = transaction_events(charge_point)
    ended_index = next(i for i, e in enumerate(events)
                       if e["eventType"] == "Ended" and e["transactionInfo"]["transactionId"] == transaction_id)
    new_started_index = next(i for i, e in enumerate(events)
                             if e["eventType"] == "Started" and e["transactionInfo"]["transactionId"] != transaction_id)
    assert ended_index < new_started_index


@pytest.mark.asyncio
@pytest.mark.ocpp_version("ocpp2.1")
@pytest.mark.everest_core_config("everest-config-ocpp201-e17.yaml")
@pytest.mark.use_temporary_persistent_store
@pytest.mark.everest_config_adaptions(EvseManagerResumeTransactionStrategy("PowerLoss,Crash", file_storage=True))
@pytest.mark.ocpp_config_adaptions(ocpp21_config(*resumption("60", "false")))
async def test_E17_resumed_without_energy_transfer(
    central_system_v21: CentralSystem,
    test_controller: TestController,
    test_utility: TestUtility,
    everest_core,
):
    """
    TC_E_112: the outage is shorter than ResumptionTimeout and AllowEnergyTransferResumption is false. After the
    restart the charging station resumes the transaction with TransactionEvent(Updated), triggerReason TxResumed and
    chargingState SuspendedEVSE (E17.FR.10, FR.12, FR.14), and transfers no energy, not even briefly. The transaction
    stays open and can be stopped normally. EvseManager keeps the transaction record in a file of its own
    (resume_transaction_storage_path) instead of the PersistentStore.
    """
    charge_point, started = await start_charging(central_system_v21, test_controller, test_utility, evse_id=1)
    transaction_id = started["transactionInfo"]["transactionId"]
    await wait_for_charging(charge_point, test_utility, transaction_id)

    await asyncio.sleep(ALIVE_INTERVAL_S * 2 + 1)

    charge_point, _ = await restart(central_system_v21, test_controller, outage_s=3, power_loss_of=everest_core)

    resumed = await wait_for_resumed(charge_point, test_utility, started, "SuspendedEVSE")

    # No energy transfer: the transaction is still suspended by the EVSE a while later
    await asyncio.sleep(5)
    assert not charging_after(charge_point, transaction_id, resumed["seqNo"])
    assert not any(event["eventType"] == "Ended" for event in transaction_events(charge_point))

    await stop_resumed_transaction(charge_point, test_utility, transaction_id)


@pytest.mark.asyncio
@pytest.mark.ocpp_version("ocpp2.1")
@pytest.mark.everest_core_config("everest-config-ocpp201-e17.yaml")
@pytest.mark.use_temporary_persistent_store
@pytest.mark.ocpp_config_adaptions(ocpp21_config(*resumption("60")))
async def test_E17_resumed_with_energy_transfer(
    central_system_v21: CentralSystem,
    test_controller: TestController,
    test_utility: TestUtility,
    everest_core,
):
    """
    TC_E_113: the outage is shorter than ResumptionTimeout and AllowEnergyTransferResumption is true. After the
    restart the charging station resumes the transaction with TransactionEvent(Updated), triggerReason TxResumed and
    chargingState Charging (E17.FR.10, FR.11, FR.14). EnergyTransferResumptionRandomRange is not set, so there is no
    delay. The car charges without ISO 15118, so it can't be identified; by default (EvseManager config
    resume_transaction_unidentified_ev) it continues anyway.
    """
    charge_point, started = await start_charging(central_system_v21, test_controller, test_utility, evse_id=1)
    transaction_id = started["transactionInfo"]["transactionId"]
    await wait_for_charging(charge_point, test_utility, transaction_id)

    await asyncio.sleep(ALIVE_INTERVAL_S * 2 + 1)

    charge_point, _ = await restart(central_system_v21, test_controller, outage_s=3, power_loss_of=everest_core)

    await wait_for_resumed(charge_point, test_utility, started, "Charging")
    assert not any(event["eventType"] in ("Started", "Ended") for event in transaction_events(charge_point))

    await stop_resumed_transaction(charge_point, test_utility, transaction_id)


@pytest.mark.asyncio
@pytest.mark.ocpp_version("ocpp2.1")
@pytest.mark.everest_core_config("everest-config-ocpp201-e17.yaml")
@pytest.mark.use_temporary_persistent_store
@pytest.mark.ocpp_config_adaptions(ocpp21_config(*resumption("60")))
@pytest.mark.everest_config_adaptions(UnidentifiedEvStaysPaused())
async def test_E17_unidentified_ev_resumed_paused_if_configured(
    central_system_v21: CentralSystem,
    test_controller: TestController,
    test_utility: TestUtility,
):
    """
    The car charges without ISO 15118, so the charging station can't tell whether it is the car that started the
    transaction. With the EvseManager config resume_transaction_unidentified_ev false the transaction is resumed, but
    suspended by the EVSE, even though AllowEnergyTransferResumption is true. The transaction stays open and can be
    stopped.
    """
    charge_point, started = await start_charging(central_system_v21, test_controller, test_utility, evse_id=1)
    transaction_id = started["transactionInfo"]["transactionId"]
    await wait_for_charging(charge_point, test_utility, transaction_id)

    await asyncio.sleep(ALIVE_INTERVAL_S * 2 + 1)

    charge_point, _ = await restart(central_system_v21, test_controller, outage_s=3)

    resumed = await wait_for_resumed(charge_point, test_utility, started, "SuspendedEVSE")

    await asyncio.sleep(5)
    assert not charging_after(charge_point, transaction_id, resumed["seqNo"])

    await stop_resumed_transaction(charge_point, test_utility, transaction_id)


TX_PROFILE_ID = 100
TX_PROFILE_LIMIT_A = 10.0


def tx_profile(transaction_id: str) -> ChargingProfileType:
    """TxProfile for the transaction that limits the current to TX_PROFILE_LIMIT_A"""
    return ChargingProfileType(
        id=TX_PROFILE_ID,
        stack_level=1,
        charging_profile_purpose=ChargingProfilePurposeEnumType.tx_profile,
        charging_profile_kind=ChargingProfileKindEnumType.relative,
        transaction_id=transaction_id,
        charging_schedule=[ChargingScheduleType(
            id=1,
            charging_rate_unit=ChargingRateUnitEnumType.a,
            charging_schedule_period=[ChargingSchedulePeriodType(start_period=0, limit=TX_PROFILE_LIMIT_A)],
        )],
    )


async def assert_tx_profile_limit_applies(charge_point, evse_id: int):
    """Checks that the composite schedule of evse_id is limited by the TxProfile"""
    response = await charge_point.get_composite_schedule_req(evse_id=evse_id, duration=60,
                                                             charging_rate_unit=ChargingRateUnitEnumType.a)
    assert response.status == GenericStatusEnumType.accepted
    periods = response.schedule["charging_schedule_period"]
    assert periods, f"No periods in {response.schedule}"
    assert periods[0]["limit"] == TX_PROFILE_LIMIT_A


@pytest.mark.asyncio
@pytest.mark.ocpp_version("ocpp2.1")
@pytest.mark.everest_core_config("everest-config-ocpp201-e17.yaml")
@pytest.mark.use_temporary_persistent_store
@pytest.mark.ocpp_config_adaptions(ocpp21_config(*resumption("60")))
async def test_E17_tx_profile_kept_for_resumed_transaction(
    central_system_v21: CentralSystem,
    test_controller: TestController,
    test_utility: TestUtility,
):
    """
    The TxProfile of the transaction survives the restart and applies to the resumed transaction, so the CSMS does
    not need to send it again (ChargingProfilePersistence[TxProfile] is true, E17.FR.15). A CSMS that sends the same
    profile again anyway (TC_E_117_CSMS) replaces it, without a conflict or a second profile.
    """
    charge_point, started = await start_charging(central_system_v21, test_controller, test_utility, evse_id=1)
    transaction_id = started["transactionInfo"]["transactionId"]

    response = await charge_point.set_charging_profile_req(evse_id=1, charging_profile=tx_profile(transaction_id))
    assert response.status == ChargingProfileStatusEnumType.accepted
    await assert_tx_profile_limit_applies(charge_point, evse_id=1)

    await asyncio.sleep(ALIVE_INTERVAL_S * 2 + 1)

    charge_point, _ = await restart(central_system_v21, test_controller, outage_s=3)

    assert await wait_for_and_validate(
        test_utility, charge_point, "TransactionEvent", {},
        capture_transaction_event([], eventType="Updated", triggerReason="TxResumed", transaction_id=transaction_id),
        timeout=30,
    )
    await assert_tx_profile_limit_applies(charge_point, evse_id=1)

    # The CSMS sends the same profile again
    response = await charge_point.set_charging_profile_req(evse_id=1, charging_profile=tx_profile(transaction_id))
    assert response.status == ChargingProfileStatusEnumType.accepted
    await assert_tx_profile_limit_applies(charge_point, evse_id=1)

    response = await charge_point.get_charging_profiles_req(
        request_id=1, evse_id=1,
        charging_profile=ChargingProfileCriterionType(
            charging_profile_purpose=ChargingProfilePurposeEnumType.tx_profile),
    )
    assert response.status == GetChargingProfileStatusEnumType.accepted
    reported = []

    def capture_report(meta_data, msg, exp_payload):
        # The framework also passes responses (CALLRESULT) to this function
        if msg.message_type_id != 2 or msg.action != "ReportChargingProfiles":
            return False
        reported.append(msg.payload)
        return True

    assert await wait_for_and_validate(test_utility, charge_point, "ReportChargingProfiles", {}, capture_report)
    profiles = [profile for report in reported for profile in report["chargingProfile"]]
    assert [profile["id"] for profile in profiles] == [TX_PROFILE_ID]
    assert profiles[0]["transactionId"] == transaction_id

    await stop_resumed_transaction(charge_point, test_utility, transaction_id)


@pytest.mark.asyncio
@pytest.mark.ocpp_version("ocpp2.1")
@pytest.mark.everest_core_config("everest-config-ocpp201-e17.yaml")
@pytest.mark.use_temporary_persistent_store
@pytest.mark.ocpp_config_adaptions(ocpp21_config(*resumption("60")))
async def test_E17_car_unplugged_during_outage_ended(
    central_system_v21: CentralSystem,
    test_controller: TestController,
    test_utility: TestUtility,
    everest_core,
):
    """
    E17.FR.17: the transaction could be resumed, but the car was unplugged while the station had no power (the car on
    connector 2 does not stay plugged in across the restart). EvseManager does not detect a car within its detection
    timeout, so the transaction is ended with stoppedReason PowerLoss, without TxResumed.
    """
    _, started = await start_charging(central_system_v21, test_controller, test_utility, evse_id=2)
    transaction_id = started["transactionInfo"]["transactionId"]

    await asyncio.sleep(ALIVE_INTERVAL_S * 2 + 1)

    charge_point, stop_time = await restart(central_system_v21, test_controller, outage_s=3,
                                            power_loss_of=everest_core)

    ended = await wait_for_ended(charge_point, test_utility, transaction_id)
    assert_ended_after_restart(ended, started, stop_time)
    assert not any(event.get("triggerReason") == "TxResumed" for event in transaction_events(charge_point))


# ---- B13: Reset of type ImmediateAndResume
#
# The System module of the simulation does not reboot, so the reset is completed by stopping and starting EVerest, as
# for E17.


async def reset_immediate_and_resume(charge_point, test_utility, transaction_id: str, expected_status: str):
    """Sends Reset(ImmediateAndResume) and checks the status. If accepted, waits for TransactionEvent(Updated,
    ResetCommand) of the transaction (B13.FR.04)"""
    response = await charge_point.reset_req(type=ResetEnumType.immediate_and_resume)
    assert response.status == expected_status
    if expected_status == ResetStatusEnumType.accepted:
        assert await wait_for_and_validate(
            test_utility, charge_point, "TransactionEvent", {},
            capture_transaction_event([], eventType="Updated", triggerReason="ResetCommand",
                                      transaction_id=transaction_id),
        )


async def assert_paused_before_reset(charge_point, test_utility, transaction_id: str):
    """Checks that the CSMS receives chargingState SuspendedEVSE of a charging transaction before the charging station
    goes offline for a Reset(ImmediateAndResume): the station pauses the transaction first and waits until the CSMS
    has acknowledged its transaction messages, then it disconnects. The System module of the simulation does not
    reboot, so a message that was not sent before the disconnect does not arrive before the test restarts EVerest."""
    assert await wait_for_and_validate(
        test_utility, charge_point, "TransactionEvent", {},
        capture_transaction_event([], eventType="Updated", charging_state="SuspendedEVSE",
                                  transaction_id=transaction_id),
        timeout=10,
    )


async def wait_for_resumed_after_reset(charge_point, test_utility, started: dict, charging_state: str) -> dict:
    """Waits for TransactionEvent(Updated, TxResumed) of the transaction after the reset (B13.FR.30) and checks it"""
    resumed = await wait_for_resumed(charge_point, test_utility, started, charging_state)
    events = transaction_events(charge_point)
    assert not any(event["eventType"] == "Ended" for event in events)
    assert not any(event["eventType"] == "Started" for event in events)
    return resumed


@pytest.mark.asyncio
@pytest.mark.ocpp_version("ocpp2.1")
@pytest.mark.everest_core_config("everest-config-ocpp201-e17.yaml")
@pytest.mark.use_temporary_persistent_store
@pytest.mark.ocpp_config_adaptions(ocpp21_config(*resumption("0")))
async def test_B13_reset_immediate_and_resume_rejected_resumption_disabled(
    central_system_v21: CentralSystem,
    test_controller: TestController,
    test_utility: TestUtility,
):
    """
    TC_B_101: ResumptionTimeout is 0, so the charging station rejects Reset(ImmediateAndResume) (B13.FR.01). The
    transaction goes on.
    """
    charge_point, started = await start_charging(central_system_v21, test_controller, test_utility, evse_id=1)
    transaction_id = started["transactionInfo"]["transactionId"]

    await reset_immediate_and_resume(charge_point, test_utility, transaction_id, ResetStatusEnumType.rejected)

    await asyncio.sleep(3)
    events = transaction_events(charge_point)
    assert not any(event.get("triggerReason") == "ResetCommand" for event in events)
    assert not any(event["eventType"] == "Ended" for event in events)
    await stop_resumed_transaction(charge_point, test_utility, transaction_id)


@pytest.mark.asyncio
@pytest.mark.ocpp_version("ocpp2.1")
@pytest.mark.everest_core_config("everest-config-ocpp201-e17.yaml")
@pytest.mark.use_temporary_persistent_store
@pytest.mark.ocpp_config_adaptions(ocpp21_config(*resumption("1")))
async def test_B13_reset_immediate_and_resume_with_energy_transfer(
    central_system_v21: CentralSystem,
    test_controller: TestController,
    test_utility: TestUtility,
):
    """
    Reset(ImmediateAndResume) during a transaction with AllowEnergyTransferResumption true. The charging station
    accepts it and sends TransactionEvent(Updated, ResetCommand) (B13.FR.03, FR.04). After the restart it resumes the
    transaction with TxResumed and chargingState Charging (FR.24, FR.30), although the reset took longer than
    ResumptionTimeout (FR.23). The car charges without ISO 15118 and can't be identified, which by default does not
    keep the transaction suspended. Unplugging the car ends the resumed transaction as usual.
    """
    charge_point, started = await start_charging(central_system_v21, test_controller, test_utility, evse_id=1)
    transaction_id = started["transactionInfo"]["transactionId"]
    await wait_for_charging(charge_point, test_utility, transaction_id)

    await reset_immediate_and_resume(charge_point, test_utility, transaction_id, ResetStatusEnumType.accepted)
    await assert_paused_before_reset(charge_point, test_utility, transaction_id)
    await asyncio.sleep(3)
    assert not any(event["eventType"] == "Ended" for event in transaction_events(charge_point))

    charge_point, _ = await restart(central_system_v21, test_controller, outage_s=3)

    await wait_for_resumed_after_reset(charge_point, test_utility, started, "Charging")

    test_controller.plug_out(connector_id=1)
    ended = await wait_for_ended(charge_point, test_utility, transaction_id, timeout=10)
    assert ended["transactionInfo"]["stoppedReason"] == "EVDisconnected"
    assert len([event for event in transaction_events(charge_point) if event["eventType"] == "Ended"]) == 1


@pytest.mark.asyncio
@pytest.mark.ocpp_version("ocpp2.1")
@pytest.mark.everest_core_config("everest-config-ocpp201-e17.yaml")
@pytest.mark.use_temporary_persistent_store
@pytest.mark.ocpp_config_adaptions(ocpp21_config(*resumption("60", "false")))
async def test_B13_reset_immediate_and_resume_without_energy_transfer(
    central_system_v21: CentralSystem,
    test_controller: TestController,
    test_utility: TestUtility,
):
    """
    As test_B13_reset_immediate_and_resume_with_energy_transfer, but AllowEnergyTransferResumption is false. The
    resumed transaction reports chargingState SuspendedEVSE and the charging station does not transfer energy
    (B13.FR.14, FR.25).
    """
    charge_point, started = await start_charging(central_system_v21, test_controller, test_utility, evse_id=1)
    transaction_id = started["transactionInfo"]["transactionId"]
    await wait_for_charging(charge_point, test_utility, transaction_id)

    await reset_immediate_and_resume(charge_point, test_utility, transaction_id, ResetStatusEnumType.accepted)
    await assert_paused_before_reset(charge_point, test_utility, transaction_id)
    await asyncio.sleep(3)

    charge_point, _ = await restart(central_system_v21, test_controller, outage_s=3)

    resumed = await wait_for_resumed_after_reset(charge_point, test_utility, started, "SuspendedEVSE")
    await asyncio.sleep(5)
    assert not charging_after(charge_point, transaction_id, resumed["seqNo"])
    await stop_resumed_transaction(charge_point, test_utility, transaction_id)


@pytest.mark.asyncio
@pytest.mark.ocpp_version("ocpp2.1")
@pytest.mark.everest_core_config("everest-config-ocpp201-e17.yaml")
@pytest.mark.use_temporary_persistent_store
@pytest.mark.ocpp_config_adaptions(ocpp21_config(*resumption("60")))
async def test_B13_car_unplugged_during_reset_ended(
    central_system_v21: CentralSystem,
    test_controller: TestController,
    test_utility: TestUtility,
):
    """
    The car was unplugged during the reset (the car on connector 2 does not stay plugged in across the restart).
    EvseManager does not detect a car within its detection timeout and ends the transaction with EVDisconnected,
    without TxResumed.
    """
    charge_point, started = await start_charging(central_system_v21, test_controller, test_utility, evse_id=2)
    transaction_id = started["transactionInfo"]["transactionId"]

    await reset_immediate_and_resume(charge_point, test_utility, transaction_id, ResetStatusEnumType.accepted)
    await asyncio.sleep(3)

    charge_point, _ = await restart(central_system_v21, test_controller, outage_s=3)

    ended = await wait_for_ended(charge_point, test_utility, transaction_id)
    assert ended["transactionInfo"]["stoppedReason"] == "EVDisconnected"
    assert ended["seqNo"] > started["seqNo"]
    assert not any(event.get("triggerReason") == "TxResumed" for event in transaction_events(charge_point))


# ---- ISO 15118: resume only for the EV that started the transaction


def session_record_db(everest_core) -> Path:
    """The PersistentStore database that holds the transaction record of EvseManager connector_1"""
    modules = everest_core.everest_config["active_modules"]
    store = modules[CONNECTOR_1]["connections"]["store"][0]["module_id"]
    return Path(modules[store]["config_module"]["sqlite_db_file_path"])


def read_session_record(everest_core):
    """The transaction record of EvseManager connector_1, None if there is none"""
    with closing(sqlite3.connect(session_record_db(everest_core))) as db:
        row = db.execute("SELECT VALUE FROM KVS WHERE KEY = ?", (SESSION_RECORD_KEY,)).fetchone()
    if row is None or not row[0]:
        return None
    return json.loads(row[0]) or None


def write_session_record(everest_core, record: dict):
    with closing(sqlite3.connect(session_record_db(everest_core))) as db, db:
        db.execute("UPDATE KVS SET VALUE = ? WHERE KEY = ?", (json.dumps(record), SESSION_RECORD_KEY))


async def wait_for_stored_evcc_id(everest_core, timeout_s: float = 10) -> dict:
    """Waits until the transaction record holds the hash of the EV's EVCCID and returns the record"""
    deadline = asyncio.get_running_loop().time() + timeout_s
    while True:
        record = read_session_record(everest_core)
        if record is not None and "evcc_id_hash" in record:
            return record
        assert asyncio.get_running_loop().time() < deadline, f"No EVCCID in the transaction record {record}"
        await asyncio.sleep(0.5)


async def start_iso_charging(central_system, test_controller, test_utility):
    """Starts EVerest and a remotely started AC charging session with ISO 15118-2 on evse 1. Returns the charge point
    and the payload of TransactionEvent(Started) after the transaction reached chargingState Charging"""
    test_controller.start()
    charge_point = await central_system.wait_for_chargepoint(wait_for_bootnotification=True)

    await charge_point.request_start_transaction_req(
        id_token=IdTokenType(id_token="DEADBEEF", type="ISO14443"),
        remote_start_id=1,
        evse_id=1,
    )
    # The EV simulator stores this command and repeats it after a restart, including the ISO 15118 session
    test_controller.plug_in_ac_iso(connector_id=1, payment_type="externalpayment")

    started = []
    assert await wait_for_and_validate(
        test_utility, charge_point, "TransactionEvent", {},
        capture_transaction_event(started, eventType="Started"),
        timeout=30,
    )
    await wait_for_charging(charge_point, test_utility, started[0]["transactionInfo"]["transactionId"], timeout=30)
    return charge_point, started[0]


@pytest.mark.asyncio
@pytest.mark.ocpp_version("ocpp2.1")
@pytest.mark.everest_core_config("everest-config-ocpp201-e17-iso.yaml")
@pytest.mark.use_temporary_persistent_store
@pytest.mark.ocpp_config_adaptions(ocpp21_config(*resumption("60")))
@pytest.mark.everest_config_adaptions(UnidentifiedEvStaysPaused())
async def test_E17_iso15118_same_ev_resumed_with_energy_transfer(
    central_system_v21: CentralSystem,
    test_controller: TestController,
    test_utility: TestUtility,
    everest_core,
):
    """
    The car charges with ISO 15118-2. Its EVCCID is stored with the transaction. After the restart the car starts a
    new ISO 15118 session with the same EVCCID, so the charging station identifies it and resumes the transaction
    with energy transfer (TxResumed, Charging), although an EV that can't be identified would stay suspended
    (resume_transaction_unidentified_ev false).
    """
    charge_point, started = await start_iso_charging(central_system_v21, test_controller, test_utility)
    transaction_id = started["transactionInfo"]["transactionId"]
    record = await wait_for_stored_evcc_id(everest_core)
    assert record["session_uuid"] == transaction_id

    await asyncio.sleep(ALIVE_INTERVAL_S * 2 + 1)

    charge_point, _ = await restart(central_system_v21, test_controller, outage_s=3)

    await wait_for_resumed(charge_point, test_utility, started, "Charging", timeout=60)

    await stop_resumed_transaction(charge_point, test_utility, transaction_id)


@pytest.mark.asyncio
@pytest.mark.ocpp_version("ocpp2.1")
@pytest.mark.everest_core_config("everest-config-ocpp201-e17-iso.yaml")
@pytest.mark.use_temporary_persistent_store
@pytest.mark.ocpp_config_adaptions(ocpp21_config(*resumption("60")))
async def test_E17_iso15118_different_ev_ends_transaction(
    central_system_v21: CentralSystem,
    test_controller: TestController,
    test_utility: TestUtility,
    everest_core,
):
    """
    A different car is plugged in during the outage: the EVCCID it reports after the restart does not match the one
    stored with the transaction. The simulated car can't change its EVCCID, so the test replaces the stored one while
    the station is off. The transaction ends with stoppedReason Other, without TxResumed, although an EV that can't
    be identified would continue it (resume_transaction_unidentified_ev true, the default). The car continues in a new
    session that needs its own authorization.
    """
    charge_point, started = await start_iso_charging(central_system_v21, test_controller, test_utility)
    transaction_id = started["transactionInfo"]["transactionId"]
    await wait_for_stored_evcc_id(everest_core)

    await asyncio.sleep(ALIVE_INTERVAL_S * 2 + 1)

    stop_time = datetime.now(timezone.utc)
    test_controller.stop()
    record = read_session_record(everest_core)
    assert record is not None and record["session_uuid"] == transaction_id
    record["evcc_id_hash"] = "0" * 64
    write_session_record(everest_core, record)
    await asyncio.sleep(3)
    test_controller.start()
    charge_point = await central_system_v21.wait_for_chargepoint(wait_for_bootnotification=False)

    ended = await wait_for_ended(charge_point, test_utility, transaction_id, timeout=60)
    assert ended["transactionInfo"]["stoppedReason"] == "Other"
    assert ended["triggerReason"] == "AbnormalCondition"
    assert parse_timestamp(ended["timestamp"]) <= stop_time + timedelta(seconds=1)
    assert not any(event.get("triggerReason") == "TxResumed" for event in transaction_events(charge_point))

    # The new session starts once the transaction is reported finished; it needs its own authorization
    await asyncio.sleep(2)
    await charge_point.request_start_transaction_req(
        id_token=IdTokenType(id_token="DEADBEEF", type="ISO14443"),
        remote_start_id=2,
        evse_id=1,
    )
    new_started = []
    assert await wait_for_and_validate(
        test_utility, charge_point, "TransactionEvent", {},
        capture_transaction_event(new_started, eventType="Started", not_transaction_id=transaction_id),
        timeout=30,
    )
    new_transaction_id = new_started[0]["transactionInfo"]["transactionId"]
    await wait_for_charging(charge_point, test_utility, new_transaction_id, timeout=30)
    # The new transaction stores the EVCCID of the new car
    record = await wait_for_stored_evcc_id(everest_core)
    assert record["session_uuid"] == new_transaction_id
    assert record["evcc_id_hash"] != "0" * 64
