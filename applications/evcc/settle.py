#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest
"""Wait for local MQTT feedback after an evcc charger command. Never send limits."""

import json
import math
import sys
import time

import paho.mqtt.client as mqtt

ROOT = "evcc_bridge/"
PHASES = ("L1", "L2", "L3")
TOPICS = (*PHASES, "requested_current", "enforced_current", "status", "enabled", "health")
TIMEOUT = 8.5


class Feedback:
    def __init__(self, action, target):
        if action == "enable":
            if type(target) is not bool:
                raise ValueError("expected boolean")
        elif action != "current" or type(target) not in (float, int) or not 6 <= target <= 16:
            raise ValueError("expected current in 6..16 A")
        self.action = action
        self.target = target
        self.samples = {}

    def receive(self, name, value, now):
        self.samples[name] = (value, now)

    def ready(self, now):
        # Permit a missing sample during the normal one-second reporting cycle.
        live = {k: v for k, (v, ts) in self.samples.items() if now - ts <= 2.5}
        active = live.get("enabled")
        requested = live.get("requested_current")
        status = live.get("status")
        if live.get("health") != [] or status not in ("A", "B", "C"):
            return False
        if self.action == "enable" and self.target:
            return active is True and requested is not None and requested >= 6
        if self.action == "current":
            # evcc stages the initial setpoint before enabling the charger.
            if active is False and requested == 0 and status in ("A", "B"):
                return True
            if active is not True or requested != self.target:
                return False
            target = self.target
        else:
            if active is not False or requested != 0 or status == "C":
                return False
            target = 0

        # On a reduction require a matching or stricter limit and fresh,
        # unmodified meter samples from all phases after enforcement.
        enforced = live.get("enforced_current")
        if type(enforced) not in (int, float) or not 0 <= enforced <= target + 0.01:
            return False
        applied = self.samples["enforced_current"][1]
        for phase in PHASES:
            amps = live.get(phase)
            if (type(amps) not in (int, float) or not math.isfinite(amps)
                    or self.samples[phase][1] < applied or now - self.samples[phase][1] > 1
                    or abs(amps) > target + 1):
                return False
        return True


def wait(action, target):
    feedback = Feedback(action, target)
    client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2)
    deadline = time.monotonic() + TIMEOUT

    def message(client, userdata, msg):
        if not msg.retain:
            name = msg.topic.removeprefix(ROOT)
            payload = msg.payload.decode()
            try:
                value = payload if name == "status" else json.loads(payload)
            except ValueError:
                value = None
            feedback.receive(name, value, time.monotonic())

    client.on_message = message
    client.connect("127.0.0.1", 1883, keepalive=15)
    try:
        client.subscribe([(ROOT + key, 0) for key in TOPICS])
        while time.monotonic() < deadline:
            if client.loop(timeout=0.1) != mqtt.MQTT_ERR_SUCCESS:
                raise ConnectionError("local broker disconnected")
            if feedback.ready(time.monotonic()):
                return
        values = {k: v for k, (v, _) in feedback.samples.items()}
        raise TimeoutError(f"{action}={target} not confirmed within {TIMEOUT}s, feedback {values}")
    finally:
        client.disconnect()


if __name__ == "__main__":
    try:
        wait(sys.argv[1], json.loads(sys.argv[2]))
    except (ValueError, OSError, TypeError) as err:
        sys.exit(f"EVerest adapter: {err}")
