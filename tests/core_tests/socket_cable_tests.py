#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest

"""SIL tests for the cable in an AC socket outlet.

The YetiSimulator reports the plug presence through ac_pp_ampacity, the EvseManager turns its
edges into the session events CableInserted and CableRemoved, and Auth can count a cable
insertion as a plug in (selection_triggers).
"""

import asyncio
import threading
from copy import deepcopy
from typing import Dict, List, Optional

import pytest

from everest.testing.core_utils.common import Requirement
from everest.testing.core_utils.fixtures import *
from everest.testing.core_utils.controller.test_controller_interface import TestController
from everest.testing.core_utils.everest_core import EverestCore
from everest.testing.core_utils.probe_module import ProbeModule
from everest.testing.core_utils import EverestConfigAdjustmentStrategy

BOOT_TIMEOUT_S = 30
CABLE_EVENTS = ("CableInserted", "CableRemoved")


class SocketOutletAdjustmentStrategy(EverestConfigAdjustmentStrategy):
    """Turns the given YetiSimulators into socket outlets and optionally sets Auth config keys."""

    def __init__(self, simulators: List[str], auth_config: Dict = None):
        self.simulators = simulators
        self.auth_config = auth_config or {}

    def adjust_everest_configuration(self, everest_config: Dict):
        adjusted_config = deepcopy(everest_config)
        modules = adjusted_config["active_modules"]
        for simulator in self.simulators:
            modules[simulator].setdefault("config_module", {})["connector_type"] = "IEC62196Type2Socket"
        modules["auth"]["config_module"].update(self.auth_config)
        return adjusted_config


class EvseRecorder:
    """Records the session events of one EvseManager in the order they arrive, and its latest limits."""

    def __init__(self):
        self._lock = threading.Lock()
        self._events: List[dict] = []
        self._max_current: Optional[float] = None

    def on_session_event(self, event: dict):
        with self._lock:
            self._events.append(event)

    def on_limits(self, limits: dict):
        with self._lock:
            self._max_current = limits["max_current"]

    def names(self) -> List[str]:
        with self._lock:
            return [event["event"] for event in self._events]

    def cable_events(self) -> List[str]:
        return [name for name in self.names() if name in CABLE_EVENTS]

    def max_current(self) -> Optional[float]:
        with self._lock:
            return self._max_current

    def find(self, name: str) -> dict:
        with self._lock:
            return next(event for event in self._events if event["event"] == name)

    def index(self, name: str) -> int:
        return self.names().index(name)

    async def wait_until(self, condition, timeout: float = 10):
        """Waits until condition(recorder) holds."""
        loop = asyncio.get_running_loop()
        deadline = loop.time() + timeout
        while not condition(self):
            if loop.time() > deadline:
                raise TimeoutError(f"condition not reached: events {self.names()}, max_current {self.max_current()}")
            await asyncio.sleep(0.1)

    async def wait_for(self, name: str, timeout: float = 10):
        await self.wait_until(lambda recorder: name in recorder.names(), timeout)

    async def wait_for_cable_events(self, expected: List[str]):
        await self.wait_until(lambda recorder: recorder.cable_events() == expected)


async def start_probe(test_controller: TestController, everest_core: EverestCore, connection_ids: List[str]):
    """Starts EVerest with the probe and records each connection."""
    test_controller.start()
    probe_module = ProbeModule(everest_core.get_runtime_session())
    recorders = {connection_id: EvseRecorder() for connection_id in connection_ids}
    for connection_id, recorder in recorders.items():
        probe_module.subscribe_variable(connection_id, "session_event", recorder.on_session_event)
        probe_module.subscribe_variable(connection_id, "limits", recorder.on_limits)
    probe_module.start()
    await probe_module.wait_to_be_ready(timeout=BOOT_TIMEOUT_S)
    # Enabled is published once the EvseManager runs its state machine
    for recorder in recorders.values():
        await recorder.wait_for("Enabled", timeout=BOOT_TIMEOUT_S)
    return recorders


@pytest.mark.asyncio
@pytest.mark.probe_module(connections={"evse_manager": [Requirement("connector_1", "evse")]})
@pytest.mark.everest_core_config("config-sil.yaml")
@pytest.mark.everest_config_adaptions(SocketOutletAdjustmentStrategy(["connector_1_powerpath"]))
async def test_cable_events_follow_the_socket(test_controller: TestController, everest_core: EverestCore):
    """Each change between empty and occupied socket is one event; no EV is involved."""
    events = (await start_probe(test_controller, everest_core, ["evse_manager"]))["evse_manager"]

    test_controller.insert_cable("A_32")
    await events.wait_for_cable_events(["CableInserted"])

    # Repeating the value is no new insertion
    test_controller.insert_cable("A_32")
    await asyncio.sleep(1)
    assert events.cable_events() == ["CableInserted"]

    test_controller.remove_cable()
    await events.wait_for_cable_events(["CableInserted", "CableRemoved"])

    test_controller.insert_cable("A_13")
    await events.wait_for_cable_events(["CableInserted", "CableRemoved", "CableInserted"])

    assert "SessionStarted" not in events.names()


@pytest.mark.asyncio
@pytest.mark.probe_module(connections={"evse_manager": [Requirement("connector_1", "evse")]})
@pytest.mark.everest_core_config("config-sil.yaml")
@pytest.mark.everest_config_adaptions(SocketOutletAdjustmentStrategy(["connector_1_powerpath"]))
async def test_cable_events_around_a_charging_session(test_controller: TestController, everest_core: EverestCore):
    """The cable goes in before the EV is connected and comes out after the session."""
    events = (await start_probe(test_controller, everest_core, ["evse_manager"]))["evse_manager"]

    test_controller.insert_cable("A_32")
    await events.wait_for("CableInserted")

    test_controller.plug_in()
    await events.wait_for("ChargingStarted", timeout=30)
    test_controller.plug_out()
    await events.wait_for("SessionFinished", timeout=30)

    test_controller.remove_cable()
    await events.wait_for("CableRemoved")

    assert events.cable_events() == ["CableInserted", "CableRemoved"]
    assert events.index("CableInserted") < events.index("SessionStarted")
    assert events.index("SessionFinished") < events.index("CableRemoved")


@pytest.mark.asyncio
@pytest.mark.probe_module(connections={"evse_manager": [Requirement("connector_1", "evse")]})
@pytest.mark.everest_core_config("config-sil.yaml")
@pytest.mark.everest_config_adaptions(SocketOutletAdjustmentStrategy(["connector_1_powerpath"]))
async def test_cable_removal_during_a_session_is_reported(test_controller: TestController, everest_core: EverestCore):
    """A cable pulled from the socket while the EV stays connected is one CableRemoved; the session goes on."""
    events = (await start_probe(test_controller, everest_core, ["evse_manager"]))["evse_manager"]

    test_controller.insert_cable("A_32")
    await events.wait_for("CableInserted")
    test_controller.plug_in()
    await events.wait_for("ChargingStarted", timeout=30)

    test_controller.remove_cable()
    await events.wait_for("CableRemoved")
    assert "SessionFinished" not in events.names()

    test_controller.plug_out()
    await events.wait_for("SessionFinished", timeout=30)
    assert events.cable_events() == ["CableInserted", "CableRemoved"]


@pytest.mark.asyncio
@pytest.mark.probe_module(connections={"evse_manager": [Requirement("connector_1", "evse")]})
@pytest.mark.everest_core_config("config-sil.yaml")
@pytest.mark.everest_config_adaptions(SocketOutletAdjustmentStrategy(["connector_1_powerpath"]))
async def test_cable_ampacity_limits_the_session(test_controller: TestController, everest_core: EverestCore):
    """The ampacity of the cable in the socket caps the current offered to the EV."""
    events = (await start_probe(test_controller, everest_core, ["evse_manager"]))["evse_manager"]

    test_controller.insert_cable("A_13")
    await events.wait_for("CableInserted")
    test_controller.plug_in()
    await events.wait_for("ChargingStarted", timeout=30)

    await events.wait_until(lambda recorder: recorder.max_current() == 13)


@pytest.mark.asyncio
@pytest.mark.probe_module(
    connections={
        "evse_manager_1": [Requirement("evse_manager_1", "evse")],
        "evse_manager_2": [Requirement("evse_manager_2", "evse")],
    }
)
@pytest.mark.everest_core_config("config-sil-two-evse.yaml")
@pytest.mark.everest_config_adaptions(
    SocketOutletAdjustmentStrategy(
        ["yeti_driver_1", "yeti_driver_2"],
        auth_config={"selection_algorithm": "PlugEvents", "selection_triggers": "EVConnected,CableInserted"},
    )
)
async def test_cable_insertion_selects_the_evse(test_controller: TestController, everest_core: EverestCore):
    """With CableInserted as selection trigger, the token goes to the EVSE whose socket holds a cable."""
    events = await start_probe(test_controller, everest_core, ["evse_manager_1", "evse_manager_2"])

    test_controller.insert_cable("A_32", connector_id=2)
    await events["evse_manager_2"].wait_for("CableInserted")

    test_controller.swipe("DEADBEEF", connectors=[1, 2])
    await events["evse_manager_2"].wait_for("Authorized")

    assert events["evse_manager_2"].find("SessionStarted")["session_started"]["reason"] == "Authorized"
    assert "Authorized" not in events["evse_manager_1"].names()
    assert events["evse_manager_1"].cable_events() == []


@pytest.mark.asyncio
@pytest.mark.probe_module(
    connections={
        "evse_manager_1": [Requirement("evse_manager_1", "evse")],
        "evse_manager_2": [Requirement("evse_manager_2", "evse")],
    }
)
@pytest.mark.everest_core_config("config-sil-two-evse.yaml")
@pytest.mark.everest_config_adaptions(
    SocketOutletAdjustmentStrategy(
        ["yeti_driver_1", "yeti_driver_2"], auth_config={"selection_algorithm": "PlugEvents"}
    )
)
async def test_cable_insertion_selects_no_evse_by_default(test_controller: TestController, everest_core: EverestCore):
    """By default only a connected EV is a plug in: the token keeps waiting although a cable is in the socket."""
    events = await start_probe(test_controller, everest_core, ["evse_manager_1", "evse_manager_2"])

    test_controller.insert_cable("A_32", connector_id=2)
    await events["evse_manager_2"].wait_for("CableInserted")

    test_controller.swipe("DEADBEEF", connectors=[1, 2])
    # The validator answers after 0.25 s; an authorization would follow at once
    await asyncio.sleep(3)

    assert "Authorized" not in events["evse_manager_1"].names()
    assert "Authorized" not in events["evse_manager_2"].names()


@pytest.mark.asyncio
@pytest.mark.probe_module(
    connections={
        "evse_manager_1": [Requirement("evse_manager_1", "evse")],
        "evse_manager_2": [Requirement("evse_manager_2", "evse")],
    }
)
@pytest.mark.everest_core_config("config-sil-two-evse.yaml")
@pytest.mark.everest_config_adaptions(
    # EVSE 1 keeps its fixed cable, which never reports a cable insertion
    SocketOutletAdjustmentStrategy(
        ["yeti_driver_2"], auth_config={"selection_algorithm": "PlugEvents", "selection_triggers": "CableInserted"}
    )
)
async def test_ev_connection_selects_no_evse_with_cable_inserted_only(
    test_controller: TestController, everest_core: EverestCore
):
    """With CableInserted as the only selection trigger, a connected EV is no plug in: the token passes over the
    EVSE with the earlier EV connection and goes to the one whose socket holds a cable."""
    events = await start_probe(test_controller, everest_core, ["evse_manager_1", "evse_manager_2"])

    test_controller.plug_in(connector_id=1)
    await events["evse_manager_1"].wait_for("SessionStarted", timeout=30)
    assert events["evse_manager_1"].find("SessionStarted")["session_started"]["reason"] == "EVConnected"

    # Ignored by the simulator of a fixed cable
    test_controller.insert_cable("A_32", connector_id=1)
    test_controller.insert_cable("A_32", connector_id=2)
    await events["evse_manager_2"].wait_for("CableInserted")

    test_controller.swipe("DEADBEEF", connectors=[1, 2])
    await events["evse_manager_2"].wait_for("Authorized")

    assert events["evse_manager_1"].cable_events() == []
    assert "Authorized" not in events["evse_manager_1"].names()
    assert "TransactionStarted" not in events["evse_manager_1"].names()
