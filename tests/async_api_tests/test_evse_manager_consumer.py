# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest

"""External API tests for the force_unlock command of the evse_manager_consumer_API bridge.

The EvseManager can be configured to answer force_unlock only once the connector lock
confirmed the unlock, which takes up to connector_unlock_confirmation_timeout_ms. Tested
here is that the bridge stays responsive during that time: it serves other requests and
the communication check of the client, and it maps the result to the boolean reply.
A probe module stands in for the EvseManager and holds force_unlock back until the test
releases it.
"""

import asyncio
import json
import os
import threading
import time
import uuid
from queue import Empty, Queue

import pytest
import pytest_asyncio

from everest.testing.core_utils.everest_core import EverestCore
from everest.testing.core_utils.probe_module import ProbeModule
from everest.testing.core_utils.fixtures import *

from test_system import AsyncApiMqttHandler

API_BASE = "everest_api/1/evse_manager_consumer/evse_api"
EVSE_MANAGER = "ProbeModuleEvseManager"
COMMUNICATION_CHECK_TIMEOUT_S = 2  # cfg_communication_check_to_s of the config
COMMUNICATION_CHECK_PERIOD_S = 0.2
REPLY_TIMEOUT_S = 5

OTHER_COMMANDS = {
    "enable_disable": True,
    "authorize_response": None,
    "withdraw_authorization": None,
    "reserve": True,
    "cancel_reservation": None,
    "pause_charging": True,
    "resume_charging": True,
    "stop_transaction": True,
    "external_ready_to_start_charging": True,
    "set_plug_and_charge_configuration": None,
    "update_allowed_energy_transfer_modes": "Rejected",
    "set_der_available": "Rejected",
}


class EvseManagerBackend:
    """An EvseManager whose force_unlock returns only once the test releases it."""

    def __init__(self):
        self.force_unlock_result = "Unlocked"
        self.force_unlock_entered = threading.Event()
        self.force_unlock_release = threading.Event()
        self.force_unlock_release.set()

    def hold_force_unlock(self):
        self.force_unlock_entered.clear()
        self.force_unlock_release.clear()

    def get_evse(self, _args: dict) -> dict:
        return {"id": 1, "connectors": [{"id": 1, "charge_mode": "AC", "hlc_capable": False}]}

    def force_unlock(self, _args: dict) -> str:
        self.force_unlock_entered.set()
        self.force_unlock_release.wait(timeout=60)
        return self.force_unlock_result


class CommunicationFaults:
    """Follows generic/CommunicationFault of the bridge."""

    def __init__(self):
        self.raised = []
        self.active = False

    def on_raised(self, _error):
        self.raised.append(time.monotonic())
        self.active = True

    def on_cleared(self, _error):
        self.active = False


@pytest_asyncio.fixture
async def async_api_mqtt_handler(everest_core: EverestCore) -> AsyncApiMqttHandler:
    broker = os.environ.get("MQTT_SERVER_ADDRESS", "localhost")
    handler = AsyncApiMqttHandler(broker, 1883, everest_core.mqtt_external_prefix)
    await handler.start()
    yield handler
    await handler.stop()


@pytest.fixture
def backend() -> EvseManagerBackend:
    backend = EvseManagerBackend()
    yield backend
    backend.force_unlock_release.set()


@pytest.fixture
def communication_faults() -> CommunicationFaults:
    return CommunicationFaults()


@pytest.fixture
def probe_module(everest_core: EverestCore, backend: EvseManagerBackend,
                 communication_faults: CommunicationFaults) -> ProbeModule:
    everest_core.start(standalone_module="probe")
    probe_module = ProbeModule(everest_core.get_runtime_session())

    probe_module.implement_command(EVSE_MANAGER, "get_evse", backend.get_evse)
    probe_module.implement_command(EVSE_MANAGER, "force_unlock", backend.force_unlock)
    for command, result in OTHER_COMMANDS.items():
        probe_module.implement_command(EVSE_MANAGER, command, lambda _args, result=result: result)
    probe_module.subscribe_error("evse_api", "generic/CommunicationFault",
                                 communication_faults.on_raised, communication_faults.on_cleared)

    probe_module.start()
    return probe_module


@pytest_asyncio.fixture
async def communication_check(everest_core: EverestCore, async_api_mqtt_handler: AsyncApiMqttHandler):
    """Sends the communication check of a client that is alive."""

    async def send():
        while True:
            await async_api_mqtt_handler.publish(
                f"{everest_core.mqtt_external_prefix}{API_BASE}/m2e/communication_check", "true")
            await asyncio.sleep(COMMUNICATION_CHECK_PERIOD_S)

    task = asyncio.create_task(send())
    yield
    task.cancel()


async def _subscribe_to_queue(handler: AsyncApiMqttHandler, topic: str) -> Queue:
    queue = Queue()

    async def on_message(payload: str):
        queue.put(json.loads(payload))

    await handler.register_handler(topic, on_message)
    return queue


async def _wait_for(condition, timeout: float) -> bool:
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        if condition():
            return True
        await asyncio.sleep(0.05)
    return condition()


async def _get(queue: Queue, timeout: float):
    """The next reply, or None if there is none in time. Does not block the event loop."""
    reply = []

    def available():
        try:
            reply.append(queue.get_nowait())
            return True
        except Empty:
            return False

    return reply[0] if await _wait_for(available, timeout) else None


async def _request(handler: AsyncApiMqttHandler, prefix: str, command: str, payload=None) -> Queue:
    """Sends one request and returns the queue its reply arrives in."""
    reply_topic = f"{API_BASE}/e2m/{command}/{uuid.uuid4()}"
    queue = await _subscribe_to_queue(handler, f"{prefix}{reply_topic}")
    request = {"headers": {"replyTo": reply_topic}}
    if payload is not None:
        request["payload"] = payload
    await handler.publish(f"{prefix}{API_BASE}/m2e/{command}", json.dumps(request))
    return queue


async def _wait_until_bridge_answers(handler: AsyncApiMqttHandler, prefix: str):
    """The bridge subscribes its m2e topics in ready(), a request published before that is lost."""
    end = time.monotonic() + 15
    while time.monotonic() < end:
        if await _get(await _request(handler, prefix, "get_evse"), 0.5) is not None:
            return
    raise TimeoutError("the bridge does not answer get_evse")


@pytest.mark.asyncio
@pytest.mark.everest_core_config("probe-evse-manager-consumer.yaml")
@pytest.mark.parametrize("result, expected_reply",
                         [("Unlocked", True), ("UnlockFailed", False), ("NotSupported", False)])
async def test_force_unlock_replies_true_only_for_unlocked(
    everest_core: EverestCore,
    async_api_mqtt_handler: AsyncApiMqttHandler,
    backend: EvseManagerBackend,
    probe_module: ProbeModule,
    result, expected_reply,
):
    prefix = everest_core.mqtt_external_prefix
    await _wait_until_bridge_answers(async_api_mqtt_handler, prefix)
    backend.force_unlock_result = result

    reply = await _get(await _request(async_api_mqtt_handler, prefix, "force_unlock", 1), REPLY_TIMEOUT_S)

    assert reply is expected_reply


@pytest.mark.asyncio
@pytest.mark.everest_core_config("probe-evse-manager-consumer.yaml")
async def test_other_requests_are_answered_while_force_unlock_waits(
    everest_core: EverestCore,
    async_api_mqtt_handler: AsyncApiMqttHandler,
    backend: EvseManagerBackend,
    probe_module: ProbeModule,
):
    prefix = everest_core.mqtt_external_prefix
    await _wait_until_bridge_answers(async_api_mqtt_handler, prefix)
    backend.hold_force_unlock()

    unlock_reply = await _request(async_api_mqtt_handler, prefix, "force_unlock", 1)
    assert await _wait_for(backend.force_unlock_entered.is_set, REPLY_TIMEOUT_S)

    evse = await _get(await _request(async_api_mqtt_handler, prefix, "get_evse"), REPLY_TIMEOUT_S)
    assert evse is not None, "get_evse is not answered while force_unlock waits"
    assert unlock_reply.empty()

    backend.force_unlock_release.set()
    assert await _get(unlock_reply, REPLY_TIMEOUT_S) is True


@pytest.mark.asyncio
@pytest.mark.everest_core_config("probe-evse-manager-consumer.yaml")
async def test_communication_check_is_served_while_force_unlock_waits(
    everest_core: EverestCore,
    async_api_mqtt_handler: AsyncApiMqttHandler,
    backend: EvseManagerBackend,
    communication_faults: CommunicationFaults,
    probe_module: ProbeModule,
    communication_check,
):
    prefix = everest_core.mqtt_external_prefix
    await _wait_until_bridge_answers(async_api_mqtt_handler, prefix)
    # the fault of the time before the first communication check is cleared by now or soon
    assert await _wait_for(lambda: not communication_faults.active, REPLY_TIMEOUT_S)
    raised_before = len(communication_faults.raised)
    backend.hold_force_unlock()

    unlock_reply = await _request(async_api_mqtt_handler, prefix, "force_unlock", 1)
    assert await _wait_for(backend.force_unlock_entered.is_set, REPLY_TIMEOUT_S)
    await asyncio.sleep(2.5 * COMMUNICATION_CHECK_TIMEOUT_S)

    assert len(communication_faults.raised) == raised_before, \
        "the bridge raised CommunicationFault although the client kept sending communication_check"

    backend.force_unlock_release.set()
    assert await _get(unlock_reply, REPLY_TIMEOUT_S) is True
