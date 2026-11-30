# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest

import asyncio
import time
from copy import deepcopy
from unittest.mock import Mock

import pytest

from everest.testing.core_utils import EverestConfigAdjustmentStrategy
from everest.testing.core_utils.common import Requirement
from everest.testing.core_utils.fixtures import *
from everest.testing.core_utils.probe_module import ProbeModule
from ev_iso15118d20_common import observe_controller_variable, to_thread, wait_for_match, wait_for_v2g_message

pytestmark = [pytest.mark.asyncio, pytest.mark.xdist_group(name="ISO15118")]


class DefaultCar(EverestConfigAdjustmentStrategy):
    def __init__(self, *, confirmation_mode="publish", grid_limit_a=None, **charger_settings):
        self.grid_limit_a = grid_limit_a
        self.confirmation_mode = confirmation_mode
        self.charger_settings = charger_settings

    def adjust_everest_configuration(self, config):
        adjusted = deepcopy(config)
        modules = adjusted["active_modules"]
        if self.grid_limit_a is not None:
            modules["grid_connection_point"]["config_module"]["fuse_limit_A"] = self.grid_limit_a
        car = modules["ev_manager"]
        car["config_module"].pop("car", None)
        car["config_module"].update(publish_bsp_measurements=True, inlet_lock_confirmation_timeout_ms=3000)
        driver = modules["ev_manager_driver"].setdefault("config_module", {})
        driver["inlet_lock_confirmation_mode"] = self.confirmation_mode
        charger = next(module for module in modules.values() if module["module"] == "EvseManager")
        charger["config_module"].update(self.charger_settings)
        return adjusted


@pytest.fixture
def car(evctl_test_controller):
    evctl_test_controller.start()
    return evctl_test_controller


@pytest.mark.everest_core_config("config-sil.yaml")
@pytest.mark.everest_config_adaptions(DefaultCar(ac_hlc_enabled=False))
async def test_default_car_falls_back_after_slac_timeout(car):
    selected = observe_controller_variable(car, "selected")
    await to_thread(car.set_behaviors, {"slac_fallback_s": 2})
    started = time.monotonic()
    car.plug()
    assert await to_thread(car.state_collector.wait_for_state, "Charging", timeout=15), car.state_collector.states
    assert time.monotonic() - started >= 2
    states = car.state_collector.states
    assert states.index("SlacMatching") < states.index("AcBasic") < states.index("Charging")
    assert [call.args[0] for call in selected.call_args_list] == [
        {"protocol": "IEC61851", "service": "AC", "payment": None}
    ]
    await to_thread(car.plug_out)


@pytest.mark.parametrize("protocol, service, payment", [
    pytest.param("ISO15118_2", "AC", "EIM", id="AC EIM", marks=[
        pytest.mark.everest_core_config("config-sil-ac-d20-iso2.yaml"),
        pytest.mark.everest_config_adaptions(DefaultCar(payment_enable_contract=False, payment_enable_eim=True)),
    ]),
    pytest.param("ISO15118_20", "DC", "EIM", id="DC offering Contract and EIM", marks=[
        pytest.mark.everest_core_config("config-sil-dc-d20-tls.yaml"),
        pytest.mark.everest_config_adaptions(DefaultCar(payment_enable_contract=True, payment_enable_eim=True)),
    ]),
    pytest.param("ISO15118_2", "DC", "Contract", id="DC Contract over TLS", marks=[
        pytest.mark.everest_core_config("config-sil-dc-d20-iso2-tls-pnc.yaml"),
        pytest.mark.everest_config_adaptions(DefaultCar(payment_enable_contract=True, payment_enable_eim=False)),
    ]),
])
async def test_default_car_negotiates_charger_offer(car, protocol, service, payment):
    selected = observe_controller_variable(car, "selected")
    await to_thread(car.plug_in_default_car)
    assert await to_thread(car.state_collector.wait_for_state, "Charging", timeout=60), car.state_collector.states
    assert [call.args[0] for call in selected.call_args_list] == [
        {"protocol": protocol, "service": service, "payment": payment}
    ]
    await to_thread(car.plug_out, abrupt=service == "DC")


@pytest.mark.everest_core_config("config-sil-dc-d20-iso2-din.yaml")
@pytest.mark.everest_config_adaptions(DefaultCar())
async def test_ac_only_car_has_no_common_service_on_dc(car):
    selected = observe_controller_variable(car, "selected")
    reason = observe_controller_variable(car, "no_common_mode")
    await to_thread(car.patch_car, {"protocols": ["ISO15118_2"], "services": ["AC"]})
    car.plug()
    assert await to_thread(car.state_collector.wait_for_state, "NoCommonMode", timeout=60)
    await wait_for_match(reason, lambda value: value["reason"] == "no common service")
    assert not selected.called
    assert "Charging" not in car.state_collector.states
    await to_thread(car.plug_out)


@pytest.mark.everest_core_config("config-sil-dc-d20-tls.yaml")
@pytest.mark.everest_config_adaptions(DefaultCar(payment_enable_contract=True, payment_enable_eim=False))
async def test_d20_pnc_only_offer_has_no_common_payment(car):
    reason = observe_controller_variable(car, "no_common_mode")
    selected = observe_controller_variable(car, "selected")
    await to_thread(car.patch_car, {"protocols": ["ISO15118_20"], "services": ["DC"]})
    car.plug()
    await wait_for_match(reason, lambda value: value["reason"] == "no common payment", timeout=60)
    assert await to_thread(car.state_collector.wait_for_state, "NoCommonMode")
    assert not selected.called
    assert "Charging" not in car.state_collector.states
    await to_thread(car.plug_out)


@pytest.mark.everest_core_config("config-sil-ac-d20.yaml")
@pytest.mark.everest_config_adaptions(DefaultCar(ac_nominal_voltage=260))
@pytest.mark.probe_module(connections={"charger": [Requirement("iso15118_charger", "charger")]})
async def test_d20_ac_rejects_out_of_range_offer_before_power(car, everest_core):
    probe = ProbeModule(everest_core.get_runtime_session())
    messages = Mock()
    probe.subscribe_variable("charger", "v2g_messages", messages)
    selected = observe_controller_variable(car, "selected")
    probe.start()
    await probe.wait_to_be_ready()
    await to_thread(car.plug_in_default_car)
    await wait_for_v2g_message(messages, "ServiceDetailReq", timeout=45)
    await wait_for_v2g_message(messages, "SessionStopReq")
    assert await to_thread(car.state_collector.wait_for_state, "Done", timeout=30)
    assert not selected.called
    assert not car.state_collector.faults
    assert "Charging" not in car.state_collector.states
    await to_thread(car.plug_out)


@pytest.mark.everest_core_config("config-sil.yaml")
@pytest.mark.everest_config_adaptions(DefaultCar(ac_hlc_enabled=False))
@pytest.mark.probe_module(connections={"meter": [Requirement("connector_1_powerpath", "powermeter")]})
async def test_soc_taper_reduces_current_then_stops_at_target(car, everest_core):
    probe = ProbeModule(everest_core.get_runtime_session())
    readings = Mock()
    probe.subscribe_variable("meter", "powermeter", readings)
    probe.start()
    await probe.wait_to_be_ready()
    await to_thread(car.patch_car, {
        "protocols": ["IEC61851"], "services": ["AC"],
        "battery": {"capacity_wh": 400, "initial_soc_pct": 75, "target_soc_pct": 98},
    })
    car.plug()
    await wait_for_match(readings, lambda value: value["current_A"]["L1"] > 13, timeout=45)
    readings.reset_mock()
    await wait_for_match(readings, lambda value: 3 < value["current_A"]["L1"] < 9, timeout=120)
    assert await to_thread(car.state_collector.wait_for_state, "Done", timeout=120)
    assert max(info["soc_pct"] for info in car.state_collector.ev_infos) == pytest.approx(98, abs=0.5)
    assert "Charging" in [info["power_flow"] for info in car.state_collector.ev_infos]
    deadline = time.monotonic() + 5
    while car.state_collector.ev_infos[-1]["power_flow"] == "Charging" and time.monotonic() < deadline:
        await asyncio.sleep(0.1)
    assert car.state_collector.ev_infos[-1]["power_flow"] not in ("Charging", "Discharging")
    assert not car.state_collector.faults
    assert car.ev_driver.world_state["pilot"] == "Passed"
    await to_thread(car.plug_out)


@pytest.mark.everest_core_config("config-sil-ac-d20-iso2.yaml")
@pytest.mark.everest_config_adaptions(DefaultCar(ac_hlc_use_5percent=False))
@pytest.mark.parametrize("end", ["stop", "unplug"])
async def test_five_percent_only_waits_on_nominal_pwm(car, end):
    pilot = observe_controller_variable(car, "bsp_event")
    pwm = observe_controller_variable(car, "bsp_measurement")
    reason = observe_controller_variable(car, "no_common_mode")
    await to_thread(car.patch_car, {
        "protocols": ["ISO15118_2"], "services": ["AC"],
        "behaviors": {"ac_hlc_trigger": "five_percent_only", "slac_fallback_s": 1, "inlet_lock": "lock_before_power"},
    })
    car.plug()
    await wait_for_match(pwm, lambda value: 7 < value["cp_pwm_duty_cycle"] < 97)
    await wait_for_match(pilot, lambda value: value["event"] == "B")
    await asyncio.sleep(3)
    assert await to_thread(car.query_state) == "Plugged"
    assert "SlacMatching" not in car.state_collector.states
    assert not reason.called
    assert all(call.args[0]["event"] not in ("C", "PowerOn") for call in pilot.call_args_list)
    if end == "unplug":
        await to_thread(car.ev_driver.unplug().wait)
        await wait_for_match(reason, lambda value: value["reason"] == "no HLC offer")
        assert await to_thread(car.state_collector.wait_for_state, "Unplugged")
        assert "NoCommonMode" not in car.state_collector.states
    else:
        car.stop_session()
        await wait_for_match(reason, lambda value: value["reason"] == "no HLC offer")
        assert await to_thread(car.state_collector.wait_for_state, "NoCommonMode")
        await to_thread(car.plug_out)


@pytest.mark.everest_core_config("config-sil-ac-d20-iso2.yaml")
@pytest.mark.everest_config_adaptions(DefaultCar(ac_hlc_use_5percent=True, ac_enforce_hlc=True))
async def test_five_percent_only_starts_hlc_on_five_percent_pwm(car):
    pwm = observe_controller_variable(car, "bsp_measurement")
    selected = observe_controller_variable(car, "selected")
    await to_thread(car.patch_car, {
        "protocols": ["ISO15118_2"], "services": ["AC"], "payment": ["EIM"],
        "behaviors": {"ac_hlc_trigger": "five_percent_only"},
    })
    car.plug()
    await wait_for_match(pwm, lambda value: 4 < value["cp_pwm_duty_cycle"] < 7)
    assert await to_thread(car.state_collector.wait_for_state, "Charging", timeout=60)
    assert selected.call_args.args[0] == {"protocol": "ISO15118_2", "service": "AC", "payment": "EIM"}
    assert all(not 7 < call.args[0]["cp_pwm_duty_cycle"] < 97 for call in pwm.call_args_list)
    await to_thread(car.plug_out)


@pytest.mark.everest_core_config("config-sil.yaml")
@pytest.mark.everest_config_adaptions(DefaultCar())
async def test_locked_inlet_refuses_unplug_until_ev_stop(car):
    await to_thread(car.plug_in)
    assert await to_thread(car.state_collector.wait_for_state, "Charging")
    world = car.ev_driver
    ack = await to_thread(world.unplug().wait, "Rejected")
    assert ack["reason"] == "connector_locked"
    assert world.world_state["pilot"] == "Passed"
    assert world.world_state["inlet_locked"]
    after = world.payload_count("world_state")
    car.stop_session()
    await to_thread(
        world.wait_for, "world_state",
        lambda state: state["pilot"] == "Passed" and not state["inlet_locked"] and state.get("inlet_lock_state") == "Unlocked",
        after=after, timeout=30,
    )
    await to_thread(world.unplug().wait)
    assert await to_thread(car.state_collector.wait_for_state, "Unplugged")


@pytest.mark.everest_core_config("config-sil.yaml")
@pytest.mark.everest_config_adaptions(DefaultCar())
async def test_failed_inlet_lock_ends_mated_without_power(car):
    lock = observe_controller_variable(car, "inlet_lock")
    fault = observe_controller_variable(car, "fault")
    bsp = observe_controller_variable(car, "bsp_event")
    await to_thread(car.ev_driver.inject_fault("inlet_lock_fail_lock").wait)
    await to_thread(car.plug_in)
    await wait_for_match(lock, lambda value: value["state"] == "LockFailed" and value["reason"] == "inlet_lock_failed")
    assert await to_thread(car.state_collector.wait_for_state, "Done")
    assert "Charging" not in car.state_collector.states
    await wait_for_match(fault, lambda value: value.get("reason") == "inlet_lock_failed")
    assert all(call.args[0]["event"] not in ("C", "PowerOn") for call in bsp.call_args_list)
    assert car.ev_driver.world_state["pilot"] == "Passed"
    await to_thread(car.ev_driver.clear_fault().wait)
    await to_thread(car.plug_out)


@pytest.mark.everest_core_config("config-sil.yaml")
@pytest.mark.everest_config_adaptions(DefaultCar())
async def test_failed_unlock_keeps_the_connector_mated(car):
    lock = observe_controller_variable(car, "inlet_lock")
    fault = observe_controller_variable(car, "fault")
    world = car.ev_driver
    await to_thread(car.plug_in)
    assert await to_thread(car.state_collector.wait_for_state, "Charging")
    await to_thread(world.inject_fault("inlet_lock_fail_unlock").wait)
    car.stop_session()
    await wait_for_match(lock, lambda v: v["state"] == "UnlockFailed" and v["reason"] == "inlet_unlock_failed")
    await wait_for_match(fault, lambda v: v["type"] == "InletLock" and v.get("reason") == "inlet_unlock_failed")
    ack = await to_thread(world.unplug().wait, "Rejected")
    assert ack["reason"] == "connector_locked"
    assert world.world_state["pilot"] == "Passed" and world.world_state["inlet_locked"]
    await to_thread(world.clear_fault().wait)
    await to_thread(car.plug_out, abrupt=True)


@pytest.mark.everest_core_config("config-sil.yaml")
@pytest.mark.everest_config_adaptions(DefaultCar())
async def test_abrupt_unplug_reports_forced_removal(car):
    world = car.ev_driver
    await to_thread(car.plug_in)
    assert await to_thread(car.state_collector.wait_for_state, "Charging")
    await to_thread(world.wait_for, "world_state", lambda v: v["pilot"] == "Passed" and v.get("inlet_locked") is True)
    after = world.payload_count("world_state")
    await to_thread(car.plug_out, abrupt=True)
    await to_thread(world.wait_for, "world_state",
                    lambda v: v.get("fault") == "AbruptUnplug" and v["pilot"] == "Withheld" and v.get("inlet_locked") is False,
                    after=after)
    assert await to_thread(car.state_collector.wait_for_state, "Unplugged")


@pytest.mark.everest_core_config("config-sil.yaml")
@pytest.mark.everest_config_adaptions(DefaultCar(confirmation_mode="never"))
async def test_unconfirmed_lock_times_out_before_power(car):
    lock = observe_controller_variable(car, "inlet_lock")
    bsp = observe_controller_variable(car, "bsp_event")
    fault = observe_controller_variable(car, "fault")
    world = car.ev_driver
    started = time.monotonic()
    await to_thread(car.plug_in)
    await wait_for_match(lock, lambda v: v["state"] == "Locking")
    await to_thread(world.wait_for, "world_state",
                    lambda v: v["pilot"] == "Passed" and v.get("inlet_locked") is True and "inlet_lock_state" not in v)
    await wait_for_match(lock, lambda v: v["state"] == "LockFailed" and v["reason"] == "inlet_lock_failed"
                         and v["confirmation"] == "pending" and v["lock_state"] == "Unknown", timeout=10)
    assert time.monotonic() - started >= 3
    await wait_for_match(fault, lambda v: v["type"] == "InletLock" and v.get("reason") == "inlet_lock_failed")
    assert await to_thread(car.state_collector.wait_for_state, "Done")
    assert not any(call.args[0]["event"] in ("C", "PowerOn") for call in bsp.call_args_list)
    assert "Charging" not in car.state_collector.states
    await to_thread(car.plug_out, abrupt=True)


@pytest.mark.everest_core_config("config-sil-dc-d20-tls.yaml")
@pytest.mark.everest_config_adaptions(DefaultCar())
@pytest.mark.probe_module(connections={"charger": [Requirement("iso15118_charger", "charger")]})
async def test_d20_reports_lock_failure_to_the_charger(car, everest_core):
    probe = ProbeModule(everest_core.get_runtime_session())
    termination = Mock()
    probe.subscribe_variable("charger", "ev_termination", termination)
    probe.start()
    await probe.wait_to_be_ready()
    await to_thread(car.ev_driver.inject_fault("inlet_lock_fail_lock").wait)
    await to_thread(car.patch_car, {
        "protocols": ["ISO15118_20"], "services": ["DC"], "payment": ["EIM"],
        "behaviors": {"inlet_lock": "lock_before_power"},
    })
    car.plug()
    report = await wait_for_match(termination, lambda v: v["ev_termination_code"] == "inlet_lock_failed", timeout=60)
    assert "FAILED_ChargerConnectorLockFault" in report["ev_termination_explanation"]
    assert await to_thread(car.state_collector.wait_for_state, "Done")
    assert "Charging" not in car.state_collector.states
    await to_thread(car.ev_driver.clear_fault().wait)
    await to_thread(car.plug_out)


@pytest.mark.everest_core_config("config-sil.yaml")
@pytest.mark.everest_config_adaptions(DefaultCar(ac_hlc_enabled=False))
async def test_reset_car_drops_pending_edits_and_preserves_active_car(car):
    behaviors = observe_controller_variable(car, "behaviors")
    await to_thread(car.set_soc, 80)
    await to_thread(car.set_behaviors, {"at_target": "idle"})
    await wait_for_match(behaviors, lambda value: value["at_target"] == "idle")
    behaviors.reset_mock()
    await to_thread(car.reset_car)
    await wait_for_match(behaviors, lambda value: value["at_target"] == "stop")
    soc = observe_controller_variable(car, "ev_info")
    await to_thread(car.patch_car, {"protocols": ["IEC61851"], "services": ["AC"]})
    car.plug()
    assert await to_thread(car.state_collector.wait_for_state, "Charging")
    soc.reset_mock()
    await wait_for_match(soc, lambda value: value["soc_pct"] == pytest.approx(30, abs=0.5))
    await to_thread(car.set_behaviors, {"at_target": "idle"})
    await to_thread(car.set_soc, 90)
    await to_thread(car.reset_car)
    behaviors.reset_mock()
    assert await to_thread(car.query_state) == "Charging"
    await wait_for_match(behaviors, lambda value: value["at_target"] == "idle")
    await to_thread(car.plug_out)
    assert await to_thread(car.state_collector.wait_for_state, "Unplugged")
    car.plug()
    assert await to_thread(car.state_collector.wait_for_state, "Charging", timeout=60)
    soc.reset_mock()
    await wait_for_match(soc, lambda value: value["soc_pct"] == pytest.approx(30, abs=0.5))
    await to_thread(car.plug_out)


@pytest.mark.everest_core_config("config-sil.yaml")
@pytest.mark.probe_module(connections={"meter": [Requirement("connector_1_powerpath", "powermeter")]})
@pytest.mark.parametrize("ramp", [
    pytest.param(False, id="zero-power", marks=pytest.mark.everest_config_adaptions(
        DefaultCar(ac_hlc_enabled=False, grid_limit_a=30))),
    pytest.param(True, id="32A-ramp", marks=pytest.mark.everest_config_adaptions(DefaultCar(ac_hlc_enabled=False))),
])
async def test_basic_ac_meter_at_requested_current(car, everest_core, ramp):
    probe = ProbeModule(everest_core.get_runtime_session())
    readings = Mock()
    relay = observe_controller_variable(car, "bsp_event")
    pilot = observe_controller_variable(car, "bsp_measurement")
    probe.subscribe_variable("meter", "powermeter", readings)
    probe.start()
    await probe.wait_to_be_ready()
    if ramp:
        car.run_scenario("AcIecRampUp")
    else:
        await to_thread(car.patch_car, {
            "protocols": ["IEC61851"], "services": ["AC"],
            "ac": {"charging_current_a": 6, "min_charge_power_w": 0, "max_charge_power_w": 0},
        })
        car.plug()
        await wait_for_match(pilot, lambda sample: sample["cp_pwm_duty_cycle"] == pytest.approx(50, abs=0.1))
    await wait_for_match(relay, lambda event: event["event"] == "PowerOn")
    expected = 32 if ramp else 0
    for _ in range(2):
        readings.reset_mock()
        await wait_for_match(readings, lambda value: all(
            value["current_A"][line] == pytest.approx(expected, abs=0.5) for line in ("L1", "L2", "L3")
        ), timeout=40)
    switches = [call.args[0]["event"] for call in relay.call_args_list if call.args[0]["event"] in ("PowerOn", "PowerOff")]
    assert switches[switches.index("PowerOn"):] == ["PowerOn"]
    await to_thread(car.plug_out)
    assert await to_thread(car.state_collector.wait_for_state, "Unplugged")
