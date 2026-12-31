# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest
import json
import unittest
from datetime import datetime
from unittest.mock import Mock, patch

import bridge as b


class ChargerTest(unittest.TestCase):
    def setUp(self):
        self.out = {}
        self.charger = b.Bridge(Mock(publish=self.out.__setitem__))
        self.receive = self.charger.receive
        self.receive(b.HEARTBEAT, 1, 0)
        self.receive(b.SESSION, {"state": "ChargingPausedEVSE"}, 0)
        self.receive(b.METER, {"power_W": {"total": 5400}, "energy_Wh_import": {"total": 2150},
                               "current_A": {"L1": 8, "L2": 7, "L3": 8}}, 0)
        with patch("time.time", return_value=100):
            self.receive(b.ALIVE, 100, 0)
        self.receive(b.CURRENT, 8, 0)
        self.receive(b.ENABLE, True, 0)
        self.charger.tick(0)

    def limits(self):
        entries = json.loads(self.out[b.SET_LIMIT])["schedule_import"]
        return [e["limits_to_leaves"]["ac_max_current_A"]["value"] for e in entries]

    def test_limit_with_expiry(self):
        self.assertEqual(self.limits(), [8, 0])
        entries = json.loads(self.out[b.SET_LIMIT])["schedule_import"]
        start, stop = [datetime.fromisoformat(e["timestamp"].replace("Z", "+00:00")) for e in entries]
        self.assertEqual((stop - start).total_seconds(), 30)
        self.receive(b.ENABLE, False, 1)
        self.charger.tick(1)
        self.assertEqual(self.limits(), [0])

    def test_meter_and_session(self):
        self.assertEqual(self.out[b.ROOT + "power"], "5400")
        self.assertEqual(self.out[b.ROOT + "energy"], "2.15")
        self.assertEqual(self.out[b.ROOT + "L2"], "7")
        for state, status in (("ChargingPausedEV", "B"), ("Charging", "C"), ("Unplugged", "A")):
            self.receive(b.SESSION, {"state": state}, 1)
            self.charger.tick(1)
            self.assertEqual(self.out[b.ROOT + "status"], status)
        self.assertEqual(self.limits(), [0])

    def test_stale_data(self):
        self.charger.tick(13)
        self.assertEqual(self.limits(), [0])
        self.assertEqual(self.out[b.ROOT + "status"], "ErrNotAvailable")
        self.assertIn(b.EVSE + "m2e/session_info/get", self.out)

    def test_evcc_timeout(self):
        self.charger.last_evcc = -40
        self.charger.tick(1)
        self.assertEqual(self.limits(), [0])

    def test_recovering_limits_api_starts_at_zero(self):
        self.receive(b.HEARTBEAT, 1, 15)
        self.assertEqual(self.limits(), [0])
        self.assertFalse(self.charger.enabled)

    def test_bad_commands(self):
        for topic, value in ((b.CURRENT, 5), (b.CURRENT, 17), (b.CURRENT, float("nan")), (b.ENABLE, "true")):
            with self.assertRaises(ValueError):
                self.receive(topic, value, 1)

    def test_fractional_current(self):
        self.receive(b.CURRENT, 8.375, 1)
        self.charger.tick(1)
        self.assertEqual(self.limits(), [8.375, 0])
        self.assertEqual(self.out[b.ROOT + "requested_current"], "8.375")
        self.receive(b.ENFORCED, {"limits_root_side": {"ac_max_current_A": {"value": 7.5}}}, 2)
        self.assertEqual(self.out[b.ROOT + "enforced_current"], "7.5")
        self.receive(b.ENFORCED, {"limits_root_side": {}}, 3)
        self.assertEqual(self.out[b.ROOT + "enforced_current"], "null")
        self.assertEqual(self.limits(), [8.375, 0])

    def test_session_details(self):
        for state in ("ChargingPausedEV", "ChargingPausedEVSE"):
            self.receive(b.REPLY, {"state": state, "selected_protocol": "IEC61851",
                                   "charged_energy_wh": 1725, "session_duration_s": 87}, 1)
            self.charger.tick(1)
            self.assertEqual(self.out[b.ROOT + "state"], state)
            self.assertEqual(self.out[b.ROOT + "status"], "B")
        self.assertEqual(self.out[b.ROOT + "protocol"], "IEC61851")
        self.assertEqual(self.out[b.ROOT + "session_energy_kwh"], "1.725")
        self.assertEqual(self.out[b.ROOT + "session_duration_s"], "87")
        self.receive(b.EVENT, {"event": "Authorized", "id_tag": "secret"}, 2)
        self.assertEqual(self.out[b.ROOT + "session_event"], "Authorized")
        self.assertNotIn("secret", str(self.out))

    def test_optional_meter_fields(self):
        reading = {"current_A": {"L1": 8, "L2": 7, "L3": 8}, "power_W": {"total": 5300},
                   "energy_Wh_import": {"total": 30}, "phase_seq_error": False,
                   "voltage_V": {"L1": 231.5, "L2": 230.5}}
        self.receive(b.METER, reading, 1)
        self.assertEqual(self.out[b.ROOT + "voltage/L1"], "231.5")
        self.assertNotIn(b.ROOT + "voltage/L3", self.out)
        self.assertEqual(self.out[b.ROOT + "phase_seq_error"], "false")
        reading["voltage_V"] = {"L3": "bad"}
        with self.assertLogs(level="WARNING"):
            self.receive(b.METER, reading, 2)
        self.charger.tick(2)
        self.assertEqual(self.limits(), [8, 0])

    def test_optional_board_support(self):
        for topic in (b.CABLE, b.PHASES):
            request = topic.replace("e2m/", "m2e/") + "/get"
            self.assertEqual(json.loads(self.out[request])["headers"]["replyTo"], topic + "/evcc")
        self.receive(b.CABLE + "/evcc", None, 1)
        self.assertNotIn(b.ROOT + "cable_ampacity", self.out)
        self.receive(b.CABLE, {"ampacity": "A_32"}, 1)
        self.receive(b.PHASES + "/evcc", 3, 1)
        self.assertEqual(self.out[b.ROOT + "cable_ampacity"], "A_32")
        self.assertEqual(self.out[b.ROOT + "available_phases"], "3")

    def test_health(self):
        self.assertEqual(self.out[b.ROOT + "health"], "[]")
        self.assertEqual(self.out[b.ROOT + "online"], "true")
        self.charger.tick(13)
        self.assertEqual(self.out[b.ROOT + "online"], "false")
        self.assertEqual(self.out[b.ROOT + "requested_current"], "0")
        self.assertEqual(json.loads(self.out[b.ROOT + "health"]),
                         ["meter_timeout", "session_timeout", "limits_timeout"])
        self.receive(b.SESSION, {"state": "AuthTimeout"}, 14)
        self.charger.tick(14)
        self.assertEqual(self.out[b.ROOT + "state"], "AuthTimeout")
        self.assertIn("state_unavailable", json.loads(self.out[b.ROOT + "health"]))
