#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest

"""SIL gates for every ISO 15118 mode EvController runs in-process.

They cover what the Ev15118 module tests (ev_iso15118d20_*_module_test.py and
ev_iso15118_d2_din_module_test.py) cover for EvManager. The configurations have no Ev15118 module, so
the EV side is observed through EvController's own e2m variables, and the charge loop through the SECC: with
EvseManager's session_logging on, Evse15118D20 publishes the id of every V2G message it exchanges
on v2g_messages, so two charge-loop requests are evidence that the EV ran the loop, and a
SessionStopReq that it ended the session cleanly.
"""

import logging
import re
from time import monotonic_ns
from unittest.mock import Mock

import pytest

from everest.testing.core_utils.common import Requirement
from everest.testing.core_utils.fixtures import *
from everest.testing.core_utils.everest_core import EverestCore
from everest.testing.core_utils.probe_module import ProbeModule

from ev_iso15118d20_common import (
    ENTER_SERVICE_DIRECTIVES,
    WATT_PF_DIRECTIVES,
    observe_controller_variable,
    start_iso_session,
    stop_iso_session,
    wait_for_call,
    wait_for_match,
    wait_for_v2g_message,
)


# selected_protocol literals published by Evse15118D20 (sap_engine.cpp).
D20_AC_PROTOCOL = "ISO15118-20:AC and similar"
D20_DC_PROTOCOL = "ISO15118-20:DC"
ISO2_PROTOCOL = "ISO15118-2-2013"
DIN_PROTOCOL = "DIN70121"

BPT_CHANNELS = ("Unified", "Separated")

PROBE_CONNECTIONS = {"charger": [Requirement("iso15118_charger", "charger")]}
DER_PROBE_CONNECTIONS = {
    **PROBE_CONNECTIONS,
    "extensions": [Requirement("iso15118_charger", "extensions")],
    "grid_support": [Requirement("iso15118_charger", "grid_support")],
    "evse_manager": [Requirement("evse_manager", "evse")],
}

# The car's AC block from the retired EvManager DER config: it declares more IEC control functions than
# the SECC offers, so the negotiated set is an intersection rather than a copy.
IEC_DER_CAR_AC = {
    "max_charge_power_w": 11040,
    "min_charge_power_w": 4140,
    "max_discharge_power_w": 11040,
    "min_discharge_power_w": 4140,
    "der": {
        "stop_on_unsupported_functions": True,
        "iec_functions": ["VoltVarMode", "WattCosPhiMode", "DSOQSetpointProvision"],
    },
}


class Session:
    """The SECC publications and EvController events of one in-process session."""

    def __init__(self, everest_core: EverestCore, controller):
        controller.start()
        self.controller = controller
        self.probe = ProbeModule(everest_core.get_runtime_session())
        self.protocol = Mock()
        self.service = Mock()
        self.messages = Mock()
        self.probe.subscribe_variable("charger", "selected_protocol", self.protocol)
        self.probe.subscribe_variable("charger", "selected_service_parameters", self.service)
        self.probe.subscribe_variable("charger", "v2g_messages", self.messages)
        self.events = None
        self.is_ready = False

    async def ready(self):
        if not self.is_ready:
            self.probe.start()
            await self.probe.wait_to_be_ready()
            self.is_ready = True

    async def start(self, protocols, service, payment="EIM", **fields):
        await self.ready()
        self.events = await start_iso_session(self.controller, protocols, service, payment, **fields)

    async def expect_protocol(self, expected):
        await wait_for_call(self.protocol, timeout=30)
        selected = self.protocol.call_args[0][0]
        assert selected == expected, f"selected_protocol '{selected}' != expected '{expected}'"

    async def expect_service(self, energy_transfer, bpt=False):
        await wait_for_call(self.service, timeout=30)
        selected = self.service.call_args[0][0]
        assert selected["energy_transfer"] == energy_transfer, f"selected service {selected}"
        if bpt:
            assert selected.get("bpt_channel") in BPT_CHANNELS, f"no BPT channel in {selected}"

    async def expect_event(self, kind):
        await wait_for_match(self.events, lambda event: event["kind"] == kind)

    async def expect_loop(self, request_id):
        await wait_for_v2g_message(self.messages, request_id, timeout=30, min_count=2)

    async def stop(self):
        await stop_iso_session(self.controller, self.events)
        await wait_for_v2g_message(self.messages, "SessionStopReq", timeout=10)


def inproc(config, *adaptions, probe=PROBE_CONNECTIONS):
    """The marks every test here shares."""

    def mark(test):
        for decorator in (
            pytest.mark.everest_config_adaptions(*adaptions),
            pytest.mark.everest_core_config(config),
            pytest.mark.probe_module(connections=probe),
            pytest.mark.xdist_group(name="ISO15118"),
            pytest.mark.asyncio,
        ):
            test = decorator(test)
        return test

    return mark


@inproc("config-sil-ac-d20-plaintext.yaml")
async def test_evctl_inproc_d20_ac_charge_loop(evctl_test_controller, everest_core: EverestCore):
    """AcIsoD20: the -20 AC service, PowerReady, two AC_ChargeLoopReq and the session's end."""
    session = Session(everest_core, evctl_test_controller)
    await session.start(["ISO15118_20"], "AC")
    await session.expect_protocol(D20_AC_PROTOCOL)
    await session.expect_service("AC")
    await session.expect_event("PowerReady")
    await session.expect_loop("AcChargeLoopReq")
    await session.stop()


@inproc("config-sil-ac-bpt-d20.yaml")
async def test_evctl_inproc_d20_ac_bpt_charge_loop(evctl_test_controller, everest_core: EverestCore):
    """AcIsoD20 with bpt: the SECC selects AC_BPT with a BPT channel and the AC loop runs."""
    session = Session(everest_core, evctl_test_controller)
    await session.start(
        ["ISO15118_20"], "AC_BPT", ac={"max_discharge_power_w": 11000}, battery={"discharge_min_soc_pct": 20},
    )
    await session.expect_protocol(D20_AC_PROTOCOL)
    await session.expect_service("AC_BPT", bpt=True)
    await session.expect_event("PowerReady")
    await session.expect_loop("AcChargeLoopReq")
    await session.stop()


@inproc("config-sil-dc-bpt-d20.yaml")
async def test_evctl_inproc_d20_dc_bpt_charge_loop(evctl_test_controller, everest_core: EverestCore):
    """DcIsoD20 with bpt: the SECC selects DC_BPT with a BPT channel and the DC loop runs."""
    session = Session(everest_core, evctl_test_controller)
    await session.start(
        ["ISO15118_20"], "DC_BPT",
        dc={"max_discharge_current_a": 50, "max_discharge_power_w": 11000, "discharge_target_current_a": 30},
        battery={"discharge_min_soc_pct": 20},
    )
    await session.expect_protocol(D20_DC_PROTOCOL)
    await session.expect_service("DC_BPT", bpt=True)
    await session.expect_event("DcPowerOn")
    await session.expect_loop("DcChargeLoopReq")
    await session.stop()


@inproc("config-sil-dc-d20-tls.yaml")
async def test_evctl_inproc_d20_dc_tls_charge_loop(evctl_test_controller, everest_core: EverestCore):
    """DcIsoD20 over TLS 1.3 with mutual authentication: the DC loop runs over the TLS channel."""
    session = Session(everest_core, evctl_test_controller)
    await session.start(["ISO15118_20"], "DC")
    await session.expect_protocol(D20_DC_PROTOCOL)
    await session.expect_event("DcPowerOn")
    await session.expect_loop("DcChargeLoopReq")
    await session.stop()


@inproc("config-sil-ac-d20-der-iec.yaml", probe=DER_PROBE_CONNECTIONS)
async def test_evctl_inproc_d20_ac_der_iec_session(evctl_test_controller, everest_core: EverestCore):
    """AcIsoD20DerIec: AC_DER_IEC with the offered WattCosPhiMode negotiated, a DER control and the AC loop."""
    session = Session(everest_core, evctl_test_controller)
    negotiated = observe_controller_variable(evctl_test_controller, "der_negotiated_functions")
    control = observe_controller_variable(evctl_test_controller, "der_control")
    needs = Mock()
    session.probe.subscribe_variable("extensions", "charging_needs", needs)
    assert await session.probe.call_command("evse_manager", "set_der_available", {"available": True}) == "Accepted"
    assert await session.probe.call_command(
        "grid_support", "set_active_directives", {"directives": WATT_PF_DIRECTIVES}
    ) == {"accepted": True}
    await session.start(["ISO15118_20"], "AC_DER_IEC", ac=IEC_DER_CAR_AC)
    await session.expect_protocol(D20_AC_PROTOCOL)
    await session.expect_service("AC_DER_IEC")
    charging_needs = await wait_for_match(needs, lambda value: "der_charging_parameters" in value)
    assert charging_needs["requested_energy_transfer"] == "AC_DER_IEC"
    await session.expect_event("PowerReady")
    await session.expect_loop("AcDerChargeLoopReq")
    await wait_for_call(control)
    assert control.call_args_list[0][0][0] == {"flavor": "IEC", "source": "ChargeParameterDiscovery"}
    functions = await wait_for_match(negotiated, lambda value: value["flavor"] == "IEC")
    assert functions["functions"] == ["WattCosPhiMode"]
    await session.stop()


@inproc("config-sil-ac-d20-der-sae.yaml", probe=DER_PROBE_CONNECTIONS)
async def test_evctl_inproc_d20_ac_der_sae_session(evctl_test_controller, everest_core: EverestCore):
    """AcIsoD20DerSae: AC_DER_SAE with an EnterService pushed before the mode is advertised.

    The directive must still reach the SECC's SAE grid code as PermitService, and the dynamic loop
    must have a target power from its first request.
    """
    session = Session(everest_core, evctl_test_controller)
    negotiated = observe_controller_variable(evctl_test_controller, "der_negotiated_functions")
    control = observe_controller_variable(evctl_test_controller, "der_control")
    evse_ready = Mock()
    session.probe.subscribe_variable("evse_manager", "ready", evse_ready)
    await session.ready()
    await wait_for_match(evse_ready, lambda value: value)
    assert await session.probe.call_command(
        "grid_support", "set_active_directives", {"directives": ENTER_SERVICE_DIRECTIVES}
    ) == {"accepted": True}
    assert await session.probe.call_command("evse_manager", "set_der_available", {"available": True}) == "Accepted"
    await session.start(["ISO15118_20"], "AC_DER_SAE")
    await session.expect_protocol(D20_AC_PROTOCOL)
    await session.expect_service("AC_DER_SAE")
    await wait_for_match(negotiated, lambda value: value["flavor"] == "SAE")
    await wait_for_call(control)
    assert control.call_args_list[0][0][0] == {
        "flavor": "SAE", "source": "ChargeParameterDiscovery", "permit_service": True, "enabled_functions": [],
    }
    await session.expect_event("PowerReady")
    await session.expect_loop("AcDerSaeChargeLoopReq")
    await session.stop()


@inproc("config-sil-dc-d20-iso2-din.yaml")
async def test_evctl_inproc_din70121_dc_charge_loop(evctl_test_controller, everest_core: EverestCore):
    """A DIN-only car selects DC and enters the current demand loop."""
    session = Session(everest_core, evctl_test_controller)
    await session.start(["DIN70121"], "DC")
    await session.expect_protocol(DIN_PROTOCOL)
    await session.expect_event("DcPowerOn")
    await session.expect_loop("CurrentDemandReq")
    await session.stop()


@inproc("config-sil-dc-d20-iso2-din.yaml")
async def test_evctl_inproc_iso15118_2_dc_charge_loop(evctl_test_controller, everest_core: EverestCore):
    """DcIso2 over plain TCP with EIM: the EV and the SECC both rank -2 ahead of DIN."""
    session = Session(everest_core, evctl_test_controller)
    await session.start(["ISO15118_2", "DIN70121"], "DC")
    await session.expect_protocol(ISO2_PROTOCOL)
    await session.expect_event("DcPowerOn")
    await session.expect_loop("CurrentDemandReq")
    await session.stop()


@inproc("config-sil-dc-d20-iso2-tls.yaml")
async def test_evctl_inproc_iso15118_2_dc_tls_charge_loop(evctl_test_controller, everest_core: EverestCore):
    """DcIso2 over TLS 1.2 (no client certificate) with EIM."""
    session = Session(everest_core, evctl_test_controller)
    await session.start(["ISO15118_2"], "DC")
    await session.expect_protocol(ISO2_PROTOCOL)
    await session.expect_event("DcPowerOn")
    await session.expect_loop("CurrentDemandReq")
    await session.stop()


@inproc("config-sil-dc-d20-iso2-tls-pnc.yaml")
async def test_evctl_inproc_iso15118_2_dc_tls_pnc_charge_loop(evctl_test_controller, everest_core: EverestCore):
    """DcIso2 over TLS 1.2 with Plug & Charge.

    The start selects Contract; the EV presents the installed MO contract certificate and signs
    the AuthorizationReq. Evse15118D20 publishes require_auth_pnc only after it verified that
    signature, so an EIM fallback fails the test.
    """
    session = Session(everest_core, evctl_test_controller)
    require_auth_pnc = Mock()
    session.probe.subscribe_variable("charger", "require_auth_pnc", require_auth_pnc)
    await session.start(["ISO15118_2"], "DC", payment="Contract")
    await session.expect_protocol(ISO2_PROTOCOL)
    await wait_for_call(require_auth_pnc, timeout=30)
    token = require_auth_pnc.call_args[0][0]
    assert token["id_token"]["value"], f"require_auth_pnc carries no eMAID: {token}"
    await session.expect_event("DcPowerOn")
    await session.expect_loop("CurrentDemandReq")
    await session.stop()


@inproc("config-sil-ac-d20-iso2.yaml")
async def test_evctl_inproc_iso15118_2_ac_session(evctl_test_controller, everest_core: EverestCore):
    """AcIso2 over plain TCP with EIM: the SECC closes the contactor and two ChargingStatusReq run."""
    session = Session(everest_core, evctl_test_controller)
    close_contactor = Mock()
    session.probe.subscribe_variable("charger", "ac_close_contactor", close_contactor)
    await session.start(["ISO15118_2"], "AC")
    await session.expect_protocol(ISO2_PROTOCOL)
    await wait_for_call(close_contactor, timeout=30)
    await session.expect_loop("ChargingStatusReq")
    world = evctl_test_controller.ev_driver
    after = world.payload_count("world_state")
    await session.stop()
    world.wait_for(
        "world_state",
        lambda state: state["pilot"] == "Passed" and not state["inlet_locked"]
        and state.get("inlet_lock_state") == "Unlocked",
        after=after,
    )


AC_TIMING_PROBE = {**PROBE_CONNECTIONS, "board": [Requirement("connector_1_powerpath", "ev_board_support")]}


def written_ns(caplog, progress):
    written = re.search(rf"AC PowerDelivery {progress} written at (\d+) ns", caplog.text)
    assert written, f"missing {progress} transport write timestamp"
    return int(written.group(1))


async def start_ac_timing(controller, everest_core, caplog, protocol):
    caplog.set_level(logging.DEBUG)
    session = Session(everest_core, controller)
    pilot = []
    session.probe.subscribe_variable("board", "bsp_event", lambda value: pilot.append((value["event"], monotonic_ns())))
    await session.start([protocol], "AC")
    await session.expect_loop("AcChargeLoopReq" if protocol == "ISO15118_20" else "ChargingStatusReq")
    return session, pilot


async def measure_ac_start(controller, everest_core, caplog, protocol):
    session, pilot = await start_ac_timing(controller, everest_core, caplog, protocol)
    states = [state for state, _ in pilot]
    first_c = states.index("C")
    written = written_ns(caplog, "Start")
    assert any(state == "B" and stamp < written for state, stamp in pilot[:first_c])
    elapsed_ms = (pilot[first_c][1] - written) / 1_000_000
    logging.info("%s AC Start write to board CP C observation: %.3f ms", protocol, elapsed_ms)
    assert 0 <= elapsed_ms <= 250
    await session.stop()


# [V2G2-848] [V2G20-848]: CP B no later than 250 ms after sending PowerDeliveryReq(Stop).
async def measure_ac_stop(controller, everest_core, caplog, protocol):
    session, pilot = await start_ac_timing(controller, everest_core, caplog, protocol)
    await session.stop()
    written = written_ns(caplog, "Stop")
    cp = [(state, stamp) for state, stamp in pilot if state in ("A", "B", "C", "D", "E", "F")]
    assert [state for state, stamp in cp if stamp < written][-1] == "C"
    first_b = next(stamp for state, stamp in cp if state == "B" and stamp >= written)
    elapsed_ms = (first_b - written) / 1_000_000
    logging.info("%s AC Stop write to board CP B observation: %.3f ms", protocol, elapsed_ms)
    assert elapsed_ms <= 250


@inproc("config-sil-ac-d20-iso2.yaml", probe=AC_TIMING_PROBE)
async def test_iso2_ac_start_to_board_cp_c(evctl_test_controller, everest_core, caplog):
    await measure_ac_start(evctl_test_controller, everest_core, caplog, "ISO15118_2")


@inproc("config-sil-ac-d20-plaintext.yaml", probe=AC_TIMING_PROBE)
async def test_iso20_ac_start_to_board_cp_c(evctl_test_controller, everest_core, caplog):
    await measure_ac_start(evctl_test_controller, everest_core, caplog, "ISO15118_20")


@inproc("config-sil-ac-d20-iso2.yaml", probe=AC_TIMING_PROBE)
async def test_iso2_ac_stop_to_board_cp_b(evctl_test_controller, everest_core, caplog):
    await measure_ac_stop(evctl_test_controller, everest_core, caplog, "ISO15118_2")


@inproc("config-sil-ac-d20-plaintext.yaml", probe=AC_TIMING_PROBE)
async def test_iso20_ac_stop_to_board_cp_b(evctl_test_controller, everest_core, caplog):
    await measure_ac_stop(evctl_test_controller, everest_core, caplog, "ISO15118_20")
