# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest
"""Exercise EvController and EvDriverSim helpers at the MQTT boundary against their AsyncAPI schemas."""

import json
from copy import deepcopy
from functools import lru_cache
from pathlib import Path

import jsonschema
import yaml
import sys
import threading
import time
import types
from typing import Any, Dict
from unittest.mock import MagicMock

import paho.mqtt.client as mqtt
import pytest


# Stub out the heavy `everest.testing.core_utils.everest_core` import
# so the controller module loads without booting libeverestpy. The
# controller only uses `EverestCore` as a type hint, so a placeholder
# class is sufficient.
_stub_everest_core_mod = types.ModuleType(
    "everest.testing.core_utils.everest_core"
)


class _StubEverestCore:  # pragma: no cover - placeholder only
    pass


_stub_everest_core_mod.EverestCore = _StubEverestCore  # type: ignore[attr-defined]
sys.modules.setdefault(
    "everest.testing.core_utils.everest_core", _stub_everest_core_mod
)

import os  # noqa: E402

_PKG_SRC = os.path.normpath(
    os.path.join(os.path.dirname(__file__), "..", "src")
)
if _PKG_SRC not in sys.path:
    sys.path.insert(0, _PKG_SRC)

from everest.testing.core_utils.controller.evctl_test_controller import (  # noqa: E402
    DEFAULT_BPT,
    EvControllerTestController,
    StateCollector,
)
from everest.testing.core_utils.sim_registry import (  # noqa: E402
    EvControllerDriver,
    NoSimulatorError,
    SimNotReadyError,
)


def _car(car: str, world: str, connector_id: int) -> dict:
    """The car behind its EvDriverSim, on the board of the EvseManager with this connector_id."""
    board = f"{car}_board"
    return {
        car: {"module": "EvController", "connections": {
            "ev_board_support": [{"module_id": world, "implementation_id": "board_support"}]}},
        world: {"module": "EvDriverSim", "connections": {
            "ev_board_support": [{"module_id": board, "implementation_id": "ev_board_support"}],
            "ev_controller": [{"module_id": car, "implementation_id": "main"}]}},
        board: {"module": "YetiSimulator"},
        f"{car}_evse": {"module": "EvseManager", "config_module": {"connector_id": connector_id},
                        "connections": {"bsp": [{"module_id": board, "implementation_id": "board_support"}]}},
    }


@pytest.fixture
def mock_everest_core(tmp_path) -> MagicMock:
    """Mimic the surface of `EverestCore` that the controller reads."""
    core = MagicMock()
    core.mqtt_external_prefix = "ext/"
    core.everest_uuid = "uuid-1234"
    core.everest_config = {"active_modules": _car("ev_manager", "world", 1)}
    core.everest_config_path = tmp_path / "config.yaml"
    core.everest_config_path.write_text(yaml.safe_dump(core.everest_config))
    return core


@pytest.fixture
def controller(monkeypatch, mock_everest_core):
    """Construct a controller with paho.Client fully mocked.

    The MQTT client's `publish`, `connect`, `loop_start`,
    `subscribe`, `message_callback_add`, and `disconnect` methods
    are all MagicMocks so we can assert on `publish` calls directly.
    """
    import everest.testing.core_utils.sim_registry as mod

    fake_client = MagicMock()
    fake_client.publish = MagicMock(return_value=mqtt.MQTTMessageInfo(1))
    fake_client.connect = MagicMock()
    fake_client.loop_start = MagicMock()
    fake_client.loop_stop = MagicMock()
    fake_client.disconnect = MagicMock()
    fake_client.subscribe = MagicMock()
    fake_client.message_callback_add = MagicMock()

    monkeypatch.setattr(mod.mqtt, "Client", MagicMock(return_value=fake_client))

    mock_everest_core.everest_config_path.write_text(yaml.safe_dump(mock_everest_core.everest_config))
    fake_client.connect.side_effect = lambda *_a: fake_client.on_connect(fake_client, None, {}, 0)
    ctrl = _started(mock_everest_core, fake_client)
    yield ctrl
    ctrl.stop()


def _started(core, fake) -> EvControllerTestController:
    """Start a controller on `fake`, with its cars ready and no publishes recorded."""
    ctrl = EvControllerTestController(core)
    ctrl.start()
    ctrl._registry._ready = True
    ctrl._fake_client = fake  # type: ignore[attr-defined]
    fake.publish.reset_mock()
    return ctrl


@lru_cache(maxsize=None)
def _api_components(api):
    specs = Path(__file__).resolve().parents[4] / "docs/source/reference/EVerest_API"
    specs = Path(os.environ.get("EVEREST_API_SPEC_DIR", specs))
    return yaml.safe_load((specs / f"{api}_API.yaml").read_text())["components"]


def _merge_profile(profile, patch):
    for key, value in patch.items():
        if value is None:
            profile.pop(key, None)
        elif isinstance(value, dict):
            _merge_profile(profile.setdefault(key, {}), value)
        else:
            profile[key] = value
    return profile


def _all_publishes(ctrl: EvControllerTestController):
    publishes = []
    for call in ctrl._fake_client.publish.call_args_list:
        topic, raw = call.args
        payload = json.loads(raw)
        api, _, _, command = topic.split("/")[-4:]
        components = _api_components(api)
        schema = components["messages"][f"send_{command}"]["payload"]
        jsonschema.Draft7Validator({"components": components, **schema}).validate(payload)
        if command == "patch_car":
            profile = components["schemas"]["CarProfile"]
            base = deepcopy(profile["examples"][0])
            jsonschema.Draft7Validator({"components": components, **profile}).validate(_merge_profile(base, payload))
        publishes.append((topic, payload))
    return publishes


def _last_publish(ctrl: EvControllerTestController):
    return _all_publishes(ctrl)[-1]


def _make_msg(topic: str, payload: Any):
    """Build a minimal paho-shaped message object for callback invocation."""
    msg = types.SimpleNamespace()
    msg.topic = topic
    msg.payload = json.dumps(payload).encode("utf-8")
    return msg


def test_start_and_stop_own_everest(mock_everest_core, controller):
    mock_everest_core.start.assert_called_once()
    controller.stop()
    mock_everest_core.stop.assert_called_once()


def test_start_enables_the_car(monkeypatch, mock_everest_core):
    import everest.testing.core_utils.sim_registry as mod

    fake = MagicMock()
    fake.publish.return_value = mqtt.MQTTMessageInfo(1)
    fake.connect.side_effect = lambda *_a: fake.on_connect(fake, None, {}, 0)
    monkeypatch.setattr(mod.mqtt, "Client", MagicMock(return_value=fake))
    ctrl = EvControllerTestController(mock_everest_core)
    ctrl.start()
    try:
        ctrl._fake_client = fake
        assert _all_publishes(ctrl) == [("ext/everest_api/1/ev_controller/ev_manager/m2e/enable", True)]
    finally:
        ctrl.stop()


@pytest.mark.parametrize("helper,kwargs,example", [
    ("plug_in_default_car", {}, "Leave the accumulated pending car unchanged."),
    ("plug_in", {}, "plug_in requests 32 A single-phase basic AC."),
    ("plug_in_ac_iso", {"payment_type": "external_payment"}, "plug_in_ac_iso with external payment."),
    ("plug_in_ac_iso", {"payment_type": "EIM", "iso15118_20": True}, "plug_in_ac_iso with ISO 15118-20."),
    ("plug_in_dc_iso", {"payment_type": "contract"}, "plug_in_dc_iso with contract payment."),
    ("plug_in_dc_iso", {"payment_type": "ExternalPayment", "iso15118_20": True}, "plug_in_dc_iso with ISO 15118-20."),
    ("plug_in_dc_iso", {"payment_type": "EIM", "energy_mode": "dc_bpt"}, "plug_in_dc_iso with dc_bpt."),
])
def test_complete_plug_replaces_pending_soc(world_controller, helper, kwargs, example):
    car = "ext/everest_api/1/ev_controller/ev_manager/m2e"
    world_controller.set_soc(42.5)
    getattr(world_controller, helper)(**kwargs)
    examples = _api_components("ev_controller")["messages"]["send_patch_car"]["examples"]
    assert _all_publishes(world_controller) == [
        (f"{car}/patch_car", {"battery": {"initial_soc_pct": 42.5}}),
        (f"{car}/reset_car", {}),
        (f"{car}/patch_car", next(item["payload"] for item in examples if item["summary"] == example)),
        ("ext/everest_api/1/ev_driver_sim/world/m2e/plug", {}),
    ]


@pytest.mark.parametrize("helper", ["plug_in_ac_iso", "plug_in_dc_iso"])
@pytest.mark.parametrize("kwargs", [{}, {"payment_type": ""}, {"payment_type": "cash"}])
def test_iso_plug_requires_payment_type(world_controller, helper, kwargs):
    with pytest.raises(ValueError, match="expected one of"):
        getattr(world_controller, helper)(**kwargs)
    assert _all_publishes(world_controller) == []


@pytest.mark.parametrize("mcs,bpt,service", [
    (False, None, "DC"), (True, False, "MCS"), (False, True, "DC_BPT"),
    (True, {**DEFAULT_BPT, "discharge_target_current": 12.5}, "MCS_BPT"),
])
def test_plug_in_dc_d20(world_controller, mcs, bpt, service):
    world_controller.plug_in_dc_d20(mcs=mcs, bpt=bpt)
    patch = {"protocols": ["ISO15118_20"], "services": [service], "payment": ["EIM"]}
    if mcs:
        patch["inlet"] = "MCS"
    if bpt:
        patch["dc"] = {"max_discharge_current_a": 50, "max_discharge_power_w": 11000,
                       "discharge_target_current_a": 30 if bpt is True else 12.5}
        patch["battery"] = {"discharge_min_soc_pct": 20}
    car = "ext/everest_api/1/ev_controller/ev_manager/m2e"
    assert _all_publishes(world_controller) == [
        (f"{car}/reset_car", {}), (f"{car}/patch_car", patch),
        ("ext/everest_api/1/ev_driver_sim/world/m2e/plug", {}),
    ]


@pytest.mark.parametrize("state,abrupt", [
    (None, False), ("Unplugged", False), ("Disabled", False), ("Charging", True),
])
def test_plug_out_publishes_unplug(world_controller, state, abrupt):
    controller = world_controller
    if state is not None:
        on_state, state_topic = _state_callback(controller)
        on_state(None, None, _make_msg(state_topic, {"state": state, "substate": None}))
    controller.plug_out(abrupt=abrupt)
    assert len(_all_publishes(controller)) == 1
    topic, payload = _last_publish(controller)
    assert topic.endswith("/m2e/unplug")
    assert payload == ({"abrupt": True} if abrupt else {})


@pytest.mark.parametrize("abrupt", [False, True])
def test_plug_out_reports_driver_rejection(world_controller, abrupt):
    client = world_controller._fake_client
    ack_topic = world_controller.ev_driver.base_e2m + "/command_ack"
    callback = dict(call.args for call in client.message_callback_add.call_args_list)[ack_topic]

    def reject(topic, _payload):
        assert topic.endswith("/m2e/unplug")
        ack = {"command": "unplug", "status": "Rejected", "reason": "connector_locked"}
        callback(None, None, _make_msg(ack_topic, ack))
        return mqtt.MQTTMessageInfo(1)

    client.publish.side_effect = reject
    with pytest.raises(AssertionError, match="unplug rejected: connector_locked"):
        world_controller.plug_out(abrupt=abrupt)


@pytest.mark.parametrize("helper", ["plug_out", "plug_out_iso"])
def test_plug_out_stops_then_unplugs(world_controller, helper):
    controller = world_controller
    on_state, state_topic = _state_callback(controller)
    on_state(None, None, _make_msg(state_topic, {"state": "Charging", "substate": "Transfer"}))
    getattr(controller, helper)()
    publishes = _all_publishes(controller)
    assert publishes[0][0].endswith("/m2e/stop_session")
    assert publishes[0][1] == {}
    assert publishes[1][0].endswith("/m2e/query_state")
    assert publishes[2][0].endswith("/m2e/unplug")
    assert publishes[2][1] == {}


def test_stop_session_defaults_to_the_clean_teardown(controller):
    controller.stop_session()
    topic, payload = _last_publish(controller)
    assert topic.endswith("/m2e/stop_session")
    assert payload == {}


def test_stop_session_abort_asks_for_the_abrupt_teardown(controller):
    controller.stop_session(abort=True)
    topic, payload = _last_publish(controller)
    assert topic.endswith("/m2e/stop_session")
    assert payload == {"abort": True}


def test_set_present_values_sends_only_the_overridden_field(controller):
    controller.set_present_values(present_voltage=350.0)
    topic, payload = _last_publish(controller)
    assert topic.endswith("/m2e/set_present_values")
    # Omitting the other field is what keeps it echoing the delivered value
    # instead of being reported as a measured zero.
    assert payload == {"present_voltage": 350.0}


def test_set_present_values_sends_both_when_both_are_given(controller):
    controller.set_present_values(present_voltage=350.0, present_active_power=1000.0)
    _topic, payload = _last_publish(controller)
    assert payload == {"present_voltage": 350.0, "present_active_power": 1000.0}


def test_set_present_values_with_no_arguments_overrides_nothing(controller):
    controller.set_present_values()
    _topic, payload = _last_publish(controller)
    assert payload == {}


def test_set_present_values_keeps_an_explicit_zero(controller):
    # A deliberate zero is a measurement the test asked for, so it must be
    # sent rather than dropped as if it were absent.
    controller.set_present_values(present_voltage=0.0)
    _topic, payload = _last_publish(controller)
    assert payload == {"present_voltage": 0.0}


@pytest.mark.parametrize("helper", ["pause_session", "pause_iso_session"])
def test_pause_session_publishes_pause_session(controller, helper):
    getattr(controller, helper)()
    topic, payload = _last_publish(controller)
    assert topic.endswith("/m2e/pause_session")
    assert payload == {}


@pytest.mark.parametrize("helper", ["resume_session", "resume_iso_session_ac", "resume_iso_session_dc"])
def test_resume_session_publishes_resume_session(controller, helper):
    getattr(controller, helper)()
    topic, payload = _last_publish(controller)
    assert topic.endswith("/m2e/resume_session")
    assert payload == {}


@pytest.mark.parametrize(
    "fault",
    ["DiodeFail", "RcdError", "CpErrorE"],
)
def test_inject_fault_supports_each_fault_type(world_controller, fault):
    controller = world_controller
    controller.inject_fault(fault)
    topic, payload = _last_publish(controller)
    assert topic.endswith("/m2e/inject_fault")
    assert payload == {"type": fault}


def test_clear_fault_publishes_clear_fault(world_controller):
    controller = world_controller
    controller.clear_fault()
    topic, payload = _last_publish(controller)
    assert topic.endswith("/m2e/clear_fault")
    assert payload == {}


def test_run_scenario_publishes_name(world_controller):
    controller = world_controller
    controller.run_scenario("AcIecBasic")
    topic, payload = _last_publish(controller)
    assert topic == "ext/everest_api/1/ev_driver_sim/world/m2e/run_scenario"
    assert payload == {"name": "AcIecBasic"}


def test_run_scenario_without_timing_omits_timing_key(world_controller):
    controller = world_controller
    """When no timing is given, the wire payload must not carry a `timing` key."""
    controller.run_scenario("AcIecBasic")
    topic, payload = _last_publish(controller)
    assert topic == "ext/everest_api/1/ev_driver_sim/world/m2e/run_scenario"
    assert payload == {"name": "AcIecBasic"}
    assert "timing" not in payload


def test_run_scenario_with_timing_includes_timing_dict(world_controller):
    controller = world_controller
    """When timing is provided, the wire payload embeds it verbatim."""
    timing = {
        "pause_at_ms": 2000,
        "resume_at_ms": 4000,
        "stop_after_ms": 6000,
    }
    controller.run_scenario("AcIecPauseResume", timing=timing)
    topic, payload = _last_publish(controller)
    assert topic == "ext/everest_api/1/ev_driver_sim/world/m2e/run_scenario"
    assert payload == {"name": "AcIecPauseResume", "timing": timing}


def test_run_scenario_with_partial_timing_only_sends_provided_fields(world_controller):
    controller = world_controller
    """Only the fields present in the `timing` dict are sent on the wire."""
    timing = {"stop_after_ms": 5000}
    controller.run_scenario("AcIecBasic", timing=timing)
    _topic, payload = _last_publish(controller)
    assert payload["timing"] == {"stop_after_ms": 5000}
    assert "pause_at_ms" not in payload["timing"]
    assert "resume_at_ms" not in payload["timing"]


def test_run_scenario_with_empty_timing_omits_timing_key(world_controller):
    controller = world_controller
    """An empty dict for `timing` is treated the same as None: key omitted."""
    controller.run_scenario("AcIecBasic", timing={})
    _topic, payload = _last_publish(controller)
    assert "timing" not in payload


def test_set_soc_publishes_percent(world_controller):
    world_controller.set_soc(42.5)
    topic, payload = _last_publish(world_controller)
    assert topic.endswith("/m2e/patch_car")
    assert payload == {"battery": {"initial_soc_pct": 42.5}}


def test_set_charging_current_publishes_current_and_phases(controller):
    controller.set_charging_current(16.0, three_phases=False)
    topic, payload = _last_publish(controller)
    assert topic.endswith("/m2e/set_charging_current")
    assert payload == {"current_a": 16.0, "three_phases": False}


def test_set_charging_current_with_ramp_ms(controller):
    controller.set_charging_current(20.0, three_phases=True, ramp_ms=2500)
    topic, payload = _last_publish(controller)
    assert topic.endswith("/m2e/set_charging_current")
    assert payload == {
        "current_a": 20.0,
        "three_phases": True,
        "ramp_ms": 2500,
    }


def test_set_charging_current_without_ramp_ms_omits_key(controller):
    controller.set_charging_current(16.0, three_phases=False)
    _topic, payload = _last_publish(controller)
    assert "ramp_ms" not in payload


def test_ramp_to_current_converts_duration_to_ramp_ms(controller):
    controller.ramp_to_current(32.0, three_phases=True, duration_s=5)
    topic, payload = _last_publish(controller)
    assert topic.endswith("/m2e/set_charging_current")
    assert payload == {
        "current_a": 32.0,
        "three_phases": True,
        "ramp_ms": 5000,
    }


def test_play_charging_curve_publishes_patch_car_with_curve(world_controller):
    points = [
        {"t_offset_ms": 0, "current_a": 6.0, "three_phases": True},
        {
            "t_offset_ms": 1000,
            "current_a": 16.0,
            "three_phases": True,
            "ramp_ms": 500,
        },
    ]
    world_controller.play_charging_curve(points, loop=False)
    topic, payload = _last_publish(world_controller)
    assert topic.endswith("/m2e/patch_car")
    assert payload == {"protocols": ["ISO15118_2"], "services": ["DC"], "payment": ["EIM"],
                       "session": {"curve": {"points": points, "loop": False}}}


def _state_callback(controller):
    """Resolve the e2m/state callback paho would invoke, and its topic."""
    fake = controller._fake_client  # type: ignore[attr-defined]
    callbacks = {
        call.args[0]: call.args[1]
        for call in fake.message_callback_add.call_args_list
    }
    state_topic = controller.base_e2m + "/state"
    assert state_topic in callbacks
    return callbacks[state_topic], state_topic


def test_query_state_publishes_the_command_and_returns_the_answer(controller):
    on_state, state_topic = _state_callback(controller)
    fake = controller._fake_client  # type: ignore[attr-defined]

    def answer(topic, _payload):
        if topic.endswith("/m2e/query_state"):
            on_state(None, None, _make_msg(state_topic, {"state": "Faulted", "substate": None}))
        return mqtt.MQTTMessageInfo(1)

    fake.publish.side_effect = answer

    assert controller.query_state(timeout=5.0) == "Faulted"
    topics = [topic for topic, _payload in _all_publishes(controller)]
    assert any(topic.endswith("/m2e/query_state") for topic in topics)


def test_query_state_returns_none_when_the_simulator_never_answers(controller):
    # No side effect on publish, so nothing lands on e2m/state. A cache read
    # would have returned a stale value here; the real command reports the
    # silence instead.
    on_state, state_topic = _state_callback(controller)
    on_state(None, None, _make_msg(state_topic, {"state": "Charging", "substate": "Transfer"}))

    assert controller.query_state(timeout=0.2) is None


def test_last_observed_state_reads_the_cache_without_publishing(controller):
    on_state, state_topic = _state_callback(controller)
    fake = controller._fake_client  # type: ignore[attr-defined]

    on_state(None, None, _make_msg(state_topic, {"state": "Charging", "substate": "Transfer"}))
    before = fake.publish.call_count
    assert controller.last_observed_state() == "Charging"

    on_state(None, None, _make_msg(state_topic, {"state": "Done", "substate": None}))
    assert controller.last_observed_state() == "Done"
    assert fake.publish.call_count == before


def _build_collector():
    client = MagicMock()
    car = EvControllerDriver(client, "ext/", "ev_manager")
    car.arm()
    collector = StateCollector(car)
    callbacks = {c.args[0]: c.args[1] for c in client.message_callback_add.call_args_list}
    return collector, client, callbacks


def test_state_collector_demuxes_state_messages():
    collector, _client, callbacks = _build_collector()
    state_topic = "ext/everest_api/1/ev_controller/ev_manager/e2m/state"
    callbacks[state_topic](None, None, _make_msg(state_topic, {"state": "Plugged", "substate": None}))
    callbacks[state_topic](None, None, _make_msg(state_topic, {"state": "Charging", "substate": "Transfer"}))
    callbacks[state_topic](None, None, _make_msg(state_topic, {"state": "Charging", "substate": "Paused"}))
    callbacks[state_topic](None, None, _make_msg(state_topic, {"state": "Faulted", "substate": "ChargerFault"}))
    assert collector.states == ["Plugged", "Charging", "Charging", "Paused", "Faulted", "ChargerFault"]
    assert collector.state_reports[-2:] == [{"state": "Charging", "substate": "Paused"},
                                           {"state": "Faulted", "substate": "ChargerFault"}]


def test_state_collector_ignores_malformed_state_payload():
    collector, _client, callbacks = _build_collector()
    state_topic = "ext/everest_api/1/ev_controller/ev_manager/e2m/state"
    bad = types.SimpleNamespace()
    bad.topic = state_topic
    bad.payload = b"\xff\xfe not json"
    callbacks[state_topic](None, None, bad)
    callbacks[state_topic](None, None, _make_msg(state_topic, {"not": "a string"}))
    assert collector.states == []


def test_state_collector_wait_for_state_returns_true_when_already_matching():
    collector, _client, callbacks = _build_collector()
    state_topic = "ext/everest_api/1/ev_controller/ev_manager/e2m/state"
    callbacks[state_topic](None, None, _make_msg(state_topic, {"state": "Charging", "substate": "Transfer"}))
    assert collector.wait_for_state("Charging", timeout=0.1) is True


def test_state_collector_wait_for_state_times_out_when_no_match():
    collector, _client, _callbacks = _build_collector()
    assert collector.wait_for_state("Charging", timeout=0.05) is False


def test_state_collector_wait_for_state_catches_transient_state():
    # The FSM passes through "Charging" transiently and ends on "Done".
    # A last_state-only wait would miss it and time out; matching the
    # full history from the call's high-water mark catches it.
    collector, _client, callbacks = _build_collector()
    state_topic = "ext/everest_api/1/ev_controller/ev_manager/e2m/state"

    def feed_after_block():
        time.sleep(0.05)  # let wait_for_state block first
        callbacks[state_topic](None, None, _make_msg(state_topic, {"state": "Plugged", "substate": None}))
        callbacks[state_topic](None, None, _make_msg(state_topic, {"state": "Charging", "substate": "Transfer"}))
        callbacks[state_topic](None, None, _make_msg(state_topic, {"state": "Done", "substate": None}))

    t = threading.Thread(target=feed_after_block)
    t.start()
    try:
        assert collector.wait_for_state("Charging", timeout=2.0) is True
        assert collector.states[-1] == "Done"
    finally:
        t.join()


def test_wait_for_soc_progress_detects_increase():
    collector, _client, callbacks = _build_collector()
    ev_info_topic = "ext/everest_api/1/ev_controller/ev_manager/e2m/ev_info"

    def feed_after_block():
        time.sleep(0.05)
        callbacks[ev_info_topic](
            None, None, _make_msg(ev_info_topic, {"soc_pct": 30.0})
        )
        callbacks[ev_info_topic](
            None, None, _make_msg(ev_info_topic, {"soc_pct": 30.5})
        )

    t = threading.Thread(target=feed_after_block)
    t.start()
    try:
        assert collector.wait_for_soc_progress(
            min_increase=0.1, timeout=2.0
        ) is True
    finally:
        t.join()


def test_wait_for_soc_progress_times_out_when_flat():
    collector, _client, callbacks = _build_collector()
    ev_info_topic = "ext/everest_api/1/ev_controller/ev_manager/e2m/ev_info"
    callbacks[ev_info_topic](
        None, None, _make_msg(ev_info_topic, {"soc_pct": 42.0})
    )
    callbacks[ev_info_topic](
        None, None, _make_msg(ev_info_topic, {"soc_pct": 42.0})
    )
    assert collector.wait_for_soc_progress(min_increase=0.1, timeout=0.05) is False


def _report_unplug_at_charger(callbacks):
    """Each charger board reports CP A, as YetiSimulator does on its next sample after an unplug."""
    for topic in [t for t in callbacks if t.endswith("/var/event")]:
        callbacks[topic](None, None, _make_msg(topic, {"msg_type": "Var", "data": {"data": {"event": "A"}}}))


@pytest.fixture
def world_controller(monkeypatch, mock_everest_core):
    import everest.testing.core_utils.sim_registry as mod

    mock_everest_core.everest_config["active_modules"]["wrong_world"] = {"module": "EvDriverSim"}
    fake = MagicMock()
    fake.publish.return_value = mqtt.MQTTMessageInfo(1)
    monkeypatch.setattr(mod.mqtt, "Client", MagicMock(return_value=fake))
    mock_everest_core.everest_config_path.write_text(yaml.safe_dump(mock_everest_core.everest_config))
    fake.connect.side_effect = lambda *_a: fake.on_connect(fake, None, {}, 0)
    ctrl = _started(mock_everest_core, fake)
    callbacks = {c.args[0]: c.args[1] for c in fake.message_callback_add.call_args_list}

    def accept_configuration(topic, _payload):
        if topic.endswith(("/m2e/patch_car", "/m2e/reset_car", "/m2e/set_behaviors", "/m2e/unplug",
                           "/m2e/force_unlock")):
            ack_topic = topic.split("/m2e/")[0] + "/e2m/command_ack"
            callbacks[ack_topic](None, None, _make_msg(
                ack_topic, {"command": topic.rsplit("/", 1)[1], "status": "Accepted"}))
            if topic.endswith("/m2e/unplug"):
                _report_unplug_at_charger(callbacks)
        elif topic.endswith("/m2e/query_state"):
            state_topic = f"{ctrl.base_e2m}/state"
            callbacks[state_topic](None, None, _make_msg(state_topic, {"state": "Done", "substate": None}))
        elif topic.endswith("/m2e/run_scenario"):
            base = "ext/everest_api/1/ev_driver_sim/world/e2m"
            body = json.loads(_payload)
            callbacks[f"{base}/scenario_event"](None, None, _make_msg(
                f"{base}/scenario_event", {"name": body["name"], "kind": "Started"}))
            callbacks[f"{base}/command_ack"](None, None, _make_msg(
                f"{base}/command_ack", {"command": "run_scenario", "status": "Accepted"}))
        return mqtt.MQTTMessageInfo(1)

    fake.publish.side_effect = accept_configuration
    yield ctrl
    ctrl.stop()


def test_force_unlock_waits_for_acceptance(world_controller):
    world_controller.force_unlock()
    assert _all_publishes(world_controller) == [("ext/everest_api/1/ev_controller/ev_manager/m2e/force_unlock", {})]


def test_force_unlock_raises_on_rejection(world_controller):
    ctrl = world_controller
    callbacks = {c.args[0]: c.args[1] for c in ctrl._fake_client.message_callback_add.call_args_list}
    ack_topic = f"{ctrl.base_e2m}/command_ack"

    def reject(_topic, _payload):
        callbacks[ack_topic](None, None, _make_msg(ack_topic, {
            "command": "force_unlock", "status": "Rejected", "reason": "session still active"}))
        return mqtt.MQTTMessageInfo(1)

    ctrl._fake_client.publish.side_effect = reject
    with pytest.raises(AssertionError, match="session still active"):
        ctrl.force_unlock()


def test_bare_plug_preserves_pending_profile(world_controller):
    world_controller.plug()
    assert _all_publishes(world_controller) == [("ext/everest_api/1/ev_driver_sim/world/m2e/plug", {})]


@pytest.mark.parametrize("helper", ["plug_out", "plug_out_iso"])
def test_plug_out_keeps_the_car_plugged_while_charging_goes_on(world_controller, monkeypatch, helper):
    ctrl = world_controller
    callbacks = {c.args[0]: c.args[1] for c in ctrl._fake_client.message_callback_add.call_args_list}
    topic = f"{ctrl.base_e2m}/state"
    callbacks[topic](None, None, _make_msg(topic, {"state": "Charging", "substate": "Transfer"}))

    def answer_charging(published, _payload):
        if published.endswith("/m2e/query_state"):
            callbacks[topic](None, None, _make_msg(topic, {"state": "Charging", "substate": "Transfer"}))
        return mqtt.MQTTMessageInfo(1)

    ctrl._fake_client.publish.side_effect = answer_charging
    wait_for = EvControllerDriver.wait_for
    monkeypatch.setattr(EvControllerDriver, "wait_for",
                        lambda self, var, pred, timeout=10.0, after=0: wait_for(self, var, pred, 0.05, after))
    with pytest.raises(AssertionError):
        getattr(ctrl, helper)()
    assert "ext/everest_api/1/ev_driver_sim/world/m2e/unplug" not in [t for t, _ in _all_publishes(ctrl)]


@pytest.mark.parametrize("helper", ["plug_out", "plug_out_iso"])
def test_unplug_uses_world_driver(world_controller, helper):
    getattr(world_controller, helper)()
    expected = [("ext/everest_api/1/ev_driver_sim/world/m2e/unplug", {})]
    if helper == "plug_out_iso":
        car = "ext/everest_api/1/ev_controller/ev_manager/m2e"
        expected[:0] = [(f"{car}/stop_session", {}), (f"{car}/query_state", {})]
    assert _all_publishes(world_controller) == expected


@pytest.mark.parametrize("fault", [
    "DiodeFail", "RcdError", "CpErrorE", "inlet_lock_no_feedback",
])
def test_fault_routes_to_world(world_controller, fault):
    world_controller.inject_fault(fault)
    assert _all_publishes(world_controller) == [
        ("ext/everest_api/1/ev_driver_sim/world/m2e/inject_fault", {"type": fault})
    ]


@pytest.mark.parametrize("fault", [None, "DiodeFail", "RcdError", "CpErrorE"])
def test_clear_fault_routes_to_world(world_controller, fault):
    ctrl = world_controller
    if fault is not None:
        ctrl.inject_fault(fault)
    ctrl._fake_client.publish.reset_mock()
    ctrl.clear_fault()
    assert _all_publishes(ctrl) == [
        ("ext/everest_api/1/ev_driver_sim/world/m2e/clear_fault", {}),
    ]


def test_clear_without_tracked_fault_tolerates_rejected_ack(world_controller):
    ctrl = world_controller
    callbacks = {c.args[0]: c.args[1] for c in ctrl._fake_client.message_callback_add.call_args_list}

    def reject(topic, _payload):
        ack_topic = topic.replace("/m2e/clear_fault", "/e2m/command_ack")
        callbacks[ack_topic](None, None, _make_msg(
            ack_topic, {"command": "clear_fault", "status": "Rejected", "reason": "no active fault"}))
        return mqtt.MQTTMessageInfo(1)

    ctrl._fake_client.publish.side_effect = reject
    ctrl.clear_fault()
    assert len(_all_publishes(ctrl)) == 1
    assert ctrl.ev_driver.wait_for_command_ack("clear_fault", "Rejected", timeout=0.1)["reason"] == "no active fault"


def test_world_driver_runs_scenario(world_controller):
    world_controller.ev_driver.run_scenario = MagicMock()
    world_controller.run_scenario("AcIecBasic", timing={"stop_after_ms": 40})
    world_controller.ev_driver.run_scenario.assert_called_once_with(
        "AcIecBasic", timing={"stop_after_ms": 40})
    assert _all_publishes(world_controller) == []


def test_world_driver_view_waits_for_readiness(world_controller):
    _not_ready(world_controller)
    with pytest.raises(SimNotReadyError):
        world_controller.ev_driver


def _not_ready(ctrl):
    ctrl._registry._ready = False
    ctrl._registry._readiness_timeout = 0.05


def test_observers_and_car_views_do_not_wait_for_readiness(world_controller):
    ctrl = world_controller
    _not_ready(ctrl)
    ctrl.add_message_observer("state", lambda *_a: None)
    ctrl.add_command_ack_observer(lambda _ack: None)
    assert ctrl.base_e2m == "ext/everest_api/1/ev_controller/ev_manager/e2m"
    assert ctrl.state_collector.states == []


@pytest.mark.parametrize("method,args", [
    ("run_scenario", ("AcIecBasic",)), ("plug", ()),
    ("inject_fault", ("DiodeFail",)), ("clear_fault", ()),
])
def test_world_commands_wait_for_readiness(world_controller, method, args):
    _not_ready(world_controller)
    with pytest.raises(SimNotReadyError):
        getattr(world_controller, method)(*args)
    world_controller._fake_client.publish.assert_not_called()


def test_state_wait_ignores_old_charging_and_state_not_checks_current():
    collector, _client, callbacks = _build_collector()
    topic = next(t for t in callbacks if t.endswith("/state"))
    send = lambda value: callbacks[topic](None, None, _make_msg(topic, {"state": value, "substate": "Transfer" if value == "Charging" else None}))
    assert collector.wait_for_state_not("Charging", timeout=0) is True
    send("Charging")
    assert collector.wait_for_state("Charging", timeout=0) is True
    assert collector.wait_for_state_not("Charging", timeout=0.02) is False
    send("Unplugged")
    assert collector.wait_for_state("Charging", timeout=0.02) is False
    assert collector.wait_for_state_not("Charging", timeout=0) is True


def test_soc_progress_ignores_pre_call_history():
    collector, _client, callbacks = _build_collector()
    topic = next(t for t in callbacks if t.endswith("/ev_info"))
    for value in (10, 20):
        callbacks[topic](None, None, _make_msg(topic, {"soc_pct": value}))
    assert collector.wait_for_soc_progress(timeout=0.02) is False


def test_state_collector_lists_faults_and_ev_infos():
    collector, _client, callbacks = _build_collector()
    fault_topic = next(t for t in callbacks if t.endswith("/fault"))
    info_topic = next(t for t in callbacks if t.endswith("/ev_info"))
    callbacks[fault_topic](None, None, _make_msg(fault_topic, {"type": "DiodeFail"}))
    callbacks[info_topic](None, None, _make_msg(info_topic, {"soc_pct": 42.0}))
    assert collector.faults == [{"type": "DiodeFail"}]
    assert collector.ev_infos == [{"soc_pct": 42.0}]


def test_message_observers_preserve_state_history(controller):
    seen = []
    controller.add_message_observer("state", lambda _c, _u, msg: seen.append(json.loads(msg.payload)))
    callback, topic = _state_callback(controller)
    callback(None, None, _make_msg(topic, {"state": "Charging", "substate": "Transfer"}))
    assert seen == [{"state": "Charging", "substate": "Transfer"}]
    assert controller.state_collector.states == ["Charging"]


def test_command_ack_observers_preserve_configuration_wait(world_controller):
    ctrl = world_controller
    first, second = [], []
    ctrl.add_command_ack_observer(first.append)
    ctrl.add_command_ack_observer(second.append)
    ctrl.play_charging_curve([{"t_offset_ms": 0, "current_a": 6.0, "three_phases": True}])
    ctrl.plug()
    expected = [{"command": "patch_car", "status": "Accepted"}]
    assert first == second == expected
    assert first[0] is not second[0]
    assert _all_publishes(ctrl)[-1][0].endswith("/m2e/plug")


def test_command_ack_observer_failure_does_not_block_other_observers(world_controller, caplog):
    ctrl = world_controller
    seen = []

    def failing_observer(ack):
        ack["status"] = "Changed"
        raise ValueError("observer failed")

    ctrl.add_command_ack_observer(failing_observer)
    ctrl.add_command_ack_observer(seen.append)
    ctrl.play_charging_curve([{"t_offset_ms": 0, "current_a": 6.0, "three_phases": True}])
    assert seen == [{"command": "patch_car", "status": "Accepted"}]
    assert "observer failed" in caplog.text


@pytest.fixture
def two_car_controller(monkeypatch, mock_everest_core):
    import everest.testing.core_utils.sim_registry as mod

    mock_everest_core.everest_config["active_modules"].update(_car("ev_manager_2", "world_2", 2))
    fake = MagicMock()
    fake.publish.return_value = mqtt.MQTTMessageInfo(1)
    monkeypatch.setattr(mod.mqtt, "Client", MagicMock(return_value=fake))
    mock_everest_core.everest_config_path.write_text(yaml.safe_dump(mock_everest_core.everest_config))
    fake.connect.side_effect = lambda *_a: fake.on_connect(fake, None, {}, 0)
    ctrl = _started(mock_everest_core, fake)
    callbacks = {c.args[0]: c.args[1] for c in fake.message_callback_add.call_args_list}

    def accept_configuration(topic, _payload):
        if topic.endswith(("/m2e/patch_car", "/m2e/reset_car", "/m2e/set_behaviors", "/m2e/unplug")):
            ack_topic = topic.split("/m2e/")[0] + "/e2m/command_ack"
            callbacks[ack_topic](None, None, _make_msg(
                ack_topic, {"command": topic.rsplit("/", 1)[1], "status": "Accepted"}))
            if topic.endswith("/m2e/unplug"):
                _report_unplug_at_charger(callbacks)
        return mqtt.MQTTMessageInfo(1)

    fake.publish.side_effect = accept_configuration
    yield ctrl
    ctrl.stop()


def test_connector_id_selects_the_car(two_car_controller):
    ctrl = two_car_controller
    ctrl.plug_in_dc_iso(connector_id=2, payment_type="eim")
    ctrl.pause_session(connector_id=2)
    ctrl.inject_fault("DiodeFail", connector_id=2)
    ctrl.plug_out(connector_id=2)
    car = "ext/everest_api/1/ev_controller/ev_manager_2/m2e"
    world = "ext/everest_api/1/ev_driver_sim/world_2/m2e"
    assert [t for t, _ in _all_publishes(ctrl)] == [
        f"{car}/reset_car", f"{car}/patch_car", f"{world}/plug", f"{car}/pause_session",
        f"{world}/inject_fault", f"{world}/unplug",
    ]


def test_connector_id_reads_that_cars_state(two_car_controller):
    ctrl = two_car_controller
    callbacks = {c.args[0]: c.args[1] for c in ctrl._fake_client.message_callback_add.call_args_list}
    topic = "ext/everest_api/1/ev_controller/ev_manager_2/e2m/state"
    callbacks[topic](None, None, _make_msg(topic, {"state": "Charging", "substate": "Transfer"}))
    assert ctrl.last_observed_state(connector_id=2) == "Charging"
    assert ctrl.last_observed_state(connector_id=1) is None


def test_unknown_connector_raises(two_car_controller):
    with pytest.raises(NoSimulatorError, match="connector_id=3"):
        two_car_controller.pause_session(connector_id=3)


def test_reset_and_behavior_commands(world_controller):
    world_controller.set_behaviors({"slac_fallback_s": 0})
    world_controller.reset_car()
    car = "ext/everest_api/1/ev_controller/ev_manager/m2e"
    assert _all_publishes(world_controller) == [
        (f"{car}/set_behaviors", {"slac_fallback_s": 0}), (f"{car}/reset_car", {}),
    ]


def test_direct_profile_edits_preserve_initial_soc(world_controller):
    car = "ext/everest_api/1/ev_controller/ev_manager/m2e"
    world_controller.set_soc(42.5)
    patch = {"protocols": ["ISO15118_2"], "services": ["DC"], "payment": ["Contract"]}
    world_controller.patch_car(patch)
    world_controller.plug()
    assert _all_publishes(world_controller) == [
        (f"{car}/patch_car", {"battery": {"initial_soc_pct": 42.5}}),
        (f"{car}/patch_car", patch), ("ext/everest_api/1/ev_driver_sim/world/m2e/plug", {}),
    ]


def test_normal_unplug_waits_for_inlet_feedback(world_controller):
    client = world_controller._fake_client
    topic = "ext/everest_api/1/ev_driver_sim/world/e2m/world_state"
    callback = dict(call.args for call in client.message_callback_add.call_args_list)[topic]

    def report(locked, feedback):
        callback(None, None, _make_msg(topic, {"pilot": "Passed", "inlet_locked": locked, "inlet_lock_state": feedback}))

    report(False, "Locked")
    unplug = threading.Thread(target=world_controller.plug_out)
    unplug.start()
    try:
        unplug.join(0.1)
        assert unplug.is_alive()
        client.publish.assert_not_called()
    finally:
        report(False, "Unlocked")
        unplug.join(1)
    assert not unplug.is_alive()
    assert _last_publish(world_controller) == ("ext/everest_api/1/ev_driver_sim/world/m2e/unplug", {})

@pytest.mark.parametrize("payment", ["contract", "ExternalPayment", "eim"])
def test_d20_helper_normalizes_optional_payment(world_controller, payment):
    world_controller.plug_in_dc_d20(payment_type=payment)
    patch = _all_publishes(world_controller)[1][1]
    assert patch["payment"] == (["Contract"] if payment == "contract" else ["EIM"])


def test_d20_helper_rejects_incomplete_discharge_limits(world_controller):
    with pytest.raises(ValueError, match="discharge_max_current_limit"):
        world_controller.plug_in_dc_d20(bpt={"discharge_target_current": 20})
    assert not _all_publishes(world_controller)


def test_diode_failure_configures_a_three_phase_car(world_controller):
    world_controller.diode_fail()
    car = "ext/everest_api/1/ev_controller/ev_manager/m2e"
    assert _all_publishes(world_controller) == [
        (f"{car}/reset_car", {}),
        (f"{car}/patch_car", {
            "protocols": ["IEC61851"], "services": ["AC"], "payment": ["EIM"],
            "ac": {"max_current_a": 32, "max_charge_power_w": 22080, "charging_current_a": 32, "phases": 3},
        }),
        ("ext/everest_api/1/ev_driver_sim/world/m2e/plug", {}),
    ]


def test_unplug_uses_last_valid_state(world_controller):
    callback, topic = _state_callback(world_controller)
    callback(None, None, _make_msg(topic, {"state": "Charging", "substate": "Transfer"}))
    callback(None, None, _make_msg(topic, {}))
    world_controller.plug_out()
    assert [topic.rsplit("/", 1)[1] for topic, _ in _all_publishes(world_controller)] == [
        "stop_session", "query_state", "unplug",
    ]
