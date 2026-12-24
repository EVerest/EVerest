# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest
"""K01.FR.101 and K01.FR.102: maxOfflineDuration across a restart of the charging station.

The libocpp unit tests (test_offline_tracker.cpp, test_composite_schedule.cpp) cover the cases that need control over
the wall clock of the charging station, such as a clock that is not set at startup.
"""

import asyncio
from datetime import datetime, timezone

import pytest

# fmt: off
from everest.testing.core_utils.controller.test_controller_interface import TestController
from everest.testing.ocpp_utils.fixtures import *
from everest_test_utils import *  # overrides v21 names with v16 ones; reimport below
from everest.testing.core_utils._configuration.libocpp_configuration_helper import (
    GenericOCPP2XConfigAdjustment,
    OCPP2XConfigVariableIdentifier,
)
from ocpp.v21.datatypes import (
    ChargingProfileCriterionType,
    ChargingProfileType,
    ChargingSchedulePeriodType,
    ChargingScheduleType,
)
from ocpp.v21.enums import (
    ChargingProfileKindEnumType,
    ChargingProfilePurposeEnumType,
    ChargingProfileStatusEnumType,
    ChargingRateUnitEnumType,
    GetChargingProfileStatusEnumType,
)
# fmt: on

SHORT_MAX_OFFLINE_DURATION = 15
LONG_MAX_OFFLINE_DURATION = 3600


def _station_max_profile(profile_id: int, stack_level: int, max_offline_duration: int) -> ChargingProfileType:
    return ChargingProfileType(
        id=profile_id,
        stack_level=stack_level,
        charging_profile_purpose=ChargingProfilePurposeEnumType.charging_station_max_profile,
        charging_profile_kind=ChargingProfileKindEnumType.absolute,
        charging_schedule=[
            ChargingScheduleType(
                id=profile_id,
                charging_rate_unit=ChargingRateUnitEnumType.a,
                charging_schedule_period=[ChargingSchedulePeriodType(start_period=0, limit=16.0)],
                start_schedule=datetime.now(timezone.utc).isoformat(),
            )
        ],
        max_offline_duration=max_offline_duration,
        invalid_after_offline_duration=True,
    )


async def _has_profile(charge_point, profile_id: int) -> bool:
    response = await charge_point.get_charging_profiles_req(
        request_id=profile_id,
        charging_profile=ChargingProfileCriterionType(charging_profile_id=[profile_id]),
    )
    return response.status == GetChargingProfileStatusEnumType.accepted


@pytest.mark.asyncio
@pytest.mark.ocpp_version("ocpp2.1")
@pytest.mark.everest_core_config(get_everest_config_path_str("everest-config-ocpp201.yaml"))
@pytest.mark.ocpp_config_adaptions(
    GenericOCPP2XConfigAdjustment(
        [(OCPP2XConfigVariableIdentifier("InternalCtrlr", "SupportedOcppVersions", "Actual"), "ocpp2.1")]
    )
)
async def test_k01_offline_period_continues_across_restart(
    charge_point_v21,
    central_system_v21: CentralSystem,
    test_controller: TestController,
):
    """K01.FR.101, K01.FR.102: the charging station restarts while offline. The time before the restart counts
    towards maxOfflineDuration, so the profile whose maxOfflineDuration has passed is deleted, because of
    invalidAfterOfflineDuration. The profile with a longer maxOfflineDuration is kept."""
    expired = _station_max_profile(1, 1, SHORT_MAX_OFFLINE_DURATION)
    kept = _station_max_profile(2, 2, LONG_MAX_OFFLINE_DURATION)
    for profile in (expired, kept):
        response = await charge_point_v21.set_charging_profile_req(evse_id=0, charging_profile=profile)
        assert response.status == ChargingProfileStatusEnumType.accepted

    test_controller.disconnect_websocket()
    await asyncio.sleep(2)
    test_controller.stop()
    await asyncio.sleep(SHORT_MAX_OFFLINE_DURATION + 5)
    test_controller.start()

    charge_point = await central_system_v21.wait_for_chargepoint(wait_for_bootnotification=True)
    assert not await _has_profile(charge_point, expired.id), (
        "the profile whose maxOfflineDuration passed during the offline period before the restart was not deleted")
    assert await _has_profile(charge_point, kept.id), "the profile with the longer maxOfflineDuration was deleted"
