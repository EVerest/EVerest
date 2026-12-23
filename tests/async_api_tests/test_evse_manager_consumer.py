# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest

"""External API tests for requests of the evse_manager_consumer_API bridge that take long.

A request of the client is answered only once the EvseManager has answered the command.
Tested here is that the bridge keeps serving the communication check of the client during
that time, and that it executes the requests in the order they arrived. A probe module
stands in for the EvseManager and holds force_unlock back until the test releases it.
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
    "stop_transaction": True,
    "external_ready_to_start_charging": True,
    "set_plug_and_charge_configuration": None,
    "update_allowed_energy_transfer_modes": "Rejected",
    "set_der_available": "Rejected",
    "prepare_resume_after_reset": True,
    "cancel_resume_after_reset": None,
    "set_transaction_resumption_policy": None,
}


class EvseManagerBackend:
    """An EvseManager whose force_unlock returns only once the test releases it."""

    def __init__(self):
        self.executed = []  # the commands in the order the EvseManager finished them
        self.force_unlock_entered = threading.Event()
        self.force_unlock_release = threading.Event()
        self.force_unlock_release.set()

    def hold_force_unlock(self):
        self.force_unlock_entered.clear()
        self.force_unlock_release.clear()

    def get_evse(self, _args: dict) -> dict:
        self.executed.append("get_evse")
        return {"id": 1, "connectors": [{"id": 1, "charge_mode": "AC", "hlc_capable": False}]}

    def pause_charging(self, _args: dict) -> bool:
        self.executed.append("pause_charging")
        return True

    def resume_charging(self, _args: dict) -> bool:
        self.executed.append("resume_charging")
        return True

    def force_unlock(self, args: dict) -> bool:
        self.force_unlock_entered.set()
        self.force_unlock_release.wait(timeout=60)
        self.executed.append(f"force_unlock {args['connector_id']}")
        return True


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
    probe_module.implement_command(EVSE_MANAGER, "pause_charging", backend.pause_charging)
    probe_module.implement_command(EVSE_MANAGER, "resume_charging", backend.resume_charging)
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
    yield task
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

    # the fault can be observed at all: it is raised once the client stops sending the check
    communication_check.cancel()
    assert await _wait_for(lambda: len(communication_faults.raised) > raised_before,
                           3 * COMMUNICATION_CHECK_TIMEOUT_S), \
        "no CommunicationFault although the client stopped sending communication_check"


@pytest.mark.asyncio
@pytest.mark.everest_core_config("probe-evse-manager-consumer.yaml")
async def test_requests_are_executed_in_the_order_they_arrive(
    everest_core: EverestCore,
    async_api_mqtt_handler: AsyncApiMqttHandler,
    backend: EvseManagerBackend,
    probe_module: ProbeModule,
):
    prefix = everest_core.mqtt_external_prefix
    await _wait_until_bridge_answers(async_api_mqtt_handler, prefix)
    backend.executed.clear()
    backend.hold_force_unlock()

    await _request(async_api_mqtt_handler, prefix, "force_unlock", 1)
    assert await _wait_for(backend.force_unlock_entered.is_set, REPLY_TIMEOUT_S)
    await _request(async_api_mqtt_handler, prefix, "pause_charging")
    await _request(async_api_mqtt_handler, prefix, "get_evse")
    last_reply = await _request(async_api_mqtt_handler, prefix, "resume_charging")
    # a request that overtakes the waiting one has usually been executed by now
    await asyncio.sleep(0.5)

    backend.force_unlock_release.set()
    assert await _get(last_reply, REPLY_TIMEOUT_S) is True
    assert backend.executed == ["force_unlock 1", "pause_charging", "get_evse", "resume_charging"]
