ISO 15118 library suite
=======================

This C++ library implements ISO 15118-20, ISO 15118-2 and DIN SPEC 70121.
Evse15118D20 uses the SECC implementation. EvController and Ev15118 use the
EVCC implementation, built with `ISO15118_BUILD_EV_SIDE=ON`.

ISO 15118-20 Support
--------------------

The following table shows the current support for the listed EVSE ISO15118-20 features.

| Feature                            | Supported          |
|------------------------------------|--------------------|
| TCP, TLS 1.2 & 1.3                 | :heavy_check_mark: |
| DC, DC_BPT                         | :heavy_check_mark: |
| AC, AC_BPT                         | :heavy_check_mark: |
| MCS (Amd.)                         | :heavy_check_mark: |
| AC DER IEC (Amd., Annex L)         | :heavy_check_mark: |
| AC DER SAE (Amd., Annex M)         | :heavy_check_mark: |
| WPT                                |                    |
| ACDP                               |                    |
| ExternalPayment                    | :heavy_check_mark: |
| Plug&Charge                        | :heavy_check_mark: |
| CertificateInstallation            | :heavy_check_mark: |
| Scheduled Mode                     | :heavy_check_mark: |
| Dynamic Mode (+ MobilityNeedsMode) | :heavy_check_mark: |
| Private Env                        |                    |
| Pause/Resume                       | :heavy_check_mark: (dynamic mode) |
| Standby                            |                    |
| Schedule Renegotation              |                    |
| Smart Charging                     |                    |
| Multiplex messages                 |                    |
| Internet Service                   |                    |
| Parking Status Service             |                    |

EV session termination
----------------------

In DIN SPEC 70121, ISO 15118-2 and ISO 15118-20, the EV feedback callback
`session_stop_acknowledged` reports an explicit charger end. It fires on
SessionStopRes with any response code or another expected response with a
FAILED code, after the EV verifies the session ID. The EV still reports a
failed response as a protocol failure. A timeout or transport loss alone
leaves the callback silent. EvController also checks power withdrawal and
a fresh inlet voltage below 60 V in magnitude before releasing a DC inlet.

Before PowerDeliveryReq(Start), the ISO 15118-2 SECC takes only the next
request in sequence ([V2G2-538]). An ISO 15118-2 EV stop or pause, a charger
stop in ChargeParameterDiscovery or CableCheck, or no usable charge service or
payment option ends the session without SessionStopReq, and the connection
closes ([V2G2-728], [V2G2-025]). A pause still ends the session paused. Where
the spec offers a message exit, the EV takes it instead: after PreChargeRes
([V2G2-587]) and after a Finished AC ChargeParameterDiscoveryRes ([V2G2-573])
it sends PowerDeliveryReq(Stop) and then SessionStopReq. DIN SPEC 70121 sends
SessionStopReq on these paths ([V2G-DC-648]). For DC, the charger stops with
EVSENotification StopCharging, EVSE_Shutdown or EVSE_EmergencyShutdown.

A live EV controller accepts an inlet lock diagnostic through
`Controller::set_connector_lock_fault`. DIN and ISO 15118-2 DC requests that
carry DC_EVStatus report `FAILED_ChargerConnectorLockFault`. ISO 15118-20
carries the diagnostic code and explanation in SessionStopReq.
`Controller::emergency_shutdown` reports an EV emergency shutdown, the EV's
change from CP C or D to B (IEC 61851-23 CC.3.4.3), and stops the session.
On DIN and ISO 15118-2 DC, a CurrentDemandReq not yet sent becomes
PowerDeliveryReq(Stop) with EVReady false (IEC 61851-23 Table CC.13
t401-t405), and the EV skips welding detection ([V2G2-619], [V2G-DC-428]).
ISO 15118-20 stops as on `request_stop`.

With `EvSessionParams::test_lock_fault_in_cable_check`, a DIN or ISO 15118-2
DC EV stop before or during CableCheck waits while that fault is latched: the
EV walks to CableCheck and sends CableCheckReq with EVReady false and the code
at any CP state, against [V2G2-912], instead of going straight to
SessionStopReq (DIN) or closing (ISO 15118-2), neither of which carries
DC_EVStatus. The hold ends when a CableCheckRes answers a request that carried
the fault, or on any Finished answer. The EV then sends SessionStopReq (DIN)
or closes (ISO 15118-2). An Ongoing answer to a request sent before the fault
gets another CableCheckReq with the fault. On DIN, an Ongoing answer after the
hold ends also sends the fault again. An EVSE stop wins over the hold. On DIN,
EVSE_Shutdown, EVSE_EmergencyShutdown or EVSENotification StopCharging in any
CableCheckRes leads to SessionStopReq, per [V2G-DC-650] and [V2G-DC-899].
StopCharging alone is honored although [V2G-DC-500] keeps EVSENotification at
None on DC, because SECCs send it for a no-energy stop. ISO 15118-2 reads the
same three in any CableCheckRes and closes.

Response timing
---------------

`iso15118::TbdConfig::throttle_same_type_only` is a library opt-in, defaulting
to `false`. By default, every ISO 15118-20 response keeps a minimum 100 ms gap
after the previous wire response. SupportedAppProtocol (SAP), ISO 15118-2, and
DIN SPEC 70121 delay every response until 100 ms after request receipt. Terminal,
failed and pause responses are no exception: some EV controllers lock up when a
response arrives too soon after their request.

Set it to `true` to apply the 100 ms gap only to consecutive responses of the
same type, across all protocols. The first response and changed response types
are sent as soon as they are staged. The comparison includes the protocol, so
SAP handover counts as a change. Repeated responses, such as ongoing authorization
or charge-loop responses, wait until 100 ms after the last response actually sent.

With the option enabled, terminal and pause responses bypass pacing, including
failed SAP negotiation. The interval remains fixed at 100 ms.

The controller applies the option to every session it creates. Direct `Session`
callers can pass it as the final constructor argument, after
`skip_app_protocol_negotiation`; omitting it keeps the default. This option does
not add an EVerest module configuration key.

EV selection and power permission
---------------------------------

SAP fixes the protocol and, for ISO 15118-20, the service namespace.
`selected_protocol` reports that choice of protocol. After the SECC accepts
service and payment selection, `selected` reports the protocol, service and
payment. An ISO 15118-20 resume reports the retained selection when the SECC
rejoins the session. ISO 15118-2 AC includes the phase count of the selected
transfer mode. ISO 15118-20 and DIN require EIM in both payment lists.

`no_match` reports an empty protocol, service or payment intersection.
For ISO 15118-20, the EV tries the next common service in the selected
namespace when no parameter set fits. If the chosen AC set's nominal voltage
is outside the configured range, `ac_voltage_out_of_range` reports it and the
EV sends SessionStop. An unexpected SAP message, invalid response code or
unrecognized schema ID reports `invalid_sap`.

DC charge loops retain EVSE **charge** current and power ceilings from
discovery and update those ceilings during transfer. They bound the target
current. The advertised maximum current and power describe the vehicle's
own capabilities, including during a zero-power offer. During transfer,
`transfer_charge_current` and `transfer_discharge_current` can further
limit the respective vehicle currents.

With `EvConfig::require_ac_power_permission` enabled, an AC EV can wait for
`ev_power_ready`, apply the negotiated limits, then call
`Controller::set_ac_power_permission(true)`. ISO 15118-2 reports the EVSE's
AC current limit from charge parameter discovery before readiness.
`power_delivery_start_sent` fires once when the transport finishes writing the
first AC PowerDelivery(Start) request. With DC CP feedback enabled, the EV
waits for C or D before sending CableCheck. A stop while the engine still
holds the unsent CableCheck or PowerDelivery(Start) replaces it with
SessionStop; ISO 15118-2 closes instead of an unsent CableCheck and sends
PowerDelivery(Stop) instead of an unsent PowerDelivery(Start).

ISO 15118-20 charge loops include DisplayParameters after the vehicle
supplies an SoC. The EV rounds to the nearest percent, clamps to 0 through
100, marks charging complete at 100, and includes a positive battery
capacity when available.

ISO 15118 Support
-----------------

ISO15118 support is distributed accross multiple repositories and modules in EVerest. Please see the following references of other ISO15118 related development:

- Some functionality of part 2 of ISO 15118 is integrated in the
  [EvseManager module in the EVerest repository](https://github.com/EVerest/EVerest/tree/main/modules/EVSE/EvseManager).
- Current development for an EXI code generator (as used in the
  ISO 15118 protocol suite) is ongoing in the
  [cbexigen repository](https://github.com/EVerest/cbexigen).
- The [repository libSlac](https://github.com/EVerest/libslac) contains
  definitions of SLAC messages that are used for ISO 15118 communication.

Dependencies
------------

To build this library you need [everest-cmake](https://github.com/EVerest/everest-cmake) checkout in the same directory as libiso15118. If no `everest-cmake` is available, it is retrieved via FetchContent.

For Debian GNU/Linux 12 you will need the following dependencies:

```bash
sudo apt update
sudo apt install build-essential cmake libssl-dev
```

For Fedora 41+ you will need the following dependencies:

```bash
sudo dnf update
sudo dnf install gcc gcc-c++ git make cmake openssl-devel 
```

OpenSSL version 3.0 or above is required. The build system `ninja` is optional. 

Getting started
---------------

```
# Run cmake (BUILD_TESTING to enable/disable unit tests)
cmake -S . -B build -G Ninja -DBUILD_TESTING=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON

# Run cmake with disabled compiler warnings
cmake -S . -B build -G Ninja -DBUILD_TESTING=ON -DCMAKE_EXPORT_COMPILE_COMMANDS=ON -DISO15118_COMPILE_OPTIONS_WARNING=""

# Build
ninja -C build

# Running tests
ninja -C build test

# Generating a code coverage (BUILD_TESTING should be enabled)
ninja -C build iso15118_gcovr_coverage
```

The coverage report will be available in the index.html file in the `build/iso15118_gcovr_coverage` directory.

Version 8.2 or higher of gcovr is required for the coverage report. Install gcovr release from PyPI:
```
pip install gcovr
```

GDB Debugging (VS Code)
-----------------------

Run the cmake (from the build dir) with the debug commands on:
```
cmake .. -DCMAKE_BUILD_TYPE=Debug -DBUILD_TESTING=ON
```

Run the GDB debugger with the following configuration:
```
{
    "name": "(gdb) Launch LIBISO TESTS",
    "type": "cppdbg",
    "request": "launch",
    "program": "${workspaceFolder}/libiso15118/build/test/iso15118/fsm/test_d20_transitions",
    "args": [],
    "stopAtEntry": false,
    "cwd": "${workspaceFolder}/libiso15118/build/test/iso15118/fsm/",
    "environment": [],
    "externalConsole": false,
    "MIMode": "gdb",
    "setupCommands": [
        {
            "description": "Enable pretty-printing for gdb",
            "text": "-enable-pretty-printing",
            "ignoreFailures": true
        },
        {
            "description": "Set Disassembly Flavor to Intel",
            "text": "-gdb-set disassembly-flavor intel",
            "ignoreFailures": true
        }
    ]
},
```

Replace the `program` path to any test executable you are debugging.

Acknowledgment
--------------

This library has thankfully received support from the German Federal Ministry
for Economic Affairs and Climate Action.
Information on the corresponding research project can be found here (in
German only):
[InterBDL research project](https://www.thu.de/de/org/iea/smartgrids/Seiten/InterBDL.aspx).

![Logo of funding by Federal Ministry of Economic Affairs and Climate Action](https://raw.githubusercontent.com/EVerest/EVerest/main/docs/images/bmwk-logo-incl-supporting.png)
