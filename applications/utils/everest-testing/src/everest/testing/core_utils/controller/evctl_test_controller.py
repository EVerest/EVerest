# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest
"""Typed-API MQTT test controller for the EvController module.

EvControllerTestController is EverestTestController plus the commands only
EvController has. It publishes them on the EvController's `m2e/*` topics
and consumes `e2m/*` state/fault/command_ack events back from the
module. It targets the topic layout:

    {prefix}everest_api/1/ev_controller/{module_id}/{m2e|e2m}/{suffix}

where `{prefix}` is the per-run external MQTT prefix exposed by
EverestCore and `{module_id}` is the EvController module id placed on the
helper's `connector_id` by the config wiring (see SimRegistry).
"""

from __future__ import annotations

import json
import time
from typing import Any, Callable, Dict, List, Optional, Union

from everest.testing.core_utils.controller.everest_test_controller import (
    EverestTestController,
    _iso_profile,
)


DEFAULT_BPT: Dict[str, float] = {
    "discharge_max_current_limit": 50.0,
    "discharge_max_power_limit": 11000.0,
    "discharge_target_current": 30.0,
    "discharge_minimal_soc": 20.0,
}


class StateCollector:
    """Boolean state and SoC waits over the registry driver's payload history."""

    def __init__(self, driver):
        self._driver = driver

    @staticmethod
    def state_names(report):
        if not isinstance(report, dict) or not isinstance(report.get("state"), str):
            return []
        names = [report["state"]]
        substate = report.get("substate")
        if isinstance(substate, str) and (
            report["state"] == "Faulted" or (report["state"] == "Charging" and substate != "Transfer")
        ):
            names.append(substate)
        return names

    @property
    def state_reports(self) -> List[Dict[str, Any]]:
        return self._driver.state_reports

    @property
    def states(self) -> List[str]:
        return [name for report in self.state_reports for name in self.state_names(report)]

    @property
    def faults(self) -> List[Dict[str, Any]]:
        return [f for f in self._driver.payloads("fault") if isinstance(f, dict)]

    @property
    def ev_infos(self) -> List[Dict[str, Any]]:
        return [i for i in self._driver.payloads("ev_info") if isinstance(i, dict)]

    def wait_for_state(self, target: str, timeout: float = 30.0) -> bool:
        after = self._driver.payload_count("state")
        states = self.states
        if states and states[-1] == target:
            return True
        try:
            self._driver.wait_for("state", lambda s: self.state_names(s)[-1:] == [target], timeout, after=after)
            return True
        except AssertionError:
            return False

    def wait_for_state_not(self, target: str, timeout: float = 30.0) -> bool:
        deadline = time.monotonic() + timeout
        while True:
            states = self.states
            if not states or states[-1] != target:
                return True
            if time.monotonic() >= deadline:
                return False
            time.sleep(0.01)

    def wait_for_soc_progress(self, min_increase: float = 0.01, timeout: float = 30.0) -> bool:
        after = self._driver.payload_count("ev_info")
        baseline = None

        def progressed(info):
            nonlocal baseline
            soc = info.get("soc_pct") if isinstance(info, dict) else None
            if isinstance(soc, (int, float)):
                if baseline is None:
                    baseline = float(soc)
                elif soc >= baseline + min_increase:
                    return True
            return False

        try:
            self._driver.wait_for("ev_info", progressed, timeout, after=after)
            return True
        except AssertionError:
            return False


class EvControllerTestController(EverestTestController):
    """EverestTestController plus EvController's typed `m2e/*` API.

    The lifecycle and the legacy helpers (plug_in, plug_in_dc_iso,
    plug_out_iso, diode_fail, ...) are EverestTestController's. Each helper
    here drives the car whose `connector_id` it is given; the public
    `state_collector`, `ev_driver` and `base_e2m` belong to connector 1's car.
    """

    @property
    def state_collector(self) -> StateCollector:
        return StateCollector(self._car(1))

    @property
    def ev_driver(self):
        return self._ev_drv(1).world_driver

    @property
    def base_e2m(self) -> str:
        return self._car(1).base_e2m

    def plug_in_dc_d20(
        self,
        connector_id: int = 1,
        payment_type: Optional[str] = None,
        bpt: Union[None, bool, Dict[str, float]] = None,
        mcs: bool = False,
    ) -> None:
        """Configure a DC ISO 15118-20 session, then plug in.

        Payment defaults to EIM. Select MCS with `mcs=True`. For BPT, pass
        True to use DEFAULT_BPT or a dict with its four discharge limits.
        The helper maps these limits to the pending car's DC and battery fields.
        """
        service = "MCS" if mcs else "DC"
        limits = DEFAULT_BPT if bpt is True else bpt
        if isinstance(limits, dict):
            service += "_BPT"
        patch = _iso_profile("ISO15118_20", service, payment_type or "EIM")
        if mcs:
            patch["inlet"] = "MCS"
        if isinstance(limits, dict):
            try:
                patch["dc"] = {
                    "max_discharge_current_a": limits["discharge_max_current_limit"],
                    "max_discharge_power_w": limits["discharge_max_power_limit"],
                    "discharge_target_current_a": limits["discharge_target_current"],
                }
                patch["battery"] = {"discharge_min_soc_pct": limits["discharge_minimal_soc"]}
            except KeyError as exc:
                raise ValueError(f"missing BPT limit {exc}") from exc
        self._configure_and_plug(connector_id, patch)

    def plug(self, connector_id: int = 1) -> None:
        """Plug in with the pending car, including any curve set by play_charging_curve."""
        self._world_drv(connector_id).plug()

    def stop_session(self, connector_id: int = 1, abort: bool = False) -> None:
        """Request a clean stop, or an ISO session abort with `abort=True`.

        This helper returns after publishing the request.
        """
        self._ev_drv(connector_id).stop_session({'abort': True} if abort else {})

    def set_present_values(
        self,
        present_voltage: float | None = None,
        present_active_power: float | None = None,
        connector_id: int = 1,
    ) -> None:
        """Override the present values the EV reports over ISO 15118.

        None preserves that field's current override. Fields without an
        override use the controller's present values. Voltage is reported for DC.
        A voltage of 60 V or more holds the inlet locked; a lower one never
        releases it.
        """
        payload: dict[str, float] = {}
        if present_voltage is not None:
            payload["present_voltage"] = present_voltage
        if present_active_power is not None:
            payload["present_active_power"] = present_active_power
        self._ev_drv(connector_id).set_present_values(payload)

    def inject_fault(self, fault_type: str, connector_id: int = 1) -> None:
        """Inject a world fault through EvDriverSim at once."""
        self._world_drv(connector_id).inject_fault(fault_type)

    def clear_fault(self, connector_id: int = 1) -> None:
        """Clear world faults through EvDriverSim."""
        self._world_drv(connector_id).clear_fault()

    def run_scenario(
        self,
        name: str,
        connector_id: int = 1,
        timing: Optional[Dict[str, int]] = None,
    ) -> None:
        """Start a named scenario and wait for its Started event.

        Supply positive millisecond offsets only for steps in the preset:
        `pause_at_ms`, `resume_at_ms`, `stop_after_ms`, `fault_at_ms` or
        `clear_fault_at_ms`. Offsets must preserve the preset's step order.
        Omitted offsets use the preset's timings.
        """
        self._world_drv(connector_id).run_scenario(name, timing=timing)

    def query_state(self, connector_id: int = 1, timeout: float = 5.0) -> Optional[str]:
        car = self._ev_drv(connector_id)
        after = car.payload_count("state")
        car.query_state()
        try:
            report = car.wait_for("state", StateCollector.state_names, timeout, after=after)
            return StateCollector.state_names(report)[-1]
        except AssertionError:
            return None

    def last_observed_state(self, connector_id: int = 1) -> Optional[str]:
        states = StateCollector(self._car(connector_id)).states
        return states[-1] if states else None

    def set_soc(self, soc_pct: float, connector_id: int = 1) -> None:
        """Patch the next car's initial SoC in percent. Reported external SoC takes precedence."""
        self._ev_drv(connector_id).set_soc(soc_pct)

    def set_charging_current(
        self,
        current_a: float,
        three_phases: bool,
        ramp_ms: Optional[int] = None,
        connector_id: int = 1,
    ) -> None:
        """Request a current during basic AC or ISO 15118-2 AC transfer.

        A positive `ramp_ms` ramps from the current setpoint over that many
        milliseconds. Zero or None requests a step.
        """
        self._ev_drv(connector_id).set_charging_current(current_a, three_phases, ramp_ms)

    def ramp_to_current(
        self,
        target_a: float,
        three_phases: bool,
        duration_s: float,
        connector_id: int = 1,
    ) -> None:
        """Request a basic AC or ISO 15118-2 AC current ramp over `duration_s` seconds."""
        self.set_charging_current(
            target_a,
            three_phases,
            ramp_ms=int(duration_s * 1000),
            connector_id=connector_id,
        )

    def play_charging_curve(
        self,
        points: List[Dict[str, Any]],
        loop: bool = False,
        mode: str = "DcIso2",
        connector_id: int = 1,
    ) -> None:
        """Patch the next car's protocol, service, EIM payment and timed current curve.

        During DC transfer, each point sets the ISO charge-current request. Basic AC
        and ISO 15118-2 AC apply the curve to the board current. ISO 15118-20
        AC follows the EVSE setpoint.
        """
        protocol, service = {
            "DcIso2": ("ISO15118_2", "DC"), "DcIsoD20": ("ISO15118_20", "DC"),
            "AcIec": ("IEC61851", "AC"), "AcIso2": ("ISO15118_2", "AC"),
            "AcIsoD20": ("ISO15118_20", "AC"), "AcIsoD20DerIec": ("ISO15118_20", "AC_DER_IEC"),
            "AcIsoD20DerSae": ("ISO15118_20", "AC_DER_SAE"),
        }[mode]
        self.patch_car({"protocols": [protocol], "services": [service], "payment": ["EIM"],
                        "session": {"curve": {"points": list(points), "loop": loop}}}, connector_id)

    def patch_car(self, payload: Dict[str, Any], connector_id: int = 1) -> None:
        """Apply an RFC 7386 merge patch to the car for the next physical plug."""
        self._ev_drv(connector_id).patch_car(payload)

    def reset_car(self, connector_id: int = 1) -> None:
        """Restore the installation profile for the next physical plug."""
        self._ev_drv(connector_id).reset_car()

    def force_unlock(self, connector_id: int = 1) -> None:
        """Free the inlet after the session is over when no more readings arrive.

        Skips only the wait for a fresh DC inlet sample below 60 V and the AC PowerOff
        confirmation, so it departs from IEC 61851-23 6.3.1.103 when no sample confirms
        the inlet is below 60 V. Raises when the car rejects it: no inlet actuator, a
        session still active, power on, or an inlet sample at 60 V or more.
        """
        self._ev_drv(connector_id).force_unlock()

    def set_behaviors(self, patch: Dict[str, Any], connector_id: int = 1) -> None:
        """Patch active behaviors for the next hook visit, or pending behaviors before plug-in."""
        self._ev_drv(connector_id).set_behaviors(patch)

    def add_command_ack_observer(self, observer: Callable[[Dict[str, Any]], None]) -> None:
        """Observe decoded car acknowledgments after they are recorded for command waits.

        Observers run on the MQTT thread and must not block. Each receives its own
        decoded copy. Observer exceptions are logged; remaining observers still run.
        """
        def on_message(_client, _userdata, msg):
            try:
                ack = json.loads(msg.payload)
            except ValueError:
                return
            if isinstance(ack, dict):
                observer(ack)

        self._car(1).add_message_observer("command_ack", on_message)

    def add_message_observer(self, var: str, observer: Callable[..., None]) -> None:
        """Observe a car e2m variable without replacing driver callbacks."""
        self._car(1).add_message_observer(var, observer)
