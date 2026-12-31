#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest
"""Single AC charger for evcc using the public EVerest MQTT API v1."""

import json
import logging
import math
import signal
import time
from datetime import datetime, timedelta, timezone

import paho.mqtt.client as mqtt

EVSE = "everest_api/1/evse_manager_consumer/evse_manager_api/"
LIMITS = "everest_api/1/external_energy_limits_consumer/evcc_limits_api/"
SESSION = EVSE + "e2m/session_info"
REPLY = SESSION + "/evcc"
METER = EVSE + "e2m/powermeter"
EVENT = EVSE + "e2m/session_event"
ENFORCED = EVSE + "e2m/enforced_limits"
PHASES = EVSE + "e2m/ac_nr_of_phases_available"
CABLE = EVSE + "e2m/ac_pp_ampacity"
DIAGNOSTICS = (EVENT, ENFORCED, PHASES, CABLE, PHASES + "/evcc", CABLE + "/evcc")
HEARTBEAT = LIMITS + "e2m/heartbeat"
SET_LIMIT = LIMITS + "m2e/set_external_limits"
ROOT = "evcc_bridge/"
ENABLE = ROOT + "set/enable"
CURRENT = ROOT + "set/current"
ALIVE = "evcc/updated"
ONLINE = ROOT + "online"
STATUS = {
    "Unplugged": "A", "Preparing": "B", "AuthRequired": "B",
    "ChargingPausedEV": "B", "ChargingPausedEVSE": "B", "Charging": "C",
    "Finished": "B", "FinishedEV": "B", "FinishedEVSE": "B",
}


def schedule(amps, now):
    def entry(at, value):
        return {
            "timestamp": at.isoformat(timespec="seconds").replace("+00:00", "Z"),
            "limits_to_root": {},
            "limits_to_leaves": {"ac_max_current_A": {"value": value, "source": "evcc"}},
        }

    imports = [entry(now, amps)]
    if amps:
        imports.append(entry(now + timedelta(seconds=30), 0))
    return {"schedule_import": imports, "schedule_export": [], "schedule_setpoints": []}


def number(value):
    if type(value) not in (int, float) or not math.isfinite(value):
        raise ValueError("expected finite number")
    return value


class Bridge:
    def __init__(self, client):
        self.client = client
        self.enabled = False
        self.current = 6
        self.status = None
        self.last_meter = self.last_session = self.last_api = self.last_evcc = -math.inf
        self.last_request = self.last_limit = -math.inf
        self.sent = None

    def request(self, topic):
        name = topic.removeprefix(EVSE + "e2m/")
        self.client.publish(EVSE + "m2e/" + name + "/get", json.dumps({"headers": {"replyTo": topic + "/evcc"}}))

    def publish(self, name, value):
        self.client.publish(ROOT + name, value if isinstance(value, str) else json.dumps(value))

    def diagnostic(self, topic, data):
        # Forward selected fields only. Session events can contain authorization data.
        if data is None:
            return
        if topic == EVENT and isinstance(data.get("event"), str):
            self.publish("session_event", data["event"])
        elif topic == ENFORCED:
            limit = data["limits_root_side"].get("ac_max_current_A")
            self.publish("enforced_current", number(limit["value"]) if limit is not None else None)
        elif topic in (PHASES, PHASES + "/evcc"):
            self.publish("available_phases", number(data))
        elif topic in (CABLE, CABLE + "/evcc"):
            if isinstance(data.get("ampacity"), str):
                self.publish("cable_ampacity", data["ampacity"])
        elif topic in (SESSION, REPLY):
            self.publish("state", data["state"])
            self.publish("protocol", data.get("selected_protocol", "Unknown"))
            if "charged_energy_wh" in data:
                self.publish("session_energy_kwh", number(data["charged_energy_wh"]) / 1000)
            if "session_duration_s" in data:
                self.publish("session_duration_s", number(data["session_duration_s"]))
        elif topic == METER:
            if isinstance(data.get("phase_seq_error"), bool):
                self.publish("phase_seq_error", data["phase_seq_error"])
            for phase in ("L1", "L2", "L3"):
                volts = data.get("voltage_V", {}).get(phase)
                if volts is not None:
                    self.publish("voltage/" + phase, number(volts))

    def receive(self, topic, data, now):
        if topic == ALIVE:
            if abs(time.time() - number(data)) < 35:
                self.last_evcc = now
        elif topic == HEARTBEAT:
            number(data)
            if now - self.last_api >= 10:
                self.enabled = False
                self.sent = None
                self.limit(0, now)
                self.request(PHASES)
                self.request(CABLE)
            self.last_api = now
        elif topic == ENABLE:
            if type(data) is not bool:
                raise ValueError("expected boolean")
            self.enabled = data and self.current >= 6
        elif topic == CURRENT:
            if not 6 <= number(data) <= 16:
                raise ValueError("current outside 6..16 A")
            self.current = data
        elif topic in (SESSION, REPLY) and data is not None:
            state = data["state"]
            self.status = STATUS.get(state)
            if self.status == "A":
                self.enabled = False
            self.last_session = now
        elif topic == METER:
            power = number(data["power_W"]["total"])
            energy = number(data["energy_Wh_import"]["total"])
            currents = {phase: number(data["current_A"][phase]) for phase in ("L1", "L2", "L3")}
            self.client.publish(ROOT + "power", str(power))
            self.client.publish(ROOT + "energy", str(energy / 1000))
            for phase, amps in currents.items():
                self.client.publish(ROOT + phase, str(amps))
            self.last_meter = now

        # Missing or malformed optional telemetry must not affect current control.
        if topic in DIAGNOSTICS or topic in (SESSION, REPLY, METER):
            try:
                self.diagnostic(topic, data)
            except (ValueError, KeyError, TypeError, AttributeError, OverflowError) as error:
                logging.warning("Invalid diagnostic on %s: %s", topic, error)

    def limit(self, amps, now):
        if amps != self.sent or now - self.last_limit >= 5:
            self.client.publish(SET_LIMIT, json.dumps(schedule(amps, datetime.now(timezone.utc))))
            self.sent, self.last_limit = amps, now

    def tick(self, now):
        # Idle EVSEs publish session_info only on a change. Request the latched value.
        if now - self.last_session >= 4 and now - self.last_request >= 3:
            self.request(SESSION)
            self.last_request = now
        faults = []
        if now - self.last_meter >= 10:
            faults.append("meter_timeout")
        if now - self.last_session >= 12:
            faults.append("session_timeout")
        if now - self.last_api >= 10:
            faults.append("limits_timeout")
        if self.status is None:
            faults.append("state_unavailable")
        # evcc must be able to read charger status before its first update.
        self.publish("status", "ErrNotAvailable" if faults else self.status)
        if now - self.last_evcc >= 35:
            faults.append("evcc_timeout")
        if faults:
            self.enabled = False
        amps = self.current if self.enabled and self.status in ("B", "C") else 0
        self.limit(amps, now)
        self.publish("requested_current", amps)
        self.publish("enabled", self.enabled)
        self.publish("health", faults)
        self.publish("online", not faults)


def main():
    client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2)
    client.will_set(ONLINE, "false")
    bridge = Bridge(client)

    def connected(client, userdata, flags, reason, properties):
        if reason.is_failure:
            raise ConnectionError(str(reason))
        client.subscribe([(t, 0) for t in (SESSION, REPLY, METER, HEARTBEAT, ENABLE, CURRENT, ALIVE, *DIAGNOSTICS)])
        bridge.tick(time.monotonic())

    def message(client, userdata, msg):
        if msg.retain:
            return
        try:
            bridge.receive(msg.topic, json.loads(msg.payload), time.monotonic())
        except (ValueError, KeyError, TypeError, OverflowError) as error:
            logging.warning("Rejected %s: %s", msg.topic, error)
            bridge.enabled = False
            if msg.topic == CURRENT:
                bridge.current = 0
        if msg.topic in (ENABLE, CURRENT):
            bridge.tick(time.monotonic())

    client.on_connect = connected
    client.on_message = message
    client.connect("127.0.0.1", 1883, keepalive=15)
    running = True

    def stop(*_):
        nonlocal running
        running = False

    signal.signal(signal.SIGTERM, stop)
    signal.signal(signal.SIGINT, stop)
    next_tick = 0
    try:
        while running:
            if client.loop(timeout=0.5) != mqtt.MQTT_ERR_SUCCESS:
                raise ConnectionError("MQTT disconnected")
            now = time.monotonic()
            if client.is_connected() and now >= next_tick:
                bridge.tick(now)
                next_tick = now + 1
    finally:
        if client.is_connected():
            bridge.limit(0, time.monotonic())
            bridge.publish("online", False)
            client.disconnect()


if __name__ == "__main__":
    main()
