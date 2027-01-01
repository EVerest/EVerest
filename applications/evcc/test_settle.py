# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest
import unittest
from unittest.mock import patch

from settle import Feedback, wait


class FeedbackTest(unittest.TestCase):
    def feed(self, feedback, now=1, **changes):
        values = dict(enabled=True, status="C", health=[], requested_current=6,
                      enforced_current=6, L1=6, L2=6, L3=6)
        values.update(changes)
        for key, value in values.items():
            feedback.receive(key, value, now)
        return feedback.ready(now)

    def test_stage_then_enable(self):
        current = Feedback("current", 10.5)
        self.assertTrue(self.feed(current, enabled=False, requested_current=0, status="B"))
        enable = Feedback("enable", True)
        self.assertFalse(self.feed(enable, enabled=False, requested_current=0, status="B"))
        self.assertTrue(self.feed(enable, requested_current=10.5, status="B"))

    def test_fractional_request_and_stricter_limit(self):
        current = Feedback("current", 8.375)
        self.assertFalse(self.feed(current, requested_current=8))
        self.assertTrue(self.feed(current, requested_current=8.375))

    def test_reduction_waits_for_enforcement_and_all_phases(self):
        current = Feedback("current", 6)
        self.assertFalse(self.feed(current, enforced_current=16))
        current.receive("enforced_current", 6, 1.1)
        self.assertFalse(current.ready(1.1))
        for phase in ("L1", "L2"):
            current.receive(phase, 6, 1.2)
        self.assertFalse(current.ready(1.2))
        current.receive("L3", 15.9, 1.3)
        self.assertFalse(current.ready(1.3))
        self.assertTrue(self.feed(current, now=7.6, L3=6.9))

    def test_stop_waits_for_status_limit_and_meter(self):
        stop = Feedback("enable", False)
        off = dict(enabled=False, requested_current=0, status="B", enforced_current=0,
                   L1=0, L2=0.02, L3=0)
        for change in (dict(status="C"), dict(enforced_current=6), dict(L2=6)):
            self.assertFalse(self.feed(stop, **{**off, **change}))
        self.assertTrue(self.feed(stop, **off))

    def test_stale_faulty_or_invalid_feedback(self):
        current = Feedback("current", 6)
        self.assertTrue(self.feed(current))
        self.assertFalse(current.ready(2.1))
        for change in (dict(health=["meter_timeout"]), dict(status="ErrNotAvailable"),
                       dict(enforced_current=None), dict(L1=None), dict(L2=float("nan")), dict(L3=-8)):
            self.assertFalse(self.feed(current, **change))

    def test_timeout_disconnects_without_publishing(self):
        with patch("settle.mqtt.Client") as client, patch("settle.time.monotonic", side_effect=[0, 9]):
            with self.assertRaisesRegex(TimeoutError, "not confirmed"):
                wait("current", 6)
            client.return_value.disconnect.assert_called_once()
            client.return_value.publish.assert_not_called()
