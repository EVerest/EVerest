# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest

"""An external application owns the network connection profiles in OCPP 1.6."""

import pytest
import pytest_asyncio

# fmt: off
from everest.testing.core_utils.controller.everest_test_controller import EverestTestController
from everest.testing.core_utils.everest_core import EverestCore
from everest.testing.ocpp_utils.central_system import CentralSystem
from everest.testing.ocpp_utils.fixtures import *

from device_model_api_client import ExternalOwnerApp
from everest_test_utils import second_csms
from network_configuration_owner import (
    COMPONENT_CONFIG_WITHOUT_NETWORK,
    OWNER_MODULE,
    ConsumerApiConfigAdjustment,
    active_slot_is_used_after_a_restart,
    inactive_slot_is_used_at_the_next_connection,
    only_the_owner_lowers_the_security_profile,
    slot_component,
)
# fmt: on

pytestmark = [
    pytest.mark.asyncio,
    pytest.mark.ocpp_version("ocpp1.6"),
    pytest.mark.use_temporary_persistent_store,
    pytest.mark.everest_core_config("everest-config-sil-ocpp.yaml"),
    pytest.mark.everest_config_adaptions(OWNER_MODULE, ConsumerApiConfigAdjustment()),
    pytest.mark.ocpp16_component_config_adaptions(COMPONENT_CONFIG_WITHOUT_NETWORK),
]


@pytest_asyncio.fixture
async def app(everest_core: EverestCore):
    app = ExternalOwnerApp(everest_core.mqtt_external_prefix)
    yield app
    if app.connected:
        await app.disconnect()


async def test_inactive_slot_is_used_at_the_next_connection(
        app: ExternalOwnerApp, central_system: CentralSystem, second_csms: CentralSystem,
        test_controller: EverestTestController):
    charge_point = await inactive_slot_is_used_at_the_next_connection(app, central_system, second_csms,
                                                                      test_controller)

    # The connection keys address the connected slot
    response = await charge_point.change_configuration_req(key="AuthorizationKey", value="FEDCBA9876543210")
    assert response.status == "Accepted"
    assert [(write["component"], write["variable"]["name"]) for write in app.writes] == [
        (slot_component(2), "BasicAuthPassword")]


async def test_active_slot_is_used_after_a_restart(
        app: ExternalOwnerApp, central_system: CentralSystem, second_csms: CentralSystem,
        test_controller: EverestTestController):
    await active_slot_is_used_after_a_restart(app, central_system, second_csms, test_controller)


async def test_only_the_owner_lowers_the_security_profile(
        app: ExternalOwnerApp, central_system: CentralSystem, second_csms: CentralSystem,
        test_controller: EverestTestController):
    async def lower(charge_point):
        response = await charge_point.change_configuration_req(key="SecurityProfile", value="0")
        assert response.status == "Rejected"

    await only_the_owner_lowers_the_security_profile(app, central_system, second_csms, test_controller, lower)
