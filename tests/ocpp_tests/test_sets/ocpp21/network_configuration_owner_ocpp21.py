# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest

"""An external application owns the network connection profiles in OCPP 2.1."""

import pytest
import pytest_asyncio

# fmt: off
from everest.testing.core_utils._configuration.libocpp_configuration_helper import (
    GenericOCPP2XConfigAdjustment,
    OCPP2XConfigVariableIdentifier,
)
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
)
# fmt: on

pytestmark = [
    pytest.mark.asyncio,
    pytest.mark.ocpp_version("ocpp2.1"),
    pytest.mark.use_temporary_persistent_store,
    pytest.mark.everest_core_config("everest-config-ocpp201.yaml"),
    pytest.mark.everest_config_adaptions(OWNER_MODULE, ConsumerApiConfigAdjustment()),
    pytest.mark.ocpp_config_adaptions(COMPONENT_CONFIG_WITHOUT_NETWORK, GenericOCPP2XConfigAdjustment([
        (OCPP2XConfigVariableIdentifier("InternalCtrlr", "SupportedOcppVersions"), "ocpp2.1"),
    ])),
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
    await inactive_slot_is_used_at_the_next_connection(app, central_system, second_csms, test_controller)


async def test_active_slot_is_used_after_a_restart(
        app: ExternalOwnerApp, central_system: CentralSystem, second_csms: CentralSystem,
        test_controller: EverestTestController):
    await active_slot_is_used_after_a_restart(app, central_system, second_csms, test_controller)


async def test_only_the_owner_lowers_the_security_profile(
        app: ExternalOwnerApp, central_system: CentralSystem, second_csms: CentralSystem,
        test_controller: EverestTestController):
    async def lower(charge_point):
        written = await charge_point.set_config_variables_req("SecurityCtrlr", "SecurityProfile", "0")
        assert written.set_variable_result[0]["attribute_status"] == "Rejected"
        profile = await charge_point.set_network_profile_req(configuration_slot=2, connection_data={
            "ocppVersion": "OCPP20", "ocppTransport": "JSON", "ocppCsmsUrl": "ws://127.0.0.1:1",
            "messageTimeout": 30, "securityProfile": 0, "ocppInterface": "Wired0"})
        assert profile.status == "Rejected"
        priority = await charge_point.set_config_variables_req("OCPPCommCtrlr", "NetworkConfigurationPriority", "2")
        result = priority.set_variable_result[0]
        assert result["attribute_status"] == "Rejected"
        assert result["attribute_status_info"]["reason_code"] == "NoSecurityDowngrade"

    await only_the_owner_lowers_the_security_profile(app, central_system, second_csms, test_controller, lower)
