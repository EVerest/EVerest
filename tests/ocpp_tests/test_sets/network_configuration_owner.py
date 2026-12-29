# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest

"""Scenarios of an external application that owns the network connection profiles, NetworkConfigurationPriority
included. They hold for every OCPP version; the test sets of the versions run them with their configuration."""

import asyncio
import json
from copy import deepcopy
from typing import Dict, List, Optional

from everest.testing.core_utils import EverestConfigAdjustmentStrategy
from everest.testing.core_utils._configuration.libocpp_configuration_helper import (
    GenericOCPP2XConfigAdjustment,
    OCPP2XConfigVariableIdentifier,
    OCPPConfigAdjustmentStrategyWrapper,
)

from device_model_api_client import DeviceModelApiConfigAdjustment, ExternalOwnerApp, start_everest
from everest_test_utils import received_calls, stop_csms

NETWORK_OWNER = "network"
CONSUMER_API_MODULE_ID = "ocpp_api"
PASSWORD = "0123456789abcdef"
# Longer than a failover to the next slot takes with one connection attempt per slot
NO_FAILOVER_S = 20
PRIORITY = ({"name": "OCPPCommCtrlr"}, "NetworkConfigurationPriority")
SECURITY_PROFILE = ({"name": "SecurityCtrlr"}, "SecurityProfile")

OWNER_MODULE = DeviceModelApiConfigAdjustment({"cfg_expected_owners": NETWORK_OWNER})


class ConsumerApiConfigAdjustment(EverestConfigAdjustmentStrategy):
    """Adds the ocpp_consumer_API module, which the scenarios read the device model with"""

    def adjust_everest_configuration(self, everest_config: Dict):
        adjusted = deepcopy(everest_config)
        adjusted["active_modules"][CONSUMER_API_MODULE_ID] = {
            "module": "ocpp_consumer_API",
            "config_module": {"cfg_communication_check_to_s": 0},
            "connections": {
                "ocpp": [{"module_id": "ocpp", "implementation_id": "ocpp_generic"}],
                "data_transfer": [{"module_id": "ocpp", "implementation_id": "data_transfer"}],
            },
        }
        return adjusted


def _leave_network_configuration_to_the_owner(config: dict) -> dict:
    config = {name: component for name, component in config.items() if not name.startswith("NetworkConfiguration_")}
    comm_ctrlr = config["OCPPCommCtrlr"]
    del comm_ctrlr["properties"]["NetworkConfigurationPriority"]
    comm_ctrlr["required"].remove("NetworkConfigurationPriority")
    adjustments = GenericOCPP2XConfigAdjustment([
        # Its profiles would be written into the slots if none of the priority had a URL
        (OCPP2XConfigVariableIdentifier("InternalCtrlr", "NetworkConnectionProfiles"), ""),
        (OCPP2XConfigVariableIdentifier("OCPPCommCtrlr", "NetworkProfileConnectionAttempts"), 1),
        (OCPP2XConfigVariableIdentifier("SecurityCtrlr", "SecurityProfile"), 0),
        (OCPP2XConfigVariableIdentifier("InternalCtrlr", "AllowSecurityLevelZeroConnections"), True),
    ])
    return adjustments.adjust_ocpp_configuration(config)


COMPONENT_CONFIG_WITHOUT_NETWORK = OCPPConfigAdjustmentStrategyWrapper(_leave_network_configuration_to_the_owner)


def slot_component(slot: int) -> Dict:
    return {"name": "NetworkConfiguration", "instance": str(slot)}


def csms_url(csms) -> str:
    return f"ws://127.0.0.1:{csms.port}"


def is_connected(csms) -> bool:
    return any(connection.open for connection in csms.ws_server.websockets)


def slot_profile(csms, security_profile: int = 0) -> Dict[str, str]:
    return {
        "OcppCsmsUrl": csms_url(csms),
        "SecurityProfile": str(security_profile),
        "OcppInterface": "Any",
        "OcppTransport": "JSON",
        "MessageTimeout": "30",
        "Identity": csms.chargepoint_id,
        "BasicAuthPassword": PASSWORD,
    }


class NetworkOwner:
    """Owns the network connection profiles and keeps their values, as an integrator does"""

    CHARACTERISTICS = {
        "OcppCsmsUrl": {"data_type": "string", "max_limit": 2000},
        "SecurityProfile": {"data_type": "integer", "min_limit": 0, "max_limit": 3},
        "OcppInterface": {"data_type": "OptionList", "values_list": "Wired0,Wireless0,Any"},
        "OcppTransport": {"data_type": "OptionList", "values_list": "JSON"},
        "MessageTimeout": {"data_type": "integer", "min_limit": 1},
        "Identity": {"data_type": "string", "max_limit": 48},
        "BasicAuthPassword": {"data_type": "string", "max_limit": 64},
    }

    def __init__(self, app: ExternalOwnerApp, slots: Dict[int, Dict[str, str]], priority: str):
        self.app = app
        self.slots = slots
        self.priority = priority

    def registration(self) -> Dict:
        def variable(name, value, characteristics, mutability="ReadOnly"):
            return {"variable": {"name": name},
                    "characteristics": {"supports_monitoring": mutability != "WriteOnly", **characteristics},
                    "attributes": [{"type": "Actual", "value": value, "mutability": mutability}]}

        components = [{
            "component": slot_component(slot),
            "variables": [variable(name, value, self.CHARACTERISTICS[name],
                                   "WriteOnly" if name == "BasicAuthPassword" else "ReadOnly")
                          for name, value in profile.items()],
        } for slot, profile in self.slots.items()]
        components.append({
            "component": PRIORITY[0],
            "variables": [variable(PRIORITY[1], self.priority, {"data_type": "SequenceList", "values_list": "1,2"})],
        })
        return {"owner": NETWORK_OWNER, "components": components}

    async def start(self):
        await self.app.connect()
        self.app.register(self.registration())

    def _keep(self):
        """The application republishes this registration at the next start of EVerest"""
        self.app.registrations[NETWORK_OWNER] = self.registration()

    def change_slot(self, slot: int, values: Dict[str, str]):
        self.slots[slot].update(values)
        self._keep()
        for name, value in values.items():
            self.app.report(slot_component(slot), name, value, NETWORK_OWNER)

    def change_priority(self, priority: str):
        self.priority = priority
        self._keep()
        self.app.report(*PRIORITY, priority, NETWORK_OWNER)


class LocalConfigurationClient:
    """Reads the OCPP configuration through the ocpp_consumer_API"""

    BASE = f"everest_api/1/ocpp_consumer/{CONSUMER_API_MODULE_ID}/"

    def __init__(self, app: ExternalOwnerApp):
        self.app = app
        self._requests = 0

    async def _request(self, operation: str, payload: Dict) -> List[Dict]:
        self._requests += 1
        reply_to = f"{self.BASE}e2m/{operation}/network_owner_{self._requests}"
        client, prefix = self.app._client, self.app.prefix
        loop = asyncio.get_running_loop()
        reply = loop.create_future()

        def resolve(message):
            if not reply.done():
                reply.set_result(json.loads(message))

        client.message_callback_add(prefix + reply_to,
                                    lambda _c, _u, msg: loop.call_soon_threadsafe(resolve, msg.payload))
        client.subscribe(prefix + reply_to, 1)
        try:
            client.publish(f"{prefix}{self.BASE}m2e/{operation}",
                           json.dumps({"headers": {"replyTo": reply_to}, "payload": payload}), qos=1)
            return (await asyncio.wait_for(reply, 15))["items"]
        finally:
            client.message_callback_remove(prefix + reply_to)
            client.unsubscribe(prefix + reply_to)

    @staticmethod
    def _component_variable(component: Dict, variable: str) -> Dict:
        return {"component": component, "variable": {"name": variable}}

    async def read(self, component: Dict, variable: str) -> Optional[str]:
        result = await self._request("get_variables", {"items": [
            {"component_variable": self._component_variable(component, variable)}]})
        assert result[0]["status"] == "Accepted", result
        return result[0].get("value")


async def assert_registered(owner: NetworkOwner, count: int = 1):
    result = await owner.app.wait_for_result(NETWORK_OWNER, count=count)
    assert (result["status"], result["rejected"]) == ("Accepted", []), result


async def restart(test_controller, csms, timeout: float = 60):
    await asyncio.to_thread(test_controller.stop)
    return await start_everest(test_controller, csms, timeout)


async def inactive_slot_is_used_at_the_next_connection(app, central_system, second_csms, test_controller):
    """The owner fills slot 2 and puts it first while slot 1 is connected. The connection stays, and the next
    attempt uses slot 2 without a restart."""
    owner = NetworkOwner(app, {1: slot_profile(central_system),
                               2: {**slot_profile(central_system), "OcppCsmsUrl": "ws://127.0.0.1:1"}}, "1")
    await owner.start()
    await start_everest(test_controller, central_system)
    await assert_registered(owner)

    owner.change_slot(2, {"OcppCsmsUrl": csms_url(second_csms)})
    owner.change_priority("2,1")
    await asyncio.sleep(3)
    assert is_connected(central_system) and not is_connected(second_csms)

    await stop_csms(central_system)
    charge_point = await second_csms.wait_for_chargepoint(timeout=60)
    assert received_calls(charge_point, "BootNotification")
    local = LocalConfigurationClient(app)
    active = await local.read({"name": "OCPPCommCtrlr"}, "ActiveNetworkProfile")
    assert active == "2", f"ActiveNetworkProfile is {active}"
    assert app.writes == []
    return charge_point


async def active_slot_is_used_after_a_restart(app, central_system, second_csms, test_controller):
    """The owner changes the connected slot. The connection stays, and the restart uses the change."""
    owner = NetworkOwner(app, {1: slot_profile(central_system)}, "1")
    await owner.start()
    await start_everest(test_controller, central_system)
    await assert_registered(owner)

    owner.change_slot(1, {"OcppCsmsUrl": csms_url(second_csms)})
    await asyncio.sleep(3)
    assert is_connected(central_system) and not is_connected(second_csms)

    await restart(test_controller, second_csms)
    await assert_registered(owner, count=2)
    assert not is_connected(central_system)


async def only_the_owner_lowers_the_security_profile(app, central_system, second_csms, test_controller,
                                                     csms_tries_to_lower):
    """The charging station connected with security profile 1, and the priority also lists a slot with profile 0.
    Neither the CSMS nor a lost connection nor a restart leads to the lower slot. The owner gets there by taking the
    higher slot off the priority."""
    owner = NetworkOwner(app, {1: slot_profile(central_system, 1), 2: slot_profile(second_csms, 0)}, "1,2")
    await owner.start()
    charge_point = await start_everest(test_controller, central_system)
    await assert_registered(owner)
    local = LocalConfigurationClient(app)
    assert await local.read(*SECURITY_PROFILE) == "1"

    await csms_tries_to_lower(charge_point)
    assert await local.read(*SECURITY_PROFILE) == "1"
    # libocpp skips slot 2, the priority of the owner stays
    assert await local.read(*PRIORITY) == "1,2"

    owner.change_priority("2,1")
    await stop_csms(central_system)
    await asyncio.sleep(NO_FAILOVER_S)
    assert not second_csms.ws_server.websockets

    await asyncio.to_thread(test_controller.stop)
    await asyncio.to_thread(test_controller.start)
    await assert_registered(owner, count=2)
    await asyncio.sleep(NO_FAILOVER_S)
    assert not second_csms.ws_server.websockets
    assert await LocalConfigurationClient(app).read(*SECURITY_PROFILE) == "1"

    owner.change_priority("2")
    charge_point = await second_csms.wait_for_chargepoint(timeout=60)
    assert received_calls(charge_point, "BootNotification")
    assert await LocalConfigurationClient(app).read(*SECURITY_PROFILE) == "0"
    assert app.writes == []
