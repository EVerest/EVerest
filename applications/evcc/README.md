<!-- SPDX-License-Identifier: Apache-2.0 -->
<!-- Copyright Pionix GmbH and Contributors to EVerest -->
# evcc AC charger adapter

Run bridge.py with Python 3 and paho-mqtt 2.1 under a service manager with
automatic restarts. Install `settle.py` at `/usr/libexec/everest-evcc/settle.py`
and make sure `/usr/bin/python3` can import paho-mqtt as the evcc service
user. Adjust the script paths in `evcc.yaml` for other installations.
Run evcc with the supplied configuration. All clients use the same
loopback broker on port 1883. Keep it private. One instance owns one
AC charging point, with three metered phases and a 6 to 16 A operating range.
The default mode is off. Set the site meter and PV meters in the evcc UI.
Do not enable simultaneous writers on the same external limits interface.

Configure these public API modules under active_modules in EVerest.

```yaml
evse_manager_api:
  module: evse_manager_consumer_API
  config_module:
    cfg_communication_check_to_s: 0
  connections:
    evse_manager:
      - module_id: evse_manager
        implementation_id: evse
    evse_bsp:  # optional, for phase count and cable ampacity
      - module_id: yeti_driver
        implementation_id: board_support
evcc_limits_api:
  module: external_energy_limits_consumer_API
  config_module:
    cfg_communication_check_to_s: 0
    cfg_heartbeat_interval_ms: 1000
  connections:
    energy_node:
      - module_id: grid_connection_point
        implementation_id: external_limits
```

The evse_manager_consumer API supplies session_info and powermeter. Idle
sessions are refreshed with session_info/get. The external_energy_limits_consumer
API receives an import current schedule. Each enabled schedule falls back to
0 A after 30 seconds unless refreshed. Loss of meter updates, session state,
limits API heartbeat or evcc/updated stops renewal. A manager restart resets
the EnergyNode to its configured fuse limit until the first schedule arrives.
The adapter is a load controller. Hardware safety limits and authorization
remain the responsibility of the EVSE. Set the site limits accordingly.

Run tests from this directory with python3 -m unittest.

## Command feedback

Each evcc setter sends the MQTT command, then runs `settle.py` once.
The helper only listens to non-retained `evcc_bridge/` updates. It allows
evcc to stage a current before enabling. Enabling waits for an active
request, so a car that pauses charging can stay connected.

For an active current change, the bridge must report the requested value
and an enforced limit at or below it. All three measured currents must be
at most 1 A above the requested current, using samples received after the limit
update and at most one second old. Stopping requires a disabled charger,
zero requested and enforced current, status A or B and at most 1 A on
each phase. This gives the car time to respond without changing the
meter readings. If feedback does not confirm the command within 8.5 s,
the helper reports an error to evcc. The evcc script timeout is 11 s.

## MQTT diagnostics

The supplied evcc configuration accepts fractional amperes via
`maxcurrentmillis` and reads three phase voltages. The charger status
remains A/B/C or ErrNotAvailable. Other clients can subscribe to these
additional read-only topics under `evcc_bridge/`.

| Suffix | Payload |
| --- | --- |
| `state` | Full EVerest state, including ChargingPausedEV and ChargingPausedEVSE |
| `session_event` | Event name only, without transaction or authorization details |
| `protocol` | Selected charging protocol or Unknown |
| `session_duration_s`, `session_energy_kwh` | Elapsed seconds and imported kWh in this session |
| `requested_current` | Import current requested by the adapter in A, zero while disabled |
| `enforced_current` | EVSE root-side AC current limit in A, or null if absent |
| `voltage/L1`, `voltage/L2`, `voltage/L3` | Phase voltages in V |
| `phase_seq_error` | Phase sequence flag reported by the meter |
| `available_phases` | Available AC phase count reported by the board |
| `cable_ampacity` | Proximity pilot enum, e.g. A_32 or A_63_3ph_70_1ph |
| `health` | JSON array of timeout or state faults, empty when healthy |
| `online` | True when ready for control, false on faults or disconnect |

Topics are non-retained. Treat missing data as unknown. Check the
one-second online heartbeat for freshness. Session events are transient.
The board and meter fields depend on hardware support. Cable ampacity
applies to sockets. Diagnostic values never authorize charging or raise
the configured current limit.
