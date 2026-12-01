#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest

"""Helpers shared by the ISO 15118 EV SIL tests.

The Ev15118 module tests drive EvManager through auto_exec (``_ev_config_adaptions``); the
EvController tests run the session in-process (``start_iso_session``, ``stop_iso_session``).

Not a conftest.py: none of these are pytest fixtures. ``_ev_config_adaptions`` and
the strategies are evaluated inside the
``@pytest.mark.everest_config_adaptions`` decorator, i.e. at module import time,
and the ``wait_for_*`` helpers are plain coroutines.
"""

import asyncio
import json
import os
from copy import deepcopy
from typing import Any, Callable, Dict, List
from unittest.mock import Mock

from everest.testing.core_utils import EverestConfigAdjustmentStrategy

from evctl_config_adjustment import installation_car
from smoke_tests import NetworkInterfaceConfigAdjustmentStrategy

try:
    from asyncio import to_thread
except ImportError:
    from contextvars import copy_context
    from functools import partial

    async def to_thread(func, *args, **kwargs):
        call = partial(copy_context().run, func, *args, **kwargs)
        return await asyncio.get_running_loop().run_in_executor(None, call)


# The one grid_support directive the probe pushes into the SECC. Evse15118D20 relays WattPF onto the
# IEC WattCosPhiMode control function, so WattCosPhiMode is the only bit the SECC's AC_DER_IEC
# DERControlFunctions offer carries. The AC DER configs declare WattCosPhiMode on the EV, so the
# offer is within what the EV supports and the strict der_stop_on_unsupported_functions path
# accepts it instead of stopping the session.
#
# x is a percentage of the EVSE maximum charge power, y a cos phi (its sign selects the excitation),
# so this curve needs no EVSE reactive-power base to de-normalize.
WATT_PF_DIRECTIVES = {
    "evse_id": 1,
    "directives": [
        {
            "id": "sil-der-watt-pf",
            "directive_type": "WattPF",
            "priority": 0,
            "is_default": False,
            "source": "SIL probe",
            "received_at": "2026-01-01T00:00:00Z",
            "curve": {
                "y_unit": "Not_Applicable",
                "curve_data": [
                    {"x": 0.0, "y": 1.0},
                    {"x": 50.0, "y": 0.97},
                    {"x": 100.0, "y": 0.9},
                ],
            },
        }
    ],
}

# Evse15118D20 relays EnterService onto the SAE grid code's PermitService, which its default grid code
# withholds.
ENTER_SERVICE_DIRECTIVES = {
    "evse_id": 1,
    "directives": [
        {
            "id": "sil-der-enter-service",
            "directive_type": "EnterService",
            "priority": 0,
            "is_default": False,
            "source": "SIL probe",
            "received_at": "2026-01-01T00:00:00Z",
            "enter_service": {"high_voltage": 253.0, "low_voltage": 207.0, "high_freq": 50.2, "low_freq": 49.8},
        }
    ],
}


class EvManagerAdjustmentStrategy(EverestConfigAdjustmentStrategy):
    """Run the car as EvManager on Ev15118, the module pair these tests drive.

    The SIL configs load EvController behind an EvDriverSim and run ISO 15118
    in-process. EvManager takes the driver's place on the board support, and an
    Ev15118 built from EvController's keys takes the session. ``ev15118_keys`` set
    the Ev15118 keys that EvController has no counterpart for.
    """

    _EV_MANAGER_KEYS = ("dc_target_current", "dc_target_voltage")

    def __init__(self, **ev15118_keys):
        self.ev15118_keys = ev15118_keys

    def adjust_everest_configuration(self, everest_config: Dict) -> Dict:
        adjusted_config = deepcopy(everest_config)
        modules = adjusted_config["active_modules"]
        driver = modules.pop("ev_manager_driver")
        ev_manager = modules["ev_manager"]
        ev_manager["connections"].pop("inlet_lock", None)
        car_keys = ev_manager["config_module"]
        profile = installation_car(car_keys)
        car_keys["supported_protocols"] = ",".join(p for p in profile["protocols"] if p != "IEC61851")
        if "min_current_a" in profile["ac"]:
            car_keys["iso2_ac_ev_min_current_a"] = profile["ac"]["min_current_a"]
        for field, key in (("target_current_a", "dc_target_current"), ("target_voltage_v", "dc_target_voltage")):
            if field in profile.get("dc", {}):
                car_keys[key] = profile["dc"][field]
        for key in ("control_mode", "pnc_force_cert_install"):
            if key in profile.get("session", {}):
                car_keys[key] = profile["session"][key]
        for section in ("ac", "dc"):
            for name, value in profile.get(section, {}).items():
                if name in ("max_charge_power_w", "min_charge_power_w", "max_discharge_power_w",
                            "min_discharge_power_w", "max_discharge_current_a"):
                    car_keys[f"{section}_{name}"] = value
        der = profile.get("ac", {}).get("der", {})
        for key in ("stop_on_unsupported_functions", "stop_on_invalid_control"):
            if key in der:
                car_keys[f"der_{key}"] = der[key]
        if "cpd_rounds" in der:
            car_keys["cpd_rounds"] = der["cpd_rounds"]
        ev15118_keys = {
            key: value
            for key, value in car_keys.items()
            if key != "car" and key not in self._EV_MANAGER_KEYS
        }
        ev15118_keys["device"] = ev15118_keys.pop("hlc_device")
        ev15118_keys.update(self.ev15118_keys)
        modules["iso15118_car"] = {"module": "Ev15118", "config_module": ev15118_keys}
        ev_manager["module"] = "EvManager"
        ev_manager["config_module"] = {key: value for key, value in car_keys.items() if key in self._EV_MANAGER_KEYS}
        ev_manager["config_module"]["auto_enable"] = True
        board = driver["connections"]["ev_board_support"]
        evse = next(m for m in modules.values() if m.get("module") == "EvseManager"
                    and m["connections"]["bsp"][0]["module_id"] == board[0]["module_id"])
        ev_manager["config_module"]["connector_id"] = evse["config_module"]["connector_id"]
        ev_manager["connections"]["ev_board_support"] = board
        ev_manager["connections"]["ev"] = [{"module_id": "iso15118_car", "implementation_id": "ev"}]
        return adjusted_config


class EvAutoExecAdjustmentStrategy(EverestConfigAdjustmentStrategy):
    """Drive the EvManager through a complete ISO 15118-20 session via auto_exec."""

    def __init__(self, auto_exec_commands: str):
        self.auto_exec_commands = auto_exec_commands

    def adjust_everest_configuration(self, everest_config: Dict) -> Dict:
        adjusted_config = deepcopy(everest_config)
        ev_manager = adjusted_config["active_modules"]["ev_manager"]["config_module"]
        ev_manager["auto_exec"] = True
        ev_manager["auto_exec_commands"] = self.auto_exec_commands
        return adjusted_config


def _ev_device_adaptions() -> List[EverestConfigAdjustmentStrategy]:
    """A device override when EVEREST_V2G_DEVICE is set, nothing otherwise.

    CI leaves EVEREST_V2G_DEVICE unset (device stays ``auto``, the network-isolation
    plugin picks the per-worker veth); a developer host sets it to e.g. ``v2g0``.
    """
    local_device = os.environ.get("EVEREST_V2G_DEVICE")
    if local_device:
        return [NetworkInterfaceConfigAdjustmentStrategy(local_device)]
    return []


def _ev_config_adaptions(auto_exec_commands: str, **ev15118_keys) -> List[EverestConfigAdjustmentStrategy]:
    """EvManager, its auto_exec and, when EVEREST_V2G_DEVICE is set, a device override."""
    return [
        EvManagerAdjustmentStrategy(**ev15118_keys),
        EvAutoExecAdjustmentStrategy(auto_exec_commands),
        *_ev_device_adaptions(),
    ]


async def wait_for_call(mock: Mock, timeout: float = 30.0):
    """Wait until mock has been called at least once. Raises TimeoutError otherwise."""
    start_time = asyncio.get_event_loop().time()
    while asyncio.get_event_loop().time() - start_time < timeout:
        if mock.call_count > 0:
            return
        await asyncio.sleep(0.1)
    raise TimeoutError("Timeout waiting for variable publication.")


async def wait_for_match(mock: Mock, predicate: Callable[[Any], bool], timeout: float = 30.0) -> Any:
    """Wait until mock was called with a value the predicate accepts, and return that value.

    Unlike wait_for_call this scans every value seen so far, so a variable that is
    republished with a changing value (for example a list that grows as the EVSE learns
    its capabilities) can be awaited for the value under test rather than the first one.
    """
    start_time = asyncio.get_event_loop().time()
    while asyncio.get_event_loop().time() - start_time < timeout:
        for call in list(mock.call_args_list):
            value = call[0][0]
            if predicate(value):
                return value
        await asyncio.sleep(0.1)
    raise TimeoutError("Timeout waiting for a matching variable publication.")


async def wait_for_v2g_message(mock: Mock, message_id: str, timeout: float = 30.0, min_count: int = 1):
    """Wait until the EV reported min_count received V2G messages with this id, from its v2g_messages variable.

    The EV publishes the id of every response it receives, so min_count charge-loop response ids
    are evidence that min_count charge-loop requests were answered. Raises TimeoutError otherwise.
    """
    start_time = asyncio.get_event_loop().time()
    while asyncio.get_event_loop().time() - start_time < timeout:
        if sum(1 for call in list(mock.call_args_list) if call[0][0]["id"] == message_id) >= min_count:
            return
        await asyncio.sleep(0.1)
    raise TimeoutError(f"Timeout waiting for {min_count} {message_id} in v2g_messages.")


def observe_controller_variable(controller, name):
    """Capture a typed e2m variable before the session starts."""
    observed = Mock()
    controller.add_message_observer(
        name, lambda _client, _userdata, message: observed(json.loads(message.payload))
    )
    return observed


async def start_iso_session(controller, protocols, service, payment="EIM", **fields):
    """Latch the session before passing the pilot, then await the charge loop."""
    events = observe_controller_variable(controller, "iso_session_event")
    profile = {"protocols": protocols, "services": [service], "payment": [payment], **fields}
    await to_thread(controller.patch_car, profile)
    await to_thread(controller.ev_driver.plug().wait)
    assert await to_thread(controller.state_collector.wait_for_state, "Charging", 30), (
        f"EV did not reach Charging: {controller.state_collector.states}"
    )
    if service in ("DC", "DC_BPT"):
        await wait_for_match(events, lambda event: event["kind"] == "PowerReady")
    return events


async def stop_iso_session(controller, events):
    """Wait for the ISO session to finish before removing the cable."""
    controller.stop_session()
    await wait_for_match(events, lambda event: event["kind"] == "V2GFinished", timeout=40)
    assert await to_thread(controller.state_collector.wait_for_state, "Done", 15)
    await to_thread(controller.plug_out)
    assert await to_thread(controller.state_collector.wait_for_state, "Unplugged", 10), (
        f"EV did not return to Unplugged: {controller.state_collector.states}"
    )
