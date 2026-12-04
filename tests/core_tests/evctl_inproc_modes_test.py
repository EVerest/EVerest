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

import asyncio
import ctypes
import json
import logging
import re
from datetime import datetime, timedelta, timezone
from pathlib import Path
from time import monotonic_ns
from unittest.mock import Mock

import pytest

from everest.testing.core_utils.common import Requirement
from everest.testing.core_utils.fixtures import *
from everest.testing.core_utils.everest_core import EverestCore
from everest.testing.core_utils.probe_module import ProbeModule

from ev_iso15118d20_common import (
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
AC_TIMING_PROBE = {**PROBE_CONNECTIONS, "board": [Requirement("connector_1_powerpath", "ev_board_support")]}
CP_STATES = ("A", "B", "C", "D", "E", "F")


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

    async def start(self, protocols, service, payment="EIM", **fields):
        self.probe.start()
        await self.probe.wait_to_be_ready()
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


def observe_pilot(session, caplog):
    """The board's bsp events with the time the test received each; caplog keeps the PowerDelivery write times."""
    caplog.set_level(logging.DEBUG)
    pilot = []
    session.probe.subscribe_variable("board", "bsp_event", lambda value: pilot.append((value["event"], monotonic_ns())))
    return pilot


def written_ns(caplog, progress):
    written = re.search(rf"AC PowerDelivery {progress} written at (\d+) ns", caplog.text)
    assert written, f"missing {progress} transport write timestamp"
    return int(written.group(1))


async def cp_change(caplog, pilot, progress, before, after):
    """Checks that the board reported CP `before` last ahead of the AC PowerDelivery `progress` write and `after`
    past it, and returns the ms from the write to the test receiving `after`."""
    written = written_ns(caplog, progress)
    for _ in range(100):
        cp = [(state, stamp) for state, stamp in pilot if state in CP_STATES]
        seen = [stamp for state, stamp in cp if state == after and stamp >= written]
        if seen:
            break
        await asyncio.sleep(0.1)
    assert [state for state, stamp in cp if stamp < written][-1] == before
    assert seen, f"no CP {after} after the {progress} write"
    return (seen[0] - written) / 1_000_000


DC_SUPPLY_PROBE = {**PROBE_CONNECTIONS, "dc_supply": [Requirement("powersupply_dc", "main")]}

# Tolerances as (percent of the simulator value, absolute floor).
DC_PRESENT_TOLERANCES = {"voltage_V": (2.0, 5.0), "current_A": (2.0, 1.0)}
SAMPLE_MAX_AGE_NS = 1_000_000_000
# The charger forwards a new simulator value after the simulator published it, so a response this
# soon after a sample may still report the sample before it.
SAMPLE_TRANSITION_NS = 500_000_000
MIN_CHECKED_RESPONSES = 10


def decode_iso2_frame(library, frame_hex):
    """The JSON body of one ISO 15118-2 V2GTP frame from v2g_messages, decoded by libcbv2g_json_wrapper."""
    exi = bytes.fromhex(frame_hex)[8:]
    out = ctypes.create_string_buffer(65536)
    result = library.cbv2g_decode(exi, len(exi), b"urn:iso:15118:2:2013:MsgDef", out, len(out))
    assert result == 0, f"cbv2g_decode failed with {result}"
    return json.loads(out.value)["V2G_Message"]["Body"]


def physical(value):
    return value["Value"] * 10 ** value["Multiplier"]


def present_value_mismatches(responses, samples, tolerances):
    """Every response that reports a value off the simulator's.

    responses and samples are (monotonic ns, {field: value}) in arrival order. A response is compared
    with the latest sample at or before it, at most SAMPLE_MAX_AGE_NS old; while that sample is younger
    than SAMPLE_TRANSITION_NS the response may report the sample before it instead.
    """

    def matches(reported, sample):
        return all(
            abs(reported[field] - sample[field]) <= max(abs(sample[field]) * pct / 100, absolute)
            for field, (pct, absolute) in tolerances.items()
        )

    mismatches = []
    for at, reported in responses:
        before = [sample for sample in samples if sample[0] <= at]
        if not before or at - before[-1][0] > SAMPLE_MAX_AGE_NS:
            mismatches.append(f"{reported}: no simulator sample in the second before it")
        elif not matches(reported, before[-1][1]) and not (
            len(before) > 1 and at - before[-1][0] < SAMPLE_TRANSITION_NS and matches(reported, before[-2][1])
        ):
            mismatches.append(f"{reported}: simulator {before[-1][1]}")
    return mismatches


@inproc("config-sil-dc.yaml", probe=DC_SUPPLY_PROBE)
async def test_evctl_inproc_iso15118_2_dc_present_values(
    evctl_test_controller, everest_core: EverestCore, request
):
    """Every CurrentDemandRes reports the DC supply simulator's voltage and current."""
    session = Session(everest_core, evctl_test_controller)
    supply, frames = [], []
    session.probe.subscribe_variable(
        "dc_supply", "voltage_current",
        lambda value: supply.append(
            (monotonic_ns(), {"voltage_V": value["voltage_V"], "current_A": value["current_A"]})
        ),
    )
    session.probe.subscribe_variable(
        "charger", "v2g_messages", lambda message: frames.append((monotonic_ns(), message))
    )
    await session.start(["ISO15118_2"], "DC")
    await session.expect_protocol(ISO2_PROTOCOL)
    await wait_for_v2g_message(session.messages, "CurrentDemandRes", timeout=30, min_count=MIN_CHECKED_RESPONSES)
    await session.stop()
    prefix = Path(request.config.getoption("--everest-prefix")).resolve()
    library = ctypes.CDLL(str(prefix / "lib" / "libcbv2g_json_wrapper.so"))
    responses = []
    for at, message in frames:
        if message["id"] == "CurrentDemandRes":
            body = decode_iso2_frame(library, message["exi"])["CurrentDemandRes"]
            voltage, current = physical(body["EVSEPresentVoltage"]), physical(body["EVSEPresentCurrent"])
            responses.append((at, {"voltage_V": voltage, "current_A": current}))
    assert len(responses) >= MIN_CHECKED_RESPONSES
    assert present_value_mismatches(responses, supply, DC_PRESENT_TOLERANCES) == []


@inproc("config-sil-ac-d20-plaintext.yaml", probe=AC_TIMING_PROBE)
async def test_evctl_inproc_d20_ac_charge_loop(evctl_test_controller, everest_core: EverestCore, caplog):
    """AcIsoD20: the -20 AC service, PowerReady, two AC_ChargeLoopReq, CP C after the Start write and B after
    the Stop write, and the session's end."""
    session = Session(everest_core, evctl_test_controller)
    pilot = observe_pilot(session, caplog)
    await session.start(["ISO15118_20"], "AC")
    await session.expect_protocol(D20_AC_PROTOCOL)
    await session.expect_service("AC")
    await session.expect_event("PowerReady")
    await session.expect_loop("AcChargeLoopReq")
    await cp_change(caplog, pilot, "Start", "B", "C")
    await session.stop()
    await cp_change(caplog, pilot, "Stop", "C", "B")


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


@inproc(
    "config-sil-ac-der-d20.yaml",
    probe={
        "charger": [Requirement("iso15118_charger", "charger")],
        "grid_support": [Requirement("iso15118_charger", "grid_support")],
        "evse_manager": [Requirement("evse_manager", "evse")],
    },
)
async def test_evctl_inproc_d20_ac_der_iec_session(evctl_test_controller, everest_core: EverestCore):
    """AcIsoD20DerIec: AC_DER_IEC is selected and the negotiated set is the offered WattCosPhiMode."""
    session = Session(everest_core, evctl_test_controller)
    negotiated = observe_controller_variable(evctl_test_controller, "der_negotiated_functions")
    assert await session.probe.call_command("evse_manager", "set_der_available", {"available": True}) == "Accepted"
    assert await session.probe.call_command(
        "grid_support", "set_active_directives", {"directives": WATT_PF_DIRECTIVES}
    ) == {"accepted": True}
    await session.start(["ISO15118_20"], "AC_DER_IEC")
    await session.expect_protocol(D20_AC_PROTOCOL)
    await session.expect_service("AC_DER_IEC")
    functions = await wait_for_match(negotiated, lambda value: value["flavor"] == "IEC")
    assert functions["functions"] == ["WattCosPhiMode"]
    await session.stop()


@inproc(
    "config-sil-ac-d20-der-sae.yaml",
    probe={
        "charger": [Requirement("iso15118_charger", "charger")],
        "evse_manager": [Requirement("evse_manager", "evse")],
    },
)
async def test_evctl_inproc_d20_ac_der_sae_session(evctl_test_controller, everest_core: EverestCore):
    """AcIsoD20DerSae: AC_DER_SAE is selected and the EV reports the SAE modes it enabled.

    SAE runs the SECC's inert default grid code (grid_support directives reach IEC only), so the
    gate is the service and the SAE flavor of the negotiated set, not its content.
    """
    session = Session(everest_core, evctl_test_controller)
    negotiated = observe_controller_variable(evctl_test_controller, "der_negotiated_functions")
    assert await session.probe.call_command("evse_manager", "set_der_available", {"available": True}) == "Accepted"
    await session.start(["ISO15118_20"], "AC_DER_SAE")
    await session.expect_protocol(D20_AC_PROTOCOL)
    await session.expect_service("AC_DER_SAE")
    await wait_for_match(negotiated, lambda value: value["flavor"] == "SAE")
    await session.stop()


EXPORT_ONLY_PROBE = {
    "charger": [Requirement("iso15118_charger", "charger")],
    "evse_manager": [Requirement("evse_manager", "evse")],
    "api_sink": [Requirement("api_sink", "external_limits")],
}


async def expect_export_only_limit_discharge(session, service):
    """Pushes an export-only limit (import 0 W, export 6900 W) on the EVSE sink, starts service and
    expects the car to report Discharging with a negative current."""
    session.probe.start()
    await session.probe.wait_to_be_ready()
    assert await session.probe.call_command("evse_manager", "set_der_available", {"available": True}) == "Accepted"
    if service == "AC_DER_IEC":
        assert await session.probe.call_command(
            "grid_support", "set_active_directives", {"directives": WATT_PF_DIRECTIVES}
        ) == {"accepted": True}
    # The EnergyManager's first slot starts at the full hour, so the limit must already hold then.
    since = (datetime.now(timezone.utc) - timedelta(hours=2)).isoformat()

    def entry(power_w, current_a):
        return {
            "timestamp": since,
            "limits_to_leaves": {
                "total_power_W": {"value": power_w, "source": "test"},
                "ac_max_current_A": {"value": current_a, "source": "test"},
            },
            "limits_to_root": {},
        }

    await session.probe.call_command(
        "api_sink",
        "set_external_limits",
        {"value": {"schedule_import": [entry(0, 0)], "schedule_export": [entry(6900, 10)], "schedule_setpoints": []}},
    )
    session.events = await start_iso_session(
        session.controller, ["ISO15118_20"], service, "EIM",
        ac={"max_discharge_power_w": 11000}, battery={"discharge_min_soc_pct": 20},
    )
    await session.expect_service(service)
    collector = session.controller.state_collector
    for _ in range(300):
        discharging = [info for info in collector.ev_infos if info["power_flow"] == "Discharging"]
        if discharging:
            break
        await asyncio.sleep(0.1)
    assert discharging, f"no Discharging ev_info; last {collector.ev_infos[-2:]}"
    assert discharging[0]["target_current_a"] < 0, discharging[0]
    await session.stop()


@inproc("config-sil-ac-d20-der-sae.yaml", probe=EXPORT_ONLY_PROBE)
async def test_evctl_inproc_d20_ac_der_sae_export_only_limit_discharges(
    evctl_test_controller, everest_core: EverestCore
):
    """AcIsoD20DerSae under an export-only EnergyManager limit: the car discharges."""
    await expect_export_only_limit_discharge(Session(everest_core, evctl_test_controller), "AC_DER_SAE")


@inproc(
    "config-sil-ac-der-d20.yaml",
    probe={**EXPORT_ONLY_PROBE, "grid_support": [Requirement("iso15118_charger", "grid_support")]},
)
async def test_evctl_inproc_d20_ac_der_iec_export_only_limit_discharges(
    evctl_test_controller, everest_core: EverestCore
):
    """AcIsoD20DerIec under an export-only EnergyManager limit: the car discharges."""
    await expect_export_only_limit_discharge(Session(everest_core, evctl_test_controller), "AC_DER_IEC")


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


@inproc("config-sil-ac-d20-iso2.yaml", probe=AC_TIMING_PROBE)
async def test_evctl_inproc_iso15118_2_ac_session(evctl_test_controller, everest_core: EverestCore, caplog):
    """AcIso2 over plain TCP with EIM: the SECC closes the contactor, two ChargingStatusReq run, and CP goes C
    after the Start write and B after the Stop write."""
    session = Session(everest_core, evctl_test_controller)
    pilot = observe_pilot(session, caplog)
    close_contactor = Mock()
    session.probe.subscribe_variable("charger", "ac_close_contactor", close_contactor)
    await session.start(["ISO15118_2"], "AC")
    await session.expect_protocol(ISO2_PROTOCOL)
    await wait_for_call(close_contactor, timeout=30)
    await session.expect_loop("ChargingStatusReq")
    await cp_change(caplog, pilot, "Start", "B", "C")
    world = evctl_test_controller.ev_driver
    after = world.payload_count("world_state")
    await session.stop()
    await cp_change(caplog, pilot, "Stop", "C", "B")
    world.wait_for(
        "world_state",
        lambda state: state["pilot"] == "Passed" and not state["inlet_locked"]
        and state.get("inlet_lock_state") == "Unlocked",
        after=after,
    )


async def start_ac_timing(controller, everest_core, caplog, protocol):
    session = Session(everest_core, controller)
    pilot = observe_pilot(session, caplog)
    await session.start([protocol], "AC")
    await session.expect_loop("AcChargeLoopReq" if protocol == "ISO15118_20" else "ChargingStatusReq")
    return session, pilot


async def measure_ac_start(controller, everest_core, caplog, protocol):
    session, pilot = await start_ac_timing(controller, everest_core, caplog, protocol)
    elapsed_ms = await cp_change(caplog, pilot, "Start", "B", "C")
    logging.info("%s AC Start write to board CP C observation: %.3f ms", protocol, elapsed_ms)
    assert elapsed_ms <= 250
    await session.stop()


# [V2G2-848] [V2G20-848]: CP B no later than 250 ms after sending PowerDeliveryReq(Stop).
async def measure_ac_stop(controller, everest_core, caplog, protocol):
    session, pilot = await start_ac_timing(controller, everest_core, caplog, protocol)
    await session.stop()
    elapsed_ms = await cp_change(caplog, pilot, "Stop", "C", "B")
    logging.info("%s AC Stop write to board CP B observation: %.3f ms", protocol, elapsed_ms)
    assert elapsed_ms <= 250


@pytest.mark.timing
@inproc("config-sil-ac-d20-iso2.yaml", probe=AC_TIMING_PROBE)
async def test_iso2_ac_start_to_board_cp_c(evctl_test_controller, everest_core, caplog):
    await measure_ac_start(evctl_test_controller, everest_core, caplog, "ISO15118_2")


@pytest.mark.timing
@inproc("config-sil-ac-d20-plaintext.yaml", probe=AC_TIMING_PROBE)
async def test_iso20_ac_start_to_board_cp_c(evctl_test_controller, everest_core, caplog):
    await measure_ac_start(evctl_test_controller, everest_core, caplog, "ISO15118_20")


@pytest.mark.timing
@inproc("config-sil-ac-d20-iso2.yaml", probe=AC_TIMING_PROBE)
async def test_iso2_ac_stop_to_board_cp_b(evctl_test_controller, everest_core, caplog):
    await measure_ac_stop(evctl_test_controller, everest_core, caplog, "ISO15118_2")


@pytest.mark.timing
@inproc("config-sil-ac-d20-plaintext.yaml", probe=AC_TIMING_PROBE)
async def test_iso20_ac_stop_to_board_cp_b(evctl_test_controller, everest_core, caplog):
    await measure_ac_stop(evctl_test_controller, everest_core, caplog, "ISO15118_20")
