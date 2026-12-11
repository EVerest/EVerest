# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest

"""External API tests for the connection status of the ocpp_consumer_API bridge.

The bridge forwards the ocpp interface var connection_status to e2m/connection_status and
additionally derives the deprecated boolean e2m/is_connected from its connected property,
so external consumers written against is_connected keep working unchanged.

Remote starts of the CSMS that wait for a verdict are forwarded to
e2m/remote_start_validation_request, the verdict of the application on
m2e/remote_start_verdict is passed on, and what the CSMS was told is forwarded to
e2m/remote_start_result.
"""

import asyncio
import json
import os
from queue import Empty, Queue

import pytest
import pytest_asyncio

from everest.testing.core_utils.everest_core import EverestCore
from everest.testing.core_utils.probe_module import ProbeModule
from everest.testing.core_utils.fixtures import *

from test_system import AsyncApiMqttHandler

API_BASE = "everest_api/1/ocpp_consumer/ocpp_api"

CONNECTED_STATUS = {
    "connected": True,
    "csms_url": "ws://localhost:9000",
    "identity": "cp001",
    "security_profile": 1,
    "configuration_slot": 2,
    "ocpp_interface": "Wired0",
    "ocpp_transport": "JSON",
    "ocpp_version": "2.0.1",
}


@pytest_asyncio.fixture
async def async_api_mqtt_handler(everest_core: EverestCore) -> AsyncApiMqttHandler:
    broker = os.environ.get("MQTT_SERVER_ADDRESS", "localhost")
    handler = AsyncApiMqttHandler(broker, 1883, everest_core.mqtt_external_prefix)
    await handler.start()
    yield handler
    await handler.stop()


@pytest.fixture
def probe_module(everest_core: EverestCore) -> ProbeModule:
    everest_core.start(standalone_module="probe")
    probe_module = ProbeModule(everest_core.get_runtime_session())

    # the probe provides the ocpp interfaces the bridge requires, so it has to implement
    # all their commands even though this test only exercises published variables
    probe_module.implement_command("ProbeModuleOcpp", "stop", lambda arg: True)
    probe_module.implement_command("ProbeModuleOcpp", "restart", lambda arg: True)
    probe_module.implement_command(
        "ProbeModuleOcpp", "security_event", lambda arg: None)
    probe_module.implement_command(
        "ProbeModuleOcpp", "monitor_variables", lambda arg: None)
    probe_module.implement_command("ProbeModuleOcpp", "get_variables", lambda arg: [])
    probe_module.implement_command("ProbeModuleOcpp", "set_variables", lambda arg: [])
    probe_module.implement_command(
        "ProbeModuleOcpp", "change_availability", lambda arg: {"status": "Accepted"})
    probe_module.implement_command(
        "ProbeModuleOcpp", "monitor_and_get_variables", lambda arg: {"status": "Accepted"})
    probe_module.implement_command(
        "ProbeModuleOcppDataTransfer", "data_transfer", lambda arg: [])

    probe_module.remote_start_verdicts = Queue()
    probe_module.remote_start_verdict_used = True

    def remote_start_verdict(arg):
        probe_module.remote_start_verdicts.put(arg["verdict"])
        return probe_module.remote_start_verdict_used

    probe_module.implement_command("ProbeModuleOcpp", "remote_start_verdict", remote_start_verdict)

    probe_module.notify_info_requests = Queue()

    def notify_info(arg):
        probe_module.notify_info_requests.put(arg["request"])

    probe_module.implement_command("ProbeModuleOcpp", "notify_info", notify_info)

    probe_module.start()
    return probe_module


async def _subscribe_to_queue(handler: AsyncApiMqttHandler, topic: str) -> Queue:
    """Collects the payloads published on an external topic."""
    queue = Queue()

    async def on_message(payload: str):
        queue.put(json.loads(payload))

    await handler.register_handler(topic, on_message)
    return queue


async def _get_from_queue(queue: Queue, deadline: float = 10.0, *, ignore_values=()):
    """Return the next payload other than an explicitly allowed stale value."""
    loop = asyncio.get_event_loop()
    end = loop.time() + deadline
    while loop.time() < end:
        try:
            value = await loop.run_in_executor(None, lambda: queue.get(timeout=0.5))
            if value not in ignore_values:
                return value
        except Empty:
            continue
    raise TimeoutError("no new value received on the external topic")


async def _publish_status_until_received(probe_module: ProbeModule, queues, status: dict,
                                        deadline: float = 15.0):
    """Publishes the internal var until every external topic has answered.

    The internal publication is a one-shot event, so it is repeated until the bridge has
    subscribed and forwarded it. Returns the first payload received per queue.
    """
    loop = asyncio.get_event_loop()
    end = loop.time() + deadline
    received = [None] * len(queues)
    while loop.time() < end:
        probe_module.publish_variable(
            "ProbeModuleOcpp", "connection_status", status)
        for index, queue in enumerate(queues):
            if received[index] is not None:
                continue
            try:
                received[index] = await loop.run_in_executor(
                    None, lambda queue=queue: queue.get(timeout=0.5))
            except Empty:
                continue
        if all(value is not None for value in received):
            return received
    raise TimeoutError(f"connection status was not forwarded: {received}")


async def _get_latched_until_reply(handler: AsyncApiMqttHandler, prefix: str, variable: str,
                                   deadline: float = 15.0):
    """Requests a latched var until its reply arrives and returns the reply.

    A request published before the bridge has subscribed its <var>/get topic is lost,
    so it is repeated until the reply topic answers.
    """
    reply_topic = f"{API_BASE}/e2m/{variable}/reply"
    reply_queue = await _subscribe_to_queue(handler, f"{prefix}{reply_topic}")
    request = json.dumps({"headers": {"replyTo": reply_topic}})

    loop = asyncio.get_event_loop()
    end = loop.time() + deadline
    while loop.time() < end:
        await handler.publish(f"{prefix}{API_BASE}/m2e/{variable}/get", request)
        try:
            return await loop.run_in_executor(None, lambda: reply_queue.get(timeout=0.5))
        except Empty:
            continue
    raise TimeoutError(f"no reply received for {variable}/get")


@pytest.mark.asyncio
@pytest.mark.everest_core_config("probe-ocpp-consumer.yaml")
async def test_connection_status_is_forwarded_with_legacy_is_connected(
    everest_core: EverestCore,
    async_api_mqtt_handler: AsyncApiMqttHandler,
    probe_module: ProbeModule,
):
    prefix = everest_core.mqtt_external_prefix
    status_queue = await _subscribe_to_queue(
        async_api_mqtt_handler, f"{prefix}{API_BASE}/e2m/connection_status")
    is_connected_queue = await _subscribe_to_queue(
        async_api_mqtt_handler, f"{prefix}{API_BASE}/e2m/is_connected")

    # the connection status is forwarded verbatim, is_connected repeats its connected flag
    status, is_connected = await _publish_status_until_received(
        probe_module, [status_queue, is_connected_queue], CONNECTED_STATUS)
    assert status == CONNECTED_STATUS
    assert is_connected is True

    # both variables are published on a disconnect as well, keeping the details of the
    # connection that was just lost
    disconnected_status = dict(CONNECTED_STATUS, connected=False)
    probe_module.publish_variable(
        "ProbeModuleOcpp", "connection_status", disconnected_status)
    # Startup retries can still be queued or in flight. Skip only the previously
    # validated connected payloads, so unexpected changed payloads still fail.
    assert await _get_from_queue(status_queue, ignore_values=(CONNECTED_STATUS,)) == disconnected_status
    assert await _get_from_queue(is_connected_queue, ignore_values=(True,)) is False


@pytest.mark.asyncio
@pytest.mark.everest_core_config("probe-ocpp-consumer.yaml")
async def test_latched_connection_status_and_is_connected_are_served(
    everest_core: EverestCore,
    async_api_mqtt_handler: AsyncApiMqttHandler,
    probe_module: ProbeModule,
):
    prefix = everest_core.mqtt_external_prefix
    status_queue = await _subscribe_to_queue(
        async_api_mqtt_handler, f"{prefix}{API_BASE}/e2m/connection_status")
    is_connected_queue = await _subscribe_to_queue(
        async_api_mqtt_handler, f"{prefix}{API_BASE}/e2m/is_connected")

    await _publish_status_until_received(
        probe_module, [status_queue, is_connected_queue], CONNECTED_STATUS)

    for variable, expected in (("connection_status", CONNECTED_STATUS),
                               ("is_connected", True)):
        reply_topic = f"{API_BASE}/e2m/{variable}/reply"
        reply_queue = await _subscribe_to_queue(
            async_api_mqtt_handler, f"{prefix}{reply_topic}")
        await async_api_mqtt_handler.publish(
            f"{prefix}{API_BASE}/m2e/{variable}/get",
            json.dumps({"headers": {"replyTo": reply_topic}}))
        assert await _get_from_queue(reply_queue) == expected


@pytest.mark.asyncio
@pytest.mark.everest_core_config("probe-ocpp-consumer.yaml")
async def test_latched_var_not_yet_published_is_served_as_null(
    everest_core: EverestCore,
    async_api_mqtt_handler: AsyncApiMqttHandler,
    probe_module: ProbeModule,
):
    prefix = everest_core.mqtt_external_prefix

    # the probe never publishes connection_status, so nothing is cached for either var
    for variable in ("connection_status", "is_connected"):
        assert await _get_latched_until_reply(async_api_mqtt_handler, prefix, variable) is None


VALIDATION_REQUEST = {
    "request_id": "4f1c2f0e-7b0a-4f5e-9d53-0a3c1c3b9a77",
    "ocpp_version": "v201",
    "id_token": {"value": "DEADBEEF", "type": "ISO14443"},
    "evse_id": 1,
    "remote_start_id": 42,
}


async def _publish_until_received(probe_module: ProbeModule, variable: str, value: dict, queue: Queue,
                                  deadline: float = 15.0):
    """Publishes the internal var until it arrives on the external topic and returns what arrived.

    The internal publication is a one-shot event, so it is repeated until the bridge has
    subscribed and forwarded it.
    """
    loop = asyncio.get_event_loop()
    end = loop.time() + deadline
    while loop.time() < end:
        probe_module.publish_variable("ProbeModuleOcpp", variable, value)
        try:
            return await loop.run_in_executor(None, lambda: queue.get(timeout=0.5))
        except Empty:
            continue
    raise TimeoutError(f"{variable} was not forwarded")


@pytest.mark.asyncio
@pytest.mark.everest_core_config("probe-ocpp-consumer.yaml")
async def test_remote_start_validation_request_is_forwarded(
    everest_core: EverestCore,
    async_api_mqtt_handler: AsyncApiMqttHandler,
    probe_module: ProbeModule,
):
    prefix = everest_core.mqtt_external_prefix
    requests = await _subscribe_to_queue(
        async_api_mqtt_handler, f"{prefix}{API_BASE}/e2m/remote_start_validation_request")

    assert await _publish_until_received(
        probe_module, "remote_start_validation_request", VALIDATION_REQUEST, requests) == VALIDATION_REQUEST


@pytest.mark.asyncio
@pytest.mark.everest_core_config("probe-ocpp-consumer.yaml")
@pytest.mark.parametrize("used", [True, False])
async def test_remote_start_verdict_is_passed_on_and_answered(
    everest_core: EverestCore,
    async_api_mqtt_handler: AsyncApiMqttHandler,
    probe_module: ProbeModule,
    used: bool,
):
    prefix = everest_core.mqtt_external_prefix
    probe_module.remote_start_verdict_used = used
    verdict = {
        "request_id": VALIDATION_REQUEST["request_id"],
        "status": "Rejected",
        "status_info": {"reason_code": "SiteBusy"},
    }
    reply_topic = f"{API_BASE}/e2m/remote_start_verdict/reply"
    replies = await _subscribe_to_queue(async_api_mqtt_handler, f"{prefix}{reply_topic}")
    request = json.dumps({"headers": {"replyTo": reply_topic}, "payload": verdict})

    # a verdict published before the bridge has subscribed is lost, so it is repeated
    loop = asyncio.get_event_loop()
    end = loop.time() + 15.0
    reply = None
    while reply is None and loop.time() < end:
        await async_api_mqtt_handler.publish(f"{prefix}{API_BASE}/m2e/remote_start_verdict", request)
        try:
            reply = await loop.run_in_executor(None, lambda: replies.get(timeout=0.5))
        except Empty:
            continue

    assert reply is used
    assert await _get_from_queue(probe_module.remote_start_verdicts) == verdict


@pytest.mark.asyncio
@pytest.mark.everest_core_config("probe-ocpp-consumer.yaml")
async def test_remote_start_result_is_forwarded(
    everest_core: EverestCore,
    async_api_mqtt_handler: AsyncApiMqttHandler,
    probe_module: ProbeModule,
):
    prefix = everest_core.mqtt_external_prefix
    results = await _subscribe_to_queue(async_api_mqtt_handler, f"{prefix}{API_BASE}/e2m/remote_start_result")
    result = {
        "request_id": VALIDATION_REQUEST["request_id"],
        "status": "Rejected",
        "status_info": {"reason_code": "ValidationTimeout"},
    }

    assert await _publish_until_received(probe_module, "remote_start_result", result, results) == result


@pytest.mark.asyncio
@pytest.mark.everest_core_config("probe-ocpp-consumer.yaml")
async def test_notify_info_is_forwarded(
    everest_core: EverestCore,
    async_api_mqtt_handler: AsyncApiMqttHandler,
    probe_module: ProbeModule,
):
    prefix = everest_core.mqtt_external_prefix
    payload = {
        "info": "Maintenance scheduled for 22:00",
        "evse_id": 1,
        "connector_id": 1,
        "tech_code": "INFO-1",
        "trigger": "Periodic",
        "variable": {"name": "Note", "instance": "front"},
        "actual_value": "False",
        "component_name": "SurgeProtectionDevice",
        "component_instance": "left",
    }

    # a request published before the bridge has subscribed is lost, so it is repeated
    loop = asyncio.get_event_loop()
    end = loop.time() + 15.0
    forwarded = None
    while forwarded is None and loop.time() < end:
        await async_api_mqtt_handler.publish(f"{prefix}{API_BASE}/m2e/notify_info", json.dumps(payload))
        try:
            forwarded = await loop.run_in_executor(
                None, lambda: probe_module.notify_info_requests.get(timeout=0.5))
        except Empty:
            continue

    assert forwarded == payload
