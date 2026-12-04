.. _everest_modules_handwritten_EvController:

EvController
============

EvController is the EV-side counterpart of ``EvseManager`` for SIL testing.
It drives board support through ``ev_board_support``, matches through
``ev_slac``, and runs ISO 15118 in-process with libiso15118's
``ev::Controller`` against ``Evse15118D20``. It shares session
setup code with ``Ev15118`` in ``lib/everest/iso15118_ev_session``.

The car profile API configures ordered protocol, service, and
payment capabilities through ``patch_car``. SAP fixes the HLC
protocol. Missing common service or payment permits basic AC fallback on
existing nominal PWM when the profile lists IEC61851. The selection diagrams below show the published states and their transition conditions.

Architecture overview
---------------------

The loop thread owns the FSM and processes queued commands and peer events.
The ISO session runs on a worker thread. Five file descriptors drive the loop.

- ``wake_fd``: external producers (MQTT commands, peer subscriptions, curve
  points) push ``Event``\ s onto a ``thread_safe_queue`` and poke this fd.
  The loop drains the queue into a batch before dispatch. Events queued
  during dispatch wait for the next wake.
- ``state_timer_fd``: per-state deadline (Plugged 10 s after
  nominal PWM for DC ISO or a 2 s settle after a charger stop, SlacMatching
  4 s MCS wake pulse and sampled matching deadline, V2G 60 s for the resume PWM only, Paused 1 h
  watchdog + 15 s deferred-resume fallback + 15 s bound, from the end of
  an EV-paused session, on the wait for the charger's X1 + 2 s settle
  after a charger pause,
  Stopping 10 s fallback, or 66 s while a CableCheck lock fault report may
  run, BcbToggling 250 ms step).
- ``tick_fd``: periodic ``tick_interval_ms`` while ``Charging``; drives
  ``RampInterpolator`` and ``SocIntegrator``.
- ``curve_timer_fd``: one-shot used by ``CurvePlayer`` to advance
  through the session charging curve.
- ``inlet_timer_fd`` queues an ``InletLockUpdate`` when the lock confirmation deadline expires.

The runtime is built and the peer and ``m2e`` subscriptions are registered in
``init()``, so a peer event published before this module's ``ready()`` waits
on the queue until the loop starts. With ``enabled_at_startup``, ``ready()``
queues enable after events already received.

If the loop thread aborts, the heartbeat stops for good; clients detect the
abort by the missing heartbeat.

High level
~~~~~~~~~~

.. mermaid:: images/architecture_overview.mmd

Runtime internals
~~~~~~~~~~~~~~~~~

.. mermaid:: images/architecture_runtime.mmd

The FSM never touches peer interfaces or MQTT publishers directly. Both are
injected into ``FsmContext`` as callbacks (``PeerActions`` for ``call_*``,
``Publisher`` for MQTT). This keeps the FSM decoupled from the ev-cli
generated ``*Intf`` types and makes every state unit-testable with the mocks
under ``tests/PeerMocks.{cpp,hpp}``.

Module layout
~~~~~~~~~~~~~

::

    modules/EV/EvController/
    ├── manifest.yaml              # provides main (ev_manager); requires ev_board_support, optional ev_slac and connector_lock
    ├── EvController.{cpp,hpp}     # ev-cli generated module shell (init/ready/shutdown)
    ├── main/
    │   ├── ev_managerImpl.{cpp,hpp}    # provided ev_manager implementation main
    │   ├── EvCtlRuntime.{cpp,hpp} # epoll loop owner, fd handlers
    │   ├── FsmContext.{cpp,hpp}   # shared state + publisher helpers + free helpers
    │   ├── StateBase.{cpp,hpp}    # FSM base; Result {unhandled, new_state}
    │   ├── Events.{cpp,hpp}       # EventKind + Event variant, kind_of, command_verb
    │   ├── EventDispatch.{cpp,hpp}# feed with exception isolation -> Faulted
    │   ├── CommandRouter.{cpp,hpp}     # m2e/* MQTT -> Event queue
    │   ├── PeerSubscriptions.{cpp,hpp} # BSP/SLAC/lock subscribe_* -> Event queue
    │   ├── CurvePlayer.{cpp,hpp}# session charging curve playback
    │   ├── RampInterpolator.{cpp,hpp}  # linear current ramps
    │   ├── SocIntegrator.{cpp,hpp}     # per-tick SoC accumulation
    │   └── states/
    │       Disabled / Unplugged / Plugged / SlacMatching / AcBasic / V2GNegotiating /
    │       BcbToggling / Charging / ChargingPwmPaused / Paused / Stopping /
    │       Done / NoCommonMode / ChargerFault / Faulted
    └── tests/                     # Catch2 unit tests; helpers + mocks

Configuration
-------------

``car``
    The installation car is a complete CarProfile encoded as JSON. The default
    offers ISO 15118-20, ISO 15118-2, DIN and IEC 61851 in that order, with
    services DC and AC and payment preferences Contract and EIM. An invalid
    installation car fails initialization. Before plugging in, use
    ``m2e/patch_car`` to change just the fields needed for the next plug.

``publish_bsp_measurements``
    Forward board measurements on ``e2m/bsp_measurement``. Default: ``false``.

``soc_source``
    With ``internal`` (default), EvController integrates delivered power.
    With ``external``, the EV board's ``ev_info.soc`` supplies SoC in percent
    and its optional ``battery_capacity`` supplies capacity in Wh. Each field
    keeps its last reported value across plugs. Until the first report,
    the active car supplies the initial value. ISO, taper, and the target
    hook all use the reported SoC.

``tick_interval_ms``
    FSM tick interval in milliseconds (drives ``RampInterpolator`` and
    ``SocIntegrator`` while ``Charging``). Default: ``100``.

``battery.soc_curve`` (car profile)
    Scales positive current below the target SoC. The default curve uses full
    current through 80 % and a fraction of 0.2 at 100 %, with linear
    interpolation. At or above the target, positive current is zero.
    A patch of ``null`` removes the curve for the next plug.

``behaviors.at_target`` (car profile)
    At ``battery.target_soc_pct``, ``stop`` ends transfer once. With ``idle``,
    the car requests zero positive current and can still discharge. Dropping
    below the target re-arms the hook.

``behaviors.protocol_fault`` (car profile)
    The default is ``off``. Charger rejection tests, supported only for
    ISO 15118-2 for now: a car with another value must list protocols
    ``["ISO15118_2"]`` exactly, or the car, ``patch_car`` or
    ``set_behaviors`` is rejected. ``unoffered_energy_service`` requests AC in
    ChargeParameterDiscoveryReq on a DC-only offer, and the charger answers
    FAILED_WrongEnergyTransferMode [V2G2-476]. ``unoffered_payment`` selects
    Contract on an EIM-only offer, and the charger answers
    FAILED_PaymentSelectionInvalid [V2G2-465]. It needs TLS or
    ``allow_pnc_without_tls``. Without either, the car logs a warning and
    selects its payment normally. Each ISO session start samples
    the value, so ``m2e/set_behaviors`` changes it for the next start.

``behaviors.lock_fault_report`` (car profile)
    How a DC car on ISO 15118-2 or DIN SPEC 70121 reports an inlet lock
    failure that latches before or during CableCheck. The default is
    ``session_stop``, and a behaviors object without the key means
    ``session_stop``, so no shipped car lists it. ``session_stop`` sends
    SessionStopReq, which has no DC_EVStatus, so the charger never sees
    EVErrorCode FAILED_ChargerConnectorLockFault. That departs from IEC
    61851-23 Table CC.8 t3-t4, which requires the code in the next message.
    IEC 61851-23 CC.11 NOTE 1, which is informative and names DIN SPEC
    70121:2014, notes that with DIN an error before energy transfer proceeds
    to t305 by SessionStopReq, which supports ``session_stop`` there.

    ``cable_check`` stays in CP B and sends CableCheckReq with EVReady false
    and that code, which requires CP C or D first, against [V2G2-912] on
    ISO 15118-2 and [V2G-DC-880] on DIN. An Ongoing answer to a CableCheckReq
    sent before the fault does not count: the next CableCheckReq carries the
    code. A fault that latches after the last CableCheckReq, which the charger
    answers Finished, is reported as with ``session_stop``. On ISO 15118-2
    the charger answers FAILED [V2G2-918], which ends the session. A charger
    that answers OK and Ongoing instead, against [V2G2-918], makes the car
    resend until a Finished answer or a timeout. On DIN the charger may answer
    Ongoing ([V2G-DC-886] and [V2G-DC-898] in DIN/TS 70121:2024-11), so the car
    keeps sending CableCheckReq in CP B until the charger ends the session or
    finishes the test. With ``cable_check`` and a failed inlet lock,
    ``Stopping`` waits up to 66 s for the session to end, the ISO stack's
    minimum stop grace, instead of 10 s.

    From PreCharge on, both values report the code in the DC_EVStatus of
    PreChargeReq, PowerDeliveryReq and CurrentDemandReq. A stop that arrives
    while a PreChargeReq is in flight goes out as SessionStopReq after the
    PreChargeRes, so that code does not reach the charger. ISO 15118-20
    reports the fault in SessionStopReq with EVTerminationCode
    ``urn:iso:std:iso:15118:-20:EVTerminationCode:ChargerConnectorLockFault``, the
    example in the ISO 15118-20 NOTE on EVTerminationCode, which no published
    edition defines yet, and EVTerminationExplanation
    ``FAILED_ChargerConnectorLockFault``. The behavior has no effect there. Each ISO
    session start samples the value.

``cfg_heartbeat_interval_ms``
    Heartbeat publish interval in milliseconds. Default: ``1000``.

``enabled_at_startup``
    Auto-enable the simulator by queuing enable in ``ready()``. Default: ``true``. Set
    ``false`` for tests that need to observe the initial ``Disabled`` state
    before driving enable.

``hlc_device``
    Ethernet device of the ISO 15118 session. ``auto`` picks the first
    interface with an IPv6 link-local address when a session starts.
    Default: ``auto``.

``evcc_id``
    EVCC identifier sent in ISO 15118-20 SessionSetup, 1 to 255 characters.
    Default: ``02:00:00:00:00:01``.

The installation controls the HLC interface, TLS and PKI paths, SAE inverter
profile, response and authorization timeouts. The car supplies the ordered
protocol, service and payment lists, AC and DC limits, and session parameters.
The manifest gives their defaults.

Migrating a config from EvManager
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

EvController deliberately has no ``auto_exec`` / ``auto_exec_commands``
config keys. EvManager took its whole session script as one
semicolon-separated string inside the EVerest config, which put test
choreography into the shipped configuration and gave the module a runtime
string parser.

The Python helpers in ``EverestTestController`` reset the pending car,
apply a profile with ``patch_car``, then publish ``plug`` to EvDriverSim.
They await an Accepted ``command_ack`` for each car edit.
The caller waits for the desired state before issuing the next command.

A production config drives the simulator over the `External MQTT API`_, or
uses EvDriverSim to run preset curve playbacks.

For HIL, connect EvController directly to the physical board, for example the
CB-EVAL board's EV side:

.. code-block:: yaml

   ev_manager:
     module: EvController
     connections:
       ev_board_support:
         - module_id: ev_bsp
           implementation_id: main
       slac:
         - module_id: ev_slac
           implementation_id: main

``config/config-CB-EVAL-EV.yaml`` ships this wiring with a DC car at 444 V that
offers ISO15118_20, ISO15118_2 and DIN70121 in that order.
To select ISO 15118-2 DC at 444 V, send the following ``patch_car``
before the physical pilot signals presence:

.. code-block:: json

    {"protocols":["ISO15118_2"],"services":["DC"],"dc":{"target_voltage_v":444}}

For MCS, select ISO 15118-20, the MCS inlet and service, and connect
``slac`` to ``mcs_ev_datalink``, as ``config/config-CB-EVAL-MCS-EV.yaml`` does.

Interfaces
----------

Provides
~~~~~~~~

``main`` (``interface: ev_manager``)
    In-process car status: board events on ``bsp_event`` and the car's SoC and
    battery capacity on ``ev_info``. EvDriverSim connects here to find this
    car's API topics.

Requires
~~~~~~~~

``ev_board_support`` (``interface: ev_board_support``, **required**, 1)
    Drives the EV board, through EvDriverSim in SIL. Subscribes to
    ``bsp_event``, ``bsp_measurement``, ``inlet_voltage`` and ``ev_info``. Invokes
    ``set_cp_state``, ``allow_power_on``, ``set_ac_max_current``,
    ``set_three_phases``, ``enable``. The
    peer gates its simulation loop on ``enable``, so ``set_cp_state`` only
    reaches the EVSE while it is armed.

The ISO 15118 session (in-process, ``main/IsoSession.cpp``)
    Not a requirement: each ``start_charging`` builds a libiso15118
    ``ev::Controller`` on the loop thread and runs its ``loop()`` on a worker
    thread until the session ends. Selection feedback publishes the accepted
    protocol, service and payment once. Power readiness and the transmission
    of AC PowerDelivery(Start) are separate milestones. The worker reports an
    explicit charger end before reporting its finish. Other
    controller feedback (DC power on, stop and pause from the charger,
    ``power_delivery_stopped``, DC
    present values, AC limits, DER summaries and welding failure) is enqueued
    as events tagged with their session, and the worker's last act is the
    session's ``IsoV2GFinished``. An AC PowerDelivery(Stop) is enqueued as
    ``IsoPowerDeliveryStopped`` once written, before its response, as CP B
    is due within 250 ms of sending it ([V2G2-848], [V2G20-848]). The loop
    admits a tagged event only while its session is live. A queued explicit end for an earlier DC session
    can still satisfy that session's inlet release requirement on the same plug.
    A welding failure is reported on ``e2m/fault`` as
    ``ChargerFault``; the session end follows. An EVSE AC maximum current or
    target power is kept as the EVSE AC limit in every state of a session,
    before the state sees it, and is cleared when the session ends;
    ``Charging`` applies it. Of several limits queued together only the
    newest reaches the state, and a current or phase count the board already
    has is not sent again. A start while the previous
    session still runs is rejected. A session that ends with
    ``SessionStop(Pause)`` is resumed by the next start, which presents a
    contract the paused session installed; a stop, an abort or pilot E/F
    discards the pause.

``slac`` (``interface: ev_slac``, optional, 0..1)
    PLC SLAC peer. Subscribes to ``state`` (translated to a string). Invokes
    ``reset`` and ``trigger_matching``.

``inlet_lock`` (``interface: connector_lock``, optional, 0..1)
    Drives the vehicle inlet lock and receives confirmation and fault feedback.

External MQTT API
-----------------

The module exposes a versioned, typed MQTT API. All topics share the prefix:

::

    <mqtt_external_prefix>everest_api/1/ev_controller/<module_id>/<m2e|e2m>/<suffix>

``m2e/*`` carries inbound commands (manager-to-EV); ``e2m/*`` carries outbound
state and events (EV-to-manager). The API is defined by its AsyncAPI
specification, ``docs/source/reference/EVerest_API/ev_controller_API.yaml``,
rendered in the :doc:`EvController API reference </reference/EVerestAPI/ev_controller_API>`.
The profile codec validates the complete car after a merge, including required
fields, enum values, compatible offers and electrical limits.

Plugging, unplugging and electrical fault injection are world operations served
only by the paired EvDriverSim's ``m2e/plug``, ``m2e/unplug``,
``m2e/inject_fault`` and ``m2e/clear_fault``. HIL uses the physical pilot.
EvController starts on pilot presence. It reports software and inlet faults and,
when the charger signals E/F on the pilot, a ``ChargerFault``.

Inbound suffixes (``m2e/*``):

.. list-table::
   :header-rows: 1
   :widths: 20 18 62

   * - Suffix
     - Resulting event
     - Payload
   * - ``enable``
     - ``Enable`` (true) / ``Disable`` (false)
     - ``bool``
   * - ``patch_car``
     - ``PatchCar`` (intercepted pre-FSM)
     - ``CarProfilePatch``: an RFC 7386 JSON Merge Patch of the pending car
       for the next physical plug. Objects merge recursively, arrays replace
       whole arrays, and null deletes a member. Each merged result is validated
       atomically. Rejected edits preserve the previous pending car.
       Accepted in any state on the FSM loop. A plug consumes the pending car
       as its snapshot, including accepted edits received before the startup
       pilot observation. Charger restart and pause preserve that snapshot.
       While plugged, edits accumulate for the next physical plug.
   * - ``reset_car``
     - ``ResetCar`` (intercepted pre-FSM)
     - The payload is ignored. Restore the pending car to the installation's configured
       ``car``. Even a no-op receives an Accepted ``command_ack``.
   * - ``force_unlock``
     - ``ForceUnlock`` (intercepted pre-FSM)
     - Empty or ``{}``. Unlock the inlet after the session is over when the
       normal release cannot happen. See the inlet lock rules for when it is rejected.
   * - ``set_behaviors``
     - ``SetBehaviors`` (intercepted pre-FSM)
     - While plugged, edit the active behaviors. Otherwise, edit the pending
       car's behaviors. Omitted fields keep their values. A null field
       restores its behavior default. An invalid edit changes nothing.
   * - ``stop_session``
     - ``StopSession``
     - ``StopSessionParams`` (abort?). ``{}`` is a clean stop; ``abort: true``
       makes ``Stopping`` call ``abort_charging`` instead of ``stop_charging``.
   * - ``pause_session``
     - ``PauseSession``
     - none
   * - ``resume_session``
     - ``ResumeSession``
     - None. In ``Paused`` after an EV pause, a resume or ``bcb_toggle``
       already pending (waiting for the session end or the charger's X1)
       rejects it with ``resume already pending``; the pending one keeps
       its timer and edge count
   * - ``set_charging_current``
     - ``SetChargingCurrent``
     - ``SetChargingCurrentParams`` (current_a, three_phases, ramp_ms?)
   * - ``set_present_values``
     - ``SetPresentValues``
     - ``SetPresentValuesParams`` (present_voltage?, present_active_power?).
       Per field: an unset field leaves that override alone rather than clearing
       it. Without an override the car reports modeled active power and, for DC,
       its latest present voltage.
       Session cleanup clears both overrides.
   * - ``bcb_toggle``
     - ``BcbToggle``
     - ``BcbToggleParams``. Rejected with ``resume already pending`` as
       ``resume_session`` is
   * - ``query_state``
     - ``QueryStateCmd``
     - Empty payload. Republish ``e2m/behaviors`` and ``e2m/state``.
   * - ``raise_error``
     - ``RaiseErrorCmd``
     - ``Error`` (parsed on the MQTT thread; the queued event applies
       ``p_main->raise_error`` on the loop thread). The raise is logged
       and dropped, because ``ev_manager`` declares no generic errors, so
       evse_manager shows no ``OtherError``.
   * - ``clear_error``
     - ``ClearErrorCmd``
     - ``Error`` (parsed on the MQTT thread; the queued event applies
       ``p_main->clear_error`` on the loop thread). No such error is
       ever active, since ``raise_error`` is dropped.

Outbound suffixes (``e2m/*``):

- ``state``: current ``StateReport`` object with ``state`` and ``substate``
- ``selected`` carries the accepted protocol, service and payment. Each
  basic AC entry publishes IEC61851, AC and null payment.
- ``no_common_mode`` carries the terminal mismatch reason for the plug.
- ``behaviors`` carries the five effective behavior settings.
- ``inlet_lock`` carries the lock state, confirmation source, raw feedback
  and any failure reason.
- ``ev_info`` carries SoC, capacity, stored energy, the power flow state and
  the EV's targets. The targets are 0 unless the power flow is ``Charging`` or
  ``Discharging``; a positive current charges and a negative one discharges, on
  AC and DC. AC reports the current per phase the EV draws and no voltage. DC
  charging reports the EV's requested current within its own and the EVSE's
  current and power limits, and its target voltage: ISO 15118-2, DIN 70121
  and ISO 15118-20 Scheduled send them as EVTargetCurrent and EVTargetVoltage,
  ISO 15118-20 Dynamic sends neither. DC discharging reports the negated
  discharge current limit the EV sends. Published, among others, every tick
  during transfer, on every power flow change and on each EV info report from
  the ISO peer.
- ``bsp_event``: peer BSP events as a typed ``BspEventKind``
- ``slac_state``: SLAC peer state as a typed ``SlacStateKind``
- ``iso_session_event``: ``IsoSessionEvent`` (kind + optional ``dc_voltage_v``
  and ``dc_current_a``) on each ISO lifecycle edge the ISO session reports:
  ``PowerReady``, ``DcPowerOn``, ``StopFromCharger``, ``PauseFromCharger`` and
  ``V2GFinished``. Published on the way past the FSM, so an edge a state ignores
  still reaches the topic.
- ``der_negotiated_functions``: ``DerNegotiatedFunctions`` with ``flavor``
  (``IEC`` or ``SAE``) and ``functions`` (negotiated function names), forwarded
  from the ISO session.
- ``der_control``: ``DerControl`` with ``flavor`` and ``source``
  (``ChargeParameterDiscovery`` or ``ChargeLoop``), plus the ISO session's optional
  ``permit_service``, ``enabled_functions``, ``problems``, ``dso_q_setpoint``
  (var) and ``dso_cos_phi_setpoint``. Absent fields remain absent.
- ``fault``: ``FaultReport`` (type + optional message + optional
  ``rcd_mA``) on entry to ``Faulted``, and with type ``ChargerFault`` and
  message ``pilot E`` or ``pilot F`` when a pilot E/F enters ``ChargerFault``.
  Other reports include ``V2GTimeout`` with ``V2G session ended
  during negotiation`` when the session ends in ``V2GNegotiating``, and
  ``ChargerFault`` with ``welding detection failed after …`` from the ISO
  worker. Inlet failures publish type ``InletLock`` with reason
  ``inlet_lock_failed`` or ``inlet_unlock_failed``.
- ``command_ack``: ``{command, status, reason}``. Invalid payloads and
  explicit state refusals produce ``Rejected`` with a reason. Inapplicable
  commands can be ignored without an acknowledgment. Commands that confirm
  success publish ``Accepted``.
- ``heartbeat``: monotonic counter published every
  ``cfg_heartbeat_interval_ms`` when enabled. An aborted loop or a publish exception stops it
- ``bsp_measurement``: only when ``publish_bsp_measurements: true``

State machine
-------------

The FSM is an ``fsm::v2::FSM<StateBase>``. Each state is a class deriving from
``StateBase`` that overrides ``enter()``, ``on_event(Event)``, and optionally
the protected ``on_leave()`` hook. ``feed`` dispatches to ``on_event`` and
records pilot presence before the FSM enters the next state. ``leave()``
itself is non-virtual: it runs ``on_leave()`` and then cancels the state timer,
so no state can skip that cleanup. ``feed`` returns a ``StateBase::Result``:

- ``{unhandled=false, new_state=nullptr}``: handled, stay in current state.
- ``{unhandled=false, new_state=<S>}``: handled, transition to ``S``.
- ``{unhandled=true,  new_state=nullptr}``: event ignored by this state.

``pilot_present`` tracks BSP events in every state, including ``Disabled``:
``Disconnected`` clears it, A through D set it, and E/F and contactor events
leave it unchanged: F is the charger signaling a fault, and E is a pilot at
0 V, the charger off or the pilot shorted (EvDriverSim's ``CpErrorE``
produces it). Neither says whether the EV is plugged. If the first pilot event is E or F, the EV stays
unplugged even when enabled; a later A, B or C provides the plug edge.
A first D in ``Unplugged`` records presence and waits. The first A, B or C
starts the plug. If entry already queued a start for a known pilot, an
echo of A leaves that start pending.

Enable reads the current pilot presence. A present pilot takes the car
directly to ``Plugged`` and CP B. An absent pilot enters ``Unplugged`` at
CP A. A disconnect before the queued start cancels it.

Entering ``Unplugged`` resets the optional SLAC peer before a later
``trigger_matching``. When the pilot is present, E or F aborts ISO,
withdraws power, commands CP B and resets SLAC. EvController publishes
``ChargerFault`` on ``e2m/fault`` and enters ``Faulted/ChargerFault``.
This applies during charging, pause, teardown, ``Done`` and an internal
fault with a present pilot.

``ChargerFault`` waits for A or a BSP measurement with 4 < duty < 97 percent,
then enters ``Plugged`` with a fresh session using the latched configuration.
CP B lets the charger restart its PWM once the fault clears. Repeated E/F
events have no further effects. ``Disconnected`` moves each session state
and ``ChargerFault`` or ``Faulted`` to ``Unplugged``.

On the first usable pilot, the controller snapshots the pending car. Under ``nominal_or_fallback``, the default AC HLC trigger accepts any BSP
duty measurement when the protocol walk reaches an eligible AC service. With ``five_percent_only``, an HLC-only AC
car stays at CP B until the duty enters (4, 7) percent. Stop or unplug
while it is waiting publishes ``{"reason":"no HLC offer"}``. A DC-only
car starts a 10 s wait when it observes nominal PWM.

The latest pilot at SLAC match determines the initial SAP offer. Five
percent permits compatible AC and DC services. Nominal PWM or a static pilot permits AC
HLC only. On nominal PWM the offer ends at the next eligible IEC61851
entry in the car's protocol order. The pilot at matching failure also
determines basic AC fallback eligibility.

Matching samples ``behaviors.slac_fallback_s`` once per attempt. An
UNMATCHED retry keeps the same deadline. Zero skips the trigger and any
MCS wake pulse. When matching fails or the deadline expires, the car uses
basic AC if its profile lists IEC61851 and AC and the present PWM duty is
in (7, 97) percent. Otherwise it reports ``SLAC failed``.

After a charger stop, the EV resets SLAC, returns to CP B and waits two
seconds. With running PWM (4 % < duty < 97 %), it repeats the initial
selection on that pilot in the same car's protocol order. For example,
IEC61851 first on nominal PWM selects basic AC without starting SLAC. An EV stop enters ``Done`` and waits for unplug.

An ISO 15118-20 charger pause withdraws power and publishes
``Charging/ChargerPaused``. Once the session ends, the EV waits two seconds
and checks for running PWM. A retained link resumes ISO directly. A lost
link requires a SLAC match first. Only an EV-initiated ISO resume uses BCB.

.. mermaid:: images/stop_outcome.mmd

For an MCS session, ``SlacMatching`` holds CP C for 4 s,
then commands B before ``trigger_matching`` (IEC 61851-23-3 CC.5.2.4).
The pilot lifecycle's SLAC reset precedes this pulse, and leaving the state
cancels it.

Car profile state machine
~~~~~~~~~~~~~~~~~~~~~~~~~

The views below describe one FSM, with composite states summarized first
and their decisions expanded in reading order.

``mode: conformant`` is the only mode available. It selects automatic negotiation.

One physical plug consumes one car snapshot. A charger restart or pause
keeps that car. While unplugged, ``patch_car`` and ``set_behaviors``
edits accumulate in arrival order with RFC 7386 merge semantics. They apply
at the next plug. Activation also resets the pending car to the installation
profile for subsequent edits. With internal SoC, the plug
starts at ``battery.initial_soc_pct``. Direct profile patches accumulate.
``reset_car`` clears every pending edit for the next plug. The everest-testing
plug helpers send it before their complete profile patch. A reset while
plugged preserves the active car and behaviors.
Each decision samples one behavior. A successful ``set_behaviors`` publishes
the complete set.

.. list-table::
   :header-rows: 1

   * - Behavior
     - Module default
     - Decision
   * - ``ac_hlc_trigger``
     - ``nominal_or_fallback``
     - Try AC HLC on a pilot measurement. ``five_percent_only`` requires duty in (4, 7) percent.
   * - ``slac_fallback_s``
     - ``20``
     - Sample the matching timeout in seconds. Zero skips the attempt.
   * - ``on_pwm_off_during_iso``
     - ``hold_c``
     - On a running-to-off edge during ISO AC transfer, keep C or use ``drop_to_b`` to pause power. DC ignores it, see ``Charging``.
   * - ``at_target``
     - ``stop``
     - Stop at target SoC. With ``idle``, inhibit positive current and allow discharge above the discharge floor.
   * - ``inlet_lock``
     - ``lock_on_plug``
     - Check at plug, before power and on wake. ``lock_before_power`` defers the lock at plug: it locks just before CP C. It meets IEC 61851-23 CC.8 t3>t4 (lock before CP C or D) but not the CC.8 t0 recommendation to lock at plug-in; it is for testing chargers against late-locking cars. ``none`` bypasses actuation, a non-conformant DC test mode (IEC 61851-23 CC.8). Applies only with an ``inlet_lock`` connection.

Startup reads the physical pilot after earlier queued commands. If already
present, it enters ``Plugged`` directly with the pending car, or the default
car when no edits were accepted. A plug edge is unnecessary. A
``patch_car`` received before the initial read applies to it.

``e2m/state`` publishes ``{state, substate}`` on every state or substate
change and on ``query_state``. ``V2GNegotiating`` keeps its existing name.
EV pause, BCB, PWM pause, and charger pause publish ``Charging`` with
``Paused``, ``BcbToggling``, ``ChargingPwmPaused``, and ``ChargerPaused``.
Pilot E/F publishes ``Faulted`` with ``ChargerFault``. Active transfer publishes ``Charging/Transfer``. Negotiation reports
``SAP``, ``Auth20``, ``Discovery20``, ``Detail20``, ``Discovery2``,
``Payment2``, ``CertificateProbe`` or ``Selected`` as applicable.
A resume waiting for PWM reports ``V2GNegotiating/AwaitPwm``.
Other top-level states have a null substate. ``e2m/behaviors`` always publishes all five effective keys.

Physical unplug has one source in SIL, the caller's EvDriverSim
``m2e/unplug`` action. On hardware it is a real cable pull. EvController
consumes that event. Timers, watchdogs, session completion and safe unlock
leave the cable mated. Clearing plug overrides is an action on the unplug
event. Python test helpers may time out and call the unplug API explicitly,
which is test-code cleanup. Preset timelines have no unplug action.

Disconnect and Disable are global exits from every enabled state with a
plug present. They are defined in the fault view and are omitted from the
other detail views. The unplug event powers off, takes the CP A path, ends the
session without SessionStop, and reports ``no HLC offer`` if the wait latch
requires it. It clears active plug overrides and preserves queued next-plug
edits. Disable ends the active session and keeps physical presence live for
the next Enable read. The restart wait, terminal states, ChargerFault, and
all Charging substates follow these rules.

Internal faults while unplugged recover through ``Disable`` then
``Enable``, which reads the physical pilot again.

EvController accepts one optional ``inlet_lock`` connection implementing
``connector_lock``. The SIL configurations connect it to EvDriverSim's
``inlet_lock`` provider. The ``behaviors.inlet_lock`` policy defaults
to ``lock_on_plug``, with
``lock_before_power`` and ``none`` available. Its single InletLockDecision
hook belongs to an orthogonal lock FSM. ``e2m/inlet_lock`` publishes that
FSM independently. The policy applies only with a connected actuator. With no
provider, the lock is bypassed and the policy is ignored: lock confirmation is
always modeled true, preserving the existing charging behavior. ``none`` with
an actuator models a car that has a lock but does not use it. For DC both are
deliberately non-conformant test modes: the car changes to CP C without locking
or checking the lock, contrary to IEC 61851-23 Table CC.8 t3>t4, which requires
locking the vehicle connector before CP C or D.

Selection samples the lock policy at plug, on wake and before power. The
runtime receives lock feedback and publishes lock reports.
During BCB the EV checks the retained gate at each C edge. A normal EV stop requests
release in ``Done`` once the electrical conditions below are satisfied.

The inlet lock gates every CP C transition and, unless ``lock_fault_report``
is ``cable_check``, DC CableCheck.
Pause, standby and charger restart retain the Locked latch until unlock.
An Unlocked report without an unlock request clears the latch. While locked, it
is a lock failure, without debounce. It fails the lock only after a real Locked
report, so with a zero confirmation timeout a lock trusted on its command
ignores an Unlocked report: an actuator without feedback may publish a stale one.
After DC power withdrawal and board power-off, release requires an inlet voltage below
60 V in magnitude acquired strictly after power withdrawal. The controller
orders local board events by monotonic receipt time. For a board voltage
reading it also checks the UTC acquisition timestamp. At withdrawal it takes
the later of current UTC and the previous UTC reference plus elapsed time,
including system suspend. It retains the highest cutoff. If UTC steps backward,
readings qualify once their acquisition timestamps pass that cutoff. In DC SIL, EvDriverSim
forwards each connector voltage from the DC supply simulator through
``ev_board_support.inlet_voltage`` while the cable is mated, stamped with
its receipt time and marked as a DC reading. Release uses only DC readings.
AC readings are accepted but not used by release yet. On an AC rig
without a wired DC supply, EvDriverSim samples 0 V across the unused DC pins.
If a Combo car fails to lock before its first offer, a fresh 0 V reading
satisfies the DC voltage check while power is off and no session has started.
The simulator command ``set_present_values.present_voltage`` can only hold the
inlet. A value of 60 V or more counts as a live inlet reading at command receipt.
A lower value is not an inlet reading at all. Only a board reading proves the
inlet safe. Battery telemetry and ISO voltage reports cannot confirm discharge.
Each established DC session also requires an end: an explicit end from the
charger, or lost communication.
A SessionStopRes with any response code qualifies, as does any expected
response with a FAILED code and the matching session ID. Both qualify even
before power transfer. Any V2G teardown without such a response counts as communication lost, for
example a response watchdog timeout, a V2G transport loss or an EV abort.
IEC 61851-23 6.3.1.103 ties unlatching to an inlet voltage below 60 V.
IEC 61851-23 Table CC.11 t206 to t207 (and Table CC.9 t108) say the EV should
unlock after SessionStopRes while digital communication is still operational.
After communication loss, only 6.3.1.103 governs. An SDP, SAP or session setup failure still requires
a safe inlet reading with power permission withdrawn. Once the established
session is identified as DC, its release conditions apply for the rest of
the physical plug, including after a failed restart or a switch to AC.
For DIN 70121, the accepted SessionSetup response establishes a DC session
even when the car offered both AC and DC and service selection is still pending.
A late explicit end from that DC session counts after disable or a
stopping timeout. A response from a later AC session leaves the DC gate closed.

AC release requires CP B and stopped current. After power was allowed or
the board reported CP C, CP D or PowerOn, a fresh board PowerOff confirmation
proves the contactors are open and current has stopped. An AC car that stayed
at CP B without power for the entire plug can release immediately. These AC rules also
apply when a nominal pilot restricts the attempt to AC and negotiation fails,
or when the car rejects an offered AC voltage before service selection.
NoCommonMode requests safe unlock when basic AC does not follow.
Normal unplug follows confirmed unlock. A disconnect while the lock is commanded
or reported Locked sends the unlock command and waits for ``Unlocked`` feedback.
A new plug during that wait may lock again. Failure inhibits power and reports
``inlet_lock_failed`` or ``inlet_unlock_failed``. After an unlock failure,
clear the actuator fault and send ``stop_session`` in Done or NoCommonMode
to retry. The retry rechecks the electrical conditions.

``force_unlock`` frees the inlet after a session is over when the normal
release cannot happen because no more readings arrive. After DC that is a fresh
inlet sample below 60 V. After AC it is the board PowerOff confirmation.
``force_unlock`` skips only these two waits. The other release rules still
apply, and it is rejected with one of these reasons:

* ``no inlet actuator``: no ``inlet_lock`` connection. The release stays unset.
* ``session still active``: the controller is in none of ``Done``,
  ``NoCommonMode``, ``Disabled``, ``Faulted``, ``ChargerFault`` and
  ``Unplugged``, nor in ``Plugged`` before any DC session started on this
  plug, or a DC session on this plug has neither been ended by the charger nor
  lost communication. ``Plugged`` covers a lock-on-plug latch while SLAC or
  HLC setup is stalled.
* ``power is on``: power is allowed or the board reports power on.
* ``inlet reads 60 V or more``: an inlet sample taken after the last power
  withdrawal reads 60 V or more. A missing sample does not block, and an older
  sample is never kept.

An accepted ``force_unlock`` always sends the unlock command, including after an
unlock failure, unless an unlock is already in flight.

``force_unlock`` is an override. When no sample confirms the inlet is below
60 V, it departs from IEC 61851-23 6.3.1.103. After an error shutdown the
charger has up to 2.5 s to bring the inlet to 60 V or below (Table CC.11 t201
to t206), so a forced unlock in that window can free a live inlet.

``e2m/inlet_lock`` reports ``release: forced`` for a forced unlock and
``release: proven`` for one the release conditions issued, until the next
lock or disconnect.

The optional ``connector_lock.lock_state`` feedback values are ``Unknown``,
``Unlocked`` and ``Locked``. EvDriverSim publishes feedback at startup and
after each successful command, including a repeated lock, when configured
to publish. An injected actuator failure raises the corresponding interface error.

The installation key ``inlet_lock_confirmation_timeout_ms`` defaults to 2000.
Positive values wait for ``lock_state Locked`` before CP C or DC CableCheck,
timed from command issue, as IEC 61851-23 Table CC.8 t3>t4 requires the connector
to be checked locked. 0 explicitly trusts the lock command. For DC, 0 is a
non-conformant test mode, like ``none``: Table CC.8 t4 requires checking the
lock before CP C or D. Intermediate
feedback and retries do not extend the deadline. Timeout or the final lock
error enters ``inlet_lock_failed`` and reports the available wire diagnostic. The last Locked
latch survives pause and wake until the next unlock command or an Unlocked report discards it.
Unlock waits for a subsequently published ``Unlocked`` state, including when
the locking timeout is zero. The lock report exposes raw feedback and its
confirmation source, so trusted-command behavior is visible.

Top
^^^

The lifecycle view shows the composite states and their main outcomes.

.. mermaid:: images/state_machine_top.mmd

Startup and plug
^^^^^^^^^^^^^^^^

Startup and plug handling cover an already-present pilot and ordered pending
edits.

.. mermaid:: images/state_machine_startup_and_plug.mmd

SLAC and basic AC
^^^^^^^^^^^^^^^^^

SLAC preparation samples the HLC trigger and fallback bound, with basic AC
exits.

.. mermaid:: images/state_machine_slac_and_basic_ac.mmd

ISO selection
^^^^^^^^^^^^^

SAP fixes the protocol and dispatches to its service and payment selection.

.. mermaid:: images/state_machine_iso_selection.mmd

ISO 15118-20 selection
^^^^^^^^^^^^^^^^^^^^^^

ISO 15118-20 selects EIM and a service, with structural ranking before voltage
rejection.

.. mermaid:: images/state_machine_iso_15118_20_selection.mmd

ISO 15118-2 and DIN selection
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

ISO 15118-2 and DIN select a common transfer mode and usable payment.

.. mermaid:: images/state_machine_iso_15118_2_and_din_selection.mmd

No common mode outcomes
^^^^^^^^^^^^^^^^^^^^^^^

Selection failure chooses existing basic AC or NoCommonMode, and unplug
reports the latched wait outcome.

.. mermaid:: images/state_machine_no_common_mode_outcomes.mmd

Inlet lock
^^^^^^^^^^

The orthogonal inlet-lock FSM controls actuator confirmation and safe release.

.. mermaid:: images/state_machine_inlet_lock.mmd

Inlet lock confirmation
^^^^^^^^^^^^^^^^^^^^^^^

Confirmation waits for feedback or applies the configured trust-command policy.

.. mermaid:: images/state_machine_inlet_lock_confirmation.mmd

Inlet interlocks
^^^^^^^^^^^^^^^^

Lock interlocks gate the main FSM's energy and normal-unplug decisions.

.. mermaid:: images/state_machine_inlet_interlocks.mmd

Charging transfer
^^^^^^^^^^^^^^^^^

Power transfer handles PWM changes and the configured action at target SoC.

.. mermaid:: images/state_machine_charging_transfer.mmd

Power flow
^^^^^^^^^^

Power flow tracks whether current can flow between the charger and the
battery, separately from the session states above. It is recomputed from its
inputs on every event and tick: a selected service with the commanded CP at C
or D, the charger's PWM (AC) or a started DC PowerDelivery, the board's
``PowerOn`` and ``PowerOff`` (the EV contactor feedback), whether the EV
transfers with power allowed, BPT, and the current (the clamped AC draw, or
the measured DC current, else the limited DC request). Only ``Charging`` and
``Discharging`` carry current: the SoC integrator, the board's AC draw
(``set_ac_max_current``) and the ``ev_info`` targets all read it, and
every change publishes ``ev_info`` with the new ``power_flow``.

In SIL, YetiSimulator mirrors the simulated relay into that feedback; on
hardware it is the car's own contactor, which the car closes on its own
schedule, so the paths below are not guaranteed there. In SIL with
EvseManager, the simulated relay follows the charger's, and a DC start does
not pass ``AwaitingPower``: EvseManager closes the relay at CableCheck,
before PowerDelivery, so the flow goes from ``NoPath`` to ``Held`` while
the present current is still 0, then to ``Charging``, or straight to
``Charging``. A pause opens the relay first, because EvseManager waits for
the contactor while it stops charging, so a resume goes through
``AwaitingPower``. On AC, ``NoPath`` goes straight to ``Charging`` or
``Held`` when the PWM stops and returns within the charger's stop timeout
with the contactor still closed. ``NoPath`` to ``Discharging`` follows from
the inputs but is not drawn: a conforming charger does not start a BPT
discharge before PowerDelivery.

.. mermaid:: images/state_machine_power_flow.mmd

EV pause
^^^^^^^^

EV pause defers resume until teardown and the charger retain window permit it.

.. mermaid:: images/state_machine_ev_pause.mmd

Resume and BCB
^^^^^^^^^^^^^^

BCB resume retains the link or rematches, then waits for running PWM.

.. mermaid:: images/state_machine_resume_and_bcb.mmd

Charger pause
^^^^^^^^^^^^^

Charger pause resumes after settling and rematches when the link was lost.

.. mermaid:: images/state_machine_charger_pause.mmd

Stop and charger restart
^^^^^^^^^^^^^^^^^^^^^^^^

Stop completion preserves the initiator and the car snapshot for charger
restart.

.. mermaid:: images/state_machine_stop_and_charger_restart.mmd

Faults and pilot EF
^^^^^^^^^^^^^^^^^^^

Fault handling exposes pilot E/F and defines recovery and unplug cleanup.

.. mermaid:: images/state_machine_faults_and_pilot_ef.mmd

Per-state reference
~~~~~~~~~~~~~~~~~~~

An ISO session finish (``IsoV2GFinished``) received in ``Charging`` ends the
session at once, even without a charger stop notification or an E/F pilot
event: ``Plugged`` turns EV power off and sets CP B. The session ended
without an EV stop, so it restarts like a charger stop: SLAC is reset and the
controller settles for two seconds. With running PWM, it repeats the initial
pilot and protocol selection in the active car's preference order. An EV-requested stop
enters ``Stopping`` before the finish arrives. In ``Paused`` the finish ends the
paused session's teardown and releases a deferred resume, if one is pending.
An unexpected finish in ``V2GNegotiating`` enters ``Done`` with power off
and CP B, including after DC power permission has been granted. It logs a warning and
reports ``V2GTimeout`` with ``V2G session ended during negotiation`` on
``e2m/fault``, as EvManager fails ``iso_wait_pwr_ready``. A finish that arrives
while a resume still waits for PWM, before its start is sent, belongs to the
paused session and is ignored.

.. list-table::
   :header-rows: 1
   :widths: 20 12 12 56

   * - State
     - State timer
     - Tick
     - Entry actions
   * - ``Disabled``
     - none
     - none
     - publish state
   * - ``Unplugged``
     - none
     - none
     - Enable BSP, CP=A unless pilot presence is already known, disable power,
       abort ISO (no pilot is left for a SessionStop), reset SLAC and session variables, and
       stop curve playback. A present pilot queues ``BeginSession``;
       otherwise the first A/B/C, including after D, enters ``Plugged``.
   * - ``Plugged``
     - 10 s after nominal PWM for a DC-only car, 2 s settle
       after a charger stop
     - none
     - Snapshot the car on a fresh plug. Increment ``plug_generation``
       and queue ``BeginSession`` before commanding CP B and withdrawing
       energy permission. Ignore a queued start from an earlier plug.
   * - ``SlacMatching``
     - 4 s MCS pulse followed by the sampled matching deadline
     - none
     - Trigger matching immediately on a conventional inlet. An MCS inlet
       waits for the lock gate and pulses CP C before triggering.
       At match, rebuild the initial HLC offer from the active car and latest
       pilot. A 5% pilot admits compatible DC and AC services.
       A failed trigger or deadline enters the basic AC fallback decision.
       Stop resets SLAC and holds the car at B.
   * - ``AcBasic``
     - 1 ms readiness check when the inlet is already confirmed
     - none
     - Publish IEC61851, AC and null payment on entry. Nominal PWM and
       lock confirmation permit power. Losing nominal PWM before transfer
       returns to ``Plugged``. The next nominal observation selects basic AC again.
   * - ``NoCommonMode``
     - none
     - none
     - Publish the mismatch reason once, withdraw energy permission and open S2.
       On AC, command zero current. Release the inlet when the electrical
       conditions are satisfied and wait for unplug.
   * - ``V2GNegotiating``
     - 60 s, resume PWM wait only
     - none
     - Start one ISO session with the plug's ordered preferences. SAP fixes
       the protocol. Publish the accepted service and payment on
       ``e2m/selected``. A selection miss finishes the attempt, then evaluates
       basic AC against the current PWM. A malformed SAP response faults.
       AC verifies the inlet lock and stages board current before permitting
       PowerDelivery(Start). The controller waits for the transport write and
       commands CP C before servicing unrelated queued work. ISO 15118-2
       [V2G2-846]/[V2G2-847] and ISO 15118-20 [V2G20-1617]/[V2G20-847]
       require CP B before the first Start and CP C or D within 250 ms of
       sending it. A stop, disconnect, or lock failure queued before
       the controller submits Start permission prevents the grant. If the
       grant was already submitted, cancellation can still interrupt the write wait.
       A missing write faults with CP open after the PowerDelivery message
       timeout (5 s for -2, 2 s for -20). The board must apply the CP command
       within the remaining 250 ms budget. The queued Start event enables
       power and enters Charging in event order. DC closes CP C when
       the inlet gate opens after parameter discovery, before CableCheck.
       A stop before transmission cancels a queued AC Start or DC CableCheck.
       Precharge completion starts DC transfer.
   * - ``BcbToggling``
     - 250 ms (re-armed)
     - none
     - Start at CP B with six edges by default. Each deadline advances one
       edge. A C edge waits for lock permission without consuming an edge.
       ``stop_session`` ends the wake as in ``Paused``.
   * - ``Charging``
     - none
     - ``tick_interval_ms``
     - CP=C, ``allow_power_on(true)``, arm SoC tick, re-apply the AC current
       clamped to any EVSE ceiling received earlier in the session (AC modes; the
       board draws it once the power flow is ``Charging`` or ``Discharging``),
       append the session's ``pending_curve`` to the ``CurvePlayer``. ISO AC holds C on PWM loss by default
       ([V2G2-849] and [V2G20-849]). With ``drop_to_b`` it enters ``ChargingPwmPaused`` on a
       running-to-off edge. An edit during an outage applies at the next such edge.
       Basic AC enters that substate whenever PWM leaves the nominal band.
       On DC, [V2G2-914] and [V2G20-914] hold C or D only while no error is identified. An oscillator
       that turns off while the car holds C or D is an emergency shutdown by the charger
       (IEC 61851-23 Table CC.14 t502-t504). Outside MCS, in every state but ``BcbToggling``, the first measurement
       that shows it commands B and withdraws power, whatever ``on_pwm_off_during_iso`` says. The car
       meets the 50 ms that t502-t504 allow only when the board publishes ``bsp_measurement`` at least
       every 50 ms.
       The session then ends through ``Stopping`` and the car waits for the charger to restart it.
       A failed inlet lock while a DC car holds C or D also commands B and withdraws power, in
       every state, outside MCS. The session then ends with the fault. Known limit: the ISO 15118
       stack is not told the stop is an emergency, so a queued CurrentDemandReq can still carry
       EVReady true, where IEC 61851-23 CC.13 t401-t405 requires false, and the DC stop still runs
       welding detection (IEC 61851-23 CC.3.4.3 NOTE).
   * - ``ChargingPwmPaused``
     - none
     - none
     - CP=B, ``allow_power_on(false)`` (tick disarmed by ``Charging::leave``)
   * - ``Paused``
     - No timer for basic AC. ISO has a 1 h watchdog, a 15 s deferred-resume fallback, and after an EV pause
       of a live session, a 15 s bound from the session end on the wait
       for the charger's X1, then a new 1 h watchdog; after a charger
       pause, 2 s settle, then a new 1 h watchdog for the PWM
     - none
     - Withdraw power. An EV-initiated ISO pause also calls
       ``iso_pause_charging``. With no live session, command B
       immediately. Otherwise command B on
       ``IsoPowerDeliveryStopped`` or ``IsoV2GFinished``. A stop enters
       ``Stopping`` while a session is live. With no live session it clears
       the stored pause and finishes the stop.
   * - ``Stopping``
     - 10 s fallback
     - none
     - ``iso_end_session`` aborts or requests a clean stop. On a clean stop
       from active transfer, CP and power permission stay as they were until
       ``IsoPowerDeliveryStopped`` (MCS: until the session ends), then
       ``allow_power_on(false)``, CP=B; an abort or a stop without a live ISO
       session releases CP at once. A stop through the negotiation or pause
       handler withdraws permission and commands B before entering ``Stopping``.
       Ends on ``IsoV2GFinished`` or the 10 s deadline, which first calls
       ``iso_stop_charging`` again. A disconnect enters ``Unplugged``
       immediately. A completed charger stop resets SLAC and ends in
       ``Plugged`` ready for a new session on the charger's wake-up;
       an EV stop ends in ``Done``. The session's charging curve ends with it; the
       independent EvDriverSim preset can continue.
   * - ``Done``
     - none
     - none
     - Hold CP B with energy permission withdrawn. After AC power was
       enabled, wait for fresh PowerOff feedback. DC requires a safe voltage
       acquired after withdrawal and, for each established session, a matching
       SessionStopRes or FAILED response, or the loss of that session's
       communication. This gate applies from DC identification until unplug.
       Disable uses the completed session's release mode. The AC contactor
       check still applies after a DC-to-AC restart on the same plug.
       After an unlock failure, ``stop_session`` retries the release. Unplug ends the car snapshot.
   * - ``ChargerFault``
     - none
     - none
     - Entered with power off and the charger fault already reported on
       ``e2m/fault``. Reset session variables and stop holding a completed
       session; publish state. A or running PWM starts a fresh session; ``Disconnected``
       enters ``Unplugged``; ``Disable`` enters ``Disabled``. Session commands
       are rejected with ``charger fault``.
   * - ``Faulted``
     - none
     - none
     - Drop the session and power permission, release a held C or D to B, stop ISO, publish the
       software ``FaultReport`` and state. With a present pilot, disconnect enters
       ``Unplugged`` and E/F enters ``ChargerFault``. Disable enters ``Disabled``.
       World faults and their board actions belong to EvDriverSim.

The free helpers in ``FsmContext.cpp`` are reused across states:

- ``transition_to_fault(ctx, p)``: convert ``InternalFault`` to ``FaultReport``
  and enter ``Faulted``. The diagnostic travels in the queued event;
  ``rcd_mA`` is unset. Software fault types are ``V2GTimeout`` and
  ``Internal``.
  ``ChargerFault`` comes only from the E/F handler and the welding report,
  and never enters ``Faulted``. ``Faulted`` keeps the report it publishes in
  ``vars.last_fault``, with any of its own failed steps appended.
- ``transition_to_disabled(ctx)``: CP=A, power off, reset SLAC, stop ISO,
  clear session state and stop curve playback, then disable BSP. It leaves
  world faults under EvDriverSim's control.
- ``handle_query_state(ctx, s)``: re-publish ``e2m/state`` for late
  subscribers; do not transition. Every state answers, ``Faulted``
  included: the command backs operator logging and current-state display,
  so a faulted simulator is precisely when the answer matters. The
  property is exercised across the state classes in
  ``StateTransitionsTest.cpp`` rather than left to per-state sections.

Pause / resume gating
~~~~~~~~~~~~~~~~~~~~~

A pause withdraws power permission. Basic AC resumes on nominal PWM after
checking the inlet lock. ISO pause and resume depend on who initiated the pause.

- **EV pause.** The controller asks ISO to pause. It commands CP B on
  PowerDelivery(Stop), written for AC and accepted for DC, or session
  finish. With no live session, it commands B on entry.
- **EV resume.** A resume requested with a live ISO worker waits for
  ``IsoV2GFinished``, with a 15 s fallback. After session finish, running
  PWM can hold the request until PWM stops or a separate 15 s bound
  expires. Running PWM means duty strictly between 4 and 97 percent.
  Either timeout permits a best-effort wake. A second pending request is
  rejected with ``resume already pending``.
- **BCB wake.** An EV resume defaults to three B-C-B round trips.
  ``bcb_toggle`` accepts 1 to 1000 round trips. Each edge uses a 250 ms
  timer. A blocked C edge waits another interval for lock permission.
  After the last B the controller rematches only if the link is marked
  unmatched. Negotiation waits up to 60 s for a running PWM measurement
  before starting the new ISO worker.
- **Charger pause.** After the session ends, the controller waits 2 s and
  checks for running PWM and lock permission. It can restart on PWM that
  stayed on, without BCB. An unmatched link requires SLAC again.
- The ISO pause watchdog is one hour. Its expiry enters ``Stopping``
  when no shorter pause or resume timer is active.

Drive mechanisms
----------------

Commands and peer callbacks enter through the event queue. The loop also
handles deadlines and charging ticks directly.

.. mermaid:: images/drive_mechanisms.mmd

1. **External MQTT commands**: ``CommandRouter`` (``main/CommandRouter.cpp``)
   subscribes to each ``m2e/<verb>`` topic. Each handler deserializes the
   payload via ``everest_api_types`` codecs, constructs an ``Event``, and
   calls ``EvCtlRuntime::enqueue``.
   ``raise_error`` / ``clear_error`` parse on the MQTT thread but enqueue a
   ``RaiseErrorCmd`` / ``ClearErrorCmd`` so the ``p_main`` interaction
   runs on the loop thread. The raise is logged and dropped, because
   ``ev_manager`` declares no generic errors, so evse_manager shows no
   ``OtherError``, and no such error is ever active for ``clear_error``.

2. **Peer events** arrive through ``PeerSubscriptions`` in ``main/PeerSubscriptions.cpp``.
   It subscribes to board events, measurements, and EV information. A connected
   SLAC peer supplies its state. A connected inlet lock supplies lock feedback
   and reports when a lock or unlock error is raised or cleared.

3. **Charging curves**: ``CurvePlayer`` schedules the configured session's
   current updates while the session is active.

4. **Internal timers**:

   - ``state_timer_fd`` (per-state deadline) → directly feeds a ``StateDeadline``
     event from ``EvCtlRuntime::on_state_timer``.
   - ``tick_fd`` (only while ``Charging``) → calls
     ``ramp_step`` then ``soc_step`` directly on the
     loop thread. The target hook can enqueue a stop.
   - ``curve_timer_fd`` → ``CurvePlayer::on_timer_fire``.
   - ``inlet_timer_fd`` → enqueues ``InletLockUpdate`` for the confirmation timeout.

Event ingress / egress
~~~~~~~~~~~~~~~~~~~~~~

Command path
^^^^^^^^^^^^

Generic m2e command lifecycle: external publisher → MQTT topic →
``CommandRouter`` → ``Event`` queue → ``EvCtlRuntime`` flush → FSM
``feed``.

.. mermaid:: images/event_ingress_command.mmd

Session setup
^^^^^^^^^^^^^

On a fresh plug, ``Plugged::enter`` consumes the pending car and queues
``BeginSession`` to prepare its session data. A pilot measurement starts
the protocol walk. This sequence follows the HLC path through
``SlacMatching`` and ``V2GNegotiating`` to ``Charging``.

.. mermaid:: images/event_ingress_session.mmd

Example sessions
^^^^^^^^^^^^^^^^

These sequences show the module default car with a simulated inlet lock.
Each depicts one possible order of board feedback and ISO worker events.
The caller waits for the driver's confirmed release before normal unplug.

**Basic AC after a SLAC timeout**

.. mermaid:: images/seq_ac_basic.mmd

**ISO 15118-2 AC with EIM**

.. mermaid:: images/seq_ac_hlc.mmd

**DIN SPEC 70121 DC with EIM**

.. mermaid:: images/seq_dc_din.mmd

Per-tick activity
^^^^^^^^^^^^^^^^^

``tick_fd`` fires every ``tick_interval_ms`` while ``Charging``. The loop
thread runs ``ramp_step`` then ``soc_step`` directly. Reaching target SoC
with the stop behavior queues a stop command.

.. mermaid:: images/event_ingress_tick.mmd

Preset curve playbacks run in :ref:`EvDriverSim <everest_modules_handwritten_EvDriverSim>`.
EvController accepts session intent and plays the configured charging curve.

Session API templates
---------------------

Copy-paste recipes for driving the most common session shapes. Each
template gives the ``EvControllerTestController`` form (Python integration
tests) and the equivalent raw ``m2e/*`` MQTT publish sequence (any
language / manual ``mosquitto_pub``). Raw payloads use the suffixes from
`External MQTT API`_; topic prefix is
``<mqtt_external_prefix>everest_api/1/ev_controller/<module_id>/m2e/``.
``run_scenario`` exists only on EvDriverSim, at
``<mqtt_external_prefix>everest_api/1/ev_driver_sim/<driver module_id>/m2e/``; the SIL
configs name that driver ``<module_id>_driver``. On the SIL configs, raw ``plug`` and
``unplug`` go there too because the cars start only on the pilot.

Before plugging in, subscribe to ``e2m/command_ack`` on both the car and
the driver, ``e2m/state`` on the car, and ``e2m/world_state`` on the driver. For normal removal, wait for the current stop's
``Unlocked`` feedback while the pilot is still ``Passed`` and
``inlet_locked`` is false. Send ``unplug`` explicitly. To reproduce a complete plug
helper, send ``reset_car {}`` and wait for its Accepted acknowledgment.
Send the listed patch and wait for its Accepted acknowledgment before ``plug``.

In the recipes, ``Charging`` and ``Paused`` are the Python helper's names
for the wire reports ``Charging/Transfer`` and ``Charging/Paused``.

All recipes assume the simulator was enabled (``m2e/enable`` → ``true``,
done implicitly by ``controller.start()``) and a compatible SIL config is
running (see `SIL configurations`_).

AC DER: IEC or SAE
~~~~~~~~~~~~~~~~~~

Configure an ISO 15118-20 AMD1 AC DER session before pilot presence:

.. code-block:: json

    {"protocols":["ISO15118_20"],"services":["AC_DER_IEC"],"ac":{"charging_current_a":16,"phases":3}}

Publish this payload to ``m2e/patch_car`` and wait for its Accepted
``e2m/command_ack`` before plugging. For SAE DER use the service
``AC_DER_SAE``. The car's ``ac.der.iec_functions`` and the installation's
``sae_inverter_profile_path`` supply the DER profile. A rejected start transitions to ``Faulted`` with type
``Internal`` and message ``iso_start_charging rejected``; the reason is in the
module log.

Negotiated functions and received controls appear on
``e2m/der_negotiated_functions`` and ``e2m/der_control``.

The charger side needs two things before the car plugs in, which a SIL config
cannot express on its own and OCPP normally supplies:

- ``set_der_available`` with ``{"available": true}`` on the EvseManager
  ``evse`` implementation. Until it answers ``Accepted``, EvseManager offers
  neither AC DER service and the car's request finds no matching service.
  Advertising also needs a BSP that reports export capability, and
  EvseManager's ``iso15118_der_flavor`` picks whether IEC or SAE is offered.
- ``set_active_directives`` on the Evse15118D20 ``grid_support``
  implementation. For IEC the directives select the offered control functions,
  for example a ``WattPF`` directive offers ``WattCosPhiMode``; without one
  the SECC offers no DER control function. For SAE the default grid code
  withholds PermitService until an ``EnterService`` directive is relayed.
  Evse15118D20 relays a set pushed before AC_DER_SAE is advertised once it is.

With Evse15118D20, whose grid_support relay supplies no DSO setpoint, IEC
``e2m/der_control`` carries only ``flavor`` and ``source``.
``tests/core_tests/evctl_inproc_modes_test.py`` drives both flavors this way.

AC IEC: basic charge
~~~~~~~~~~~~~~~~~~~~

The basic AC helper requests 32 A on one phase. Its 22,080 W rating is
specified across three lines at 230 V. ``plug_in()`` returns after publishing
the plug command. Wait for ``Charging`` before checking energy transfer.

.. code-block:: python

    ctrl.start()
    ctrl.plug_in()
    assert ctrl.state_collector.wait_for_state("Charging", timeout=30)
    assert ctrl.state_collector.wait_for_soc_progress(timeout=30)
    ctrl.plug_out()
    assert ctrl.state_collector.wait_for_state("Unplugged", timeout=10)

.. code-block:: text

    reset_car {}
    wait for e2m/command_ack {"command":"reset_car","status":"Accepted"}
    patch_car {"protocols":["IEC61851"],"services":["AC"],"payment":["EIM"],"ac":{"max_current_a":32,"max_charge_power_w":22080,"charging_current_a":32,"phases":1}}
    wait for e2m/command_ack {"command":"patch_car","status":"Accepted"}
    plug              {}
    wait for e2m/state {"state":"Charging","substate":"Transfer"} and increasing SoC
    stop_session    {}
    wait for Done and EvDriverSim e2m/world_state reporting inlet_lock_state Unlocked
    unplug          {}

AC IEC: pause / resume
~~~~~~~~~~~~~~~~~~~~~~

``pause_session`` moves ``Charging`` → ``Paused`` directly, and
``resume_session`` returns to ``Charging`` with no BCB toggling: there is no
HLC to re-establish.

Separately and independently, a BSP duty cycle leaving the (7 %, 97 %) band
moves ``Charging`` → ``ChargingPwmPaused`` and back. That path is EVSE-driven
and rejects pause, resume, BCB and current commands with ``waiting for PWM``.

.. code-block:: python

    ctrl.start()
    ctrl.plug_in()
    assert ctrl.state_collector.wait_for_state("Charging", timeout=30)
    ctrl.pause_session()
    assert ctrl.state_collector.wait_for_state("Paused", timeout=10)
    ctrl.resume_session()
    assert ctrl.state_collector.wait_for_state("Charging", timeout=15)
    ctrl.plug_out()

.. code-block:: text

    reset_car {}
    wait for e2m/command_ack {"command":"reset_car","status":"Accepted"}
    patch_car {"protocols":["IEC61851"],"services":["AC"],"payment":["EIM"],"ac":{"max_current_a":32,"max_charge_power_w":22080,"charging_current_a":32,"phases":1}}
    wait for e2m/command_ack {"command":"patch_car","status":"Accepted"}
    plug              {}
    wait for e2m/state {"state":"Charging","substate":"Transfer"}
    pause_session   {}
    wait for e2m/state {"state":"Charging","substate":"Paused"}
    resume_session  {}
    wait for e2m/state {"state":"Charging","substate":"Transfer"}
    stop_session    {}
    wait for Done and EvDriverSim e2m/world_state reporting inlet_lock_state Unlocked
    unplug          {}

AC ISO 15118-2
~~~~~~~~~~~~~~

SLAC → V2G → Charging. Pass ``payment_type="EIM"`` or ``payment_type="Contract"``.

.. code-block:: python

    ctrl.start()
    ctrl.plug_in_ac_iso(payment_type="EIM")
    assert ctrl.state_collector.wait_for_state("Charging", timeout=60)
    ctrl.plug_out_iso()

.. code-block:: text

    reset_car {}
    wait for e2m/command_ack {"command":"reset_car","status":"Accepted"}
    patch_car {"protocols":["ISO15118_2"],"services":["AC"],"payment":["EIM"],"ac":{"charging_current_a":16,"phases":3},"session":{"departure_time_s":86400,"e_amount_wh":0}}
    wait for e2m/command_ack {"command":"patch_car","status":"Accepted"}
    plug              {}
    wait for e2m/state {"state":"Charging","substate":"Transfer"}
    stop_session    {}
    wait for Done and EvDriverSim e2m/world_state reporting inlet_lock_state Unlocked
    unplug          {}

DC ISO 15118-2: basic
~~~~~~~~~~~~~~~~~~~~~

``plug_in_dc_iso`` selects DC and the requested payment option. The car
uses its configured DC current and voltage limits.

.. code-block:: python

    ctrl.start()
    ctrl.plug_in_dc_iso(payment_type="EIM")
    assert ctrl.state_collector.wait_for_state("Charging", timeout=30)
    assert ctrl.state_collector.wait_for_soc_progress(timeout=30)
    ctrl.plug_out_iso()

.. code-block:: text

    reset_car {}
    wait for e2m/command_ack {"command":"reset_car","status":"Accepted"}
    patch_car {"protocols":["ISO15118_2"],"services":["DC"],"payment":["EIM"],"session":{"departure_time_s":86400,"e_amount_wh":0}}
    wait for e2m/command_ack {"command":"patch_car","status":"Accepted"}
    plug              {}
    wait for e2m/state {"state":"Charging","substate":"Transfer"}
    stop_session    {}
    wait for Done after SessionStopRes
    EvDriverSim forwards inlet_voltage stamped with its receipt time
    EvController requests unlock after board power-off and a sample acquired after withdrawal below 60 V in magnitude
    wait for EvDriverSim e2m/world_state reporting inlet_lock_state Unlocked
    unplug          {}

DC ISO 15118-2: EV-initiated pause / resume
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

ISO pause-from-EV (distinct from the AC PWM pause).

.. code-block:: python

    ctrl.start()
    ctrl.plug_in_dc_iso(payment_type="EIM")
    assert ctrl.state_collector.wait_for_state("Charging", timeout=30)
    ctrl.pause_session()
    assert ctrl.state_collector.wait_for_state("Paused", timeout=10)
    ctrl.resume_session()
    assert ctrl.state_collector.wait_for_state("Charging", timeout=60)
    ctrl.plug_out_iso()

DC ISO 15118-2: fault then recover
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Inject a fault mid-charge, then unplug, clear it and start another session.
EvDriverSim ``inject_fault`` accepts ``DiodeFail``, ``RcdError`` and
``CpErrorE``, as well as two inlet actuator failures. Send ``RcdError`` with
its required ``rcd_mA`` through the driver API.

.. code-block:: python

    ctrl.start()
    ctrl.plug_in_dc_iso(payment_type="EIM")
    assert ctrl.state_collector.wait_for_state("Charging", timeout=30)
    ctrl.inject_fault("DiodeFail")
    ctrl.plug_out(abrupt=True)
    assert ctrl.state_collector.wait_for_state("Unplugged", timeout=10)
    ctrl.clear_fault()
    ctrl.plug_in_dc_iso(payment_type="EIM")
    assert ctrl.state_collector.wait_for_state("Charging", timeout=30)

.. code-block:: text

    reset_car {}
    wait for e2m/command_ack {"command":"reset_car","status":"Accepted"}
    patch_car {"protocols":["ISO15118_2"],"services":["DC"],"payment":["EIM"],"session":{"departure_time_s":86400,"e_amount_wh":0}}
    wait for e2m/command_ack {"command":"patch_car","status":"Accepted"}
    plug              {}
    wait for e2m/state {"state":"Charging","substate":"Transfer"}
    inject_fault      {"type":"DiodeFail"}
    wait for Accepted from EvDriverSim
    unplug            {"abrupt":true}
    wait for Unplugged
    clear_fault       {}
    wait for Accepted from EvDriverSim
    reset_car {}
    wait for e2m/command_ack {"command":"reset_car","status":"Accepted"}
    patch_car {"protocols":["ISO15118_2"],"services":["DC"],"payment":["EIM"],"session":{"departure_time_s":86400,"e_amount_wh":0}}
    wait for e2m/command_ack {"command":"patch_car","status":"Accepted"}
    plug              {}

DC ISO 15118-20 (D20)
~~~~~~~~~~~~~~~~~~~~~

.. code-block:: python

    ctrl.start()
    ctrl.plug_in_dc_d20(payment_type="EIM")
    assert ctrl.state_collector.wait_for_state("Charging", timeout=60)
    ctrl.plug_out_iso()

.. code-block:: text

    reset_car {}
    wait for e2m/command_ack {"command":"reset_car","status":"Accepted"}
    patch_car {"protocols":["ISO15118_20"],"services":["DC"],"payment":["EIM"]}
    wait for e2m/command_ack {"command":"patch_car","status":"Accepted"}
    plug              {}
    wait for e2m/state {"state":"Charging","substate":"Transfer"}
    stop_session    {}
    wait for Done after SessionStopRes
    EvDriverSim forwards inlet_voltage stamped with its receipt time
    EvController requests unlock after board power-off and a sample acquired after withdrawal below 60 V in magnitude
    wait for EvDriverSim e2m/world_state reporting inlet_lock_state Unlocked
    unplug          {}

DC BPT (bidirectional, ISO-20)
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Bidirectional power transfer. ``bpt=True`` sends ``DEFAULT_BPT``;
discharge phases produce negative power in the ``SocIntegrator``.

.. code-block:: python

    ctrl.start()
    ctrl.plug_in_dc_d20(bpt=True)                       # or bpt={...}
    assert ctrl.state_collector.wait_for_state("Charging", timeout=60)
    assert ctrl.state_collector.wait_for_soc_progress(timeout=60)
    ctrl.plug_out_iso()

.. code-block:: text

    reset_car {}
    wait for e2m/command_ack {"command":"reset_car","status":"Accepted"}
    patch_car {"protocols":["ISO15118_20"],"services":["DC_BPT"],"payment":["EIM"],"dc":{"max_discharge_power_w":11000,"max_discharge_current_a":50,"discharge_target_current_a":30},"battery":{"discharge_min_soc_pct":20}}
    wait for e2m/command_ack {"command":"patch_car","status":"Accepted"}
    plug              {}

DC MCS (ISO-20)
~~~~~~~~~~~~~~~

For the Megawatt Charging System, select the MCS service and inlet.

.. code-block:: python

    ctrl.start()
    ctrl.plug_in_dc_d20(mcs=True)
    assert ctrl.state_collector.wait_for_state("Charging", timeout=60)
    assert ctrl.state_collector.wait_for_soc_progress(timeout=60)
    ctrl.plug_out_iso()

.. code-block:: text

    reset_car {}
    wait for e2m/command_ack {"command":"reset_car","status":"Accepted"}
    patch_car {"protocols":["ISO15118_20"],"services":["MCS"],"payment":["EIM"],"inlet":"MCS"}
    wait for e2m/command_ack {"command":"patch_car","status":"Accepted"}
    plug              {}

Declarative charging curve
~~~~~~~~~~~~~~~~~~~~~~~~~~

Run a piecewise current profile. ``play_charging_curve`` latches one
``patch_car`` carrying the whole curve; ``Charging::enter`` appends
its points to the ``CurvePlayer`` on transfer entry. Basic AC and ISO 15118-2 AC
apply each current to the board. DC applies it to the ISO charge-current request,
subject to battery taper and car and charger limits. ISO 15118-2 and DIN keep
the car's charge-current limit independent of the timed target. For ISO
15118-20 DC the curve sets the charge-current limit in Dynamic and Scheduled
control. Scheduled control also sends the target current. The phase flag applies to AC.
A positive ``ramp_ms`` interpolates to the requested current over that interval.
With ``loop=True``, the initial offset delays only the first pass. When the
last point fires, the first point of the next pass fires immediately. To
hold 8 A for two seconds at the end of each pass, for example, add a
second 8 A point two seconds after the first 8 A point.
ISO 15118-20 AC follows the EVSE's setpoint.

Latch the curve before plugging, then call ``plug()``. A complete ``plug_in_*``
helper resets the pending profile and would discard the curve.

.. code-block:: python

    ctrl.start()
    ctrl.play_charging_curve(
        points=[
            {"t_offset_ms": 0, "current_a": 8.0, "three_phases": False},
            {"t_offset_ms": 30000, "current_a": 16.0, "three_phases": False,
             "ramp_ms": 10000},
        ],
        loop=False,
        mode="AcIec",
    )
    ctrl.plug()
    assert ctrl.state_collector.wait_for_state("Charging", timeout=30)

Or run a built-in curve preset by name (see :ref:`EvDriverSim <everest_modules_handwritten_EvDriverSim>`):

.. code-block:: python

    ctrl.run_scenario("AcIecRampUp")
    assert ctrl.state_collector.wait_for_state("Charging", timeout=30)

Runtime current ramp
~~~~~~~~~~~~~~~~~~~~

Ad-hoc linear ramp to a new current over a window (valid where the EV owns
the setpoint, e.g. ``AcIsoBasic`` / AC IEC).

.. code-block:: python

    ctrl.start()
    ctrl.run_scenario("AcIsoBasic")
    assert ctrl.state_collector.wait_for_state("Charging", timeout=30)
    ctrl.ramp_to_current(target_a=8, three_phases=True, duration_s=5)
    assert ctrl.state_collector.wait_for_soc_progress(timeout=30)

.. code-block:: text

    set_charging_current  {"current_a":8.0,"three_phases":true,"ramp_ms":5000}

Fully scenario-driven
~~~~~~~~~~~~~~~~~~~~~

A preset patches the pending car, waits for acceptance, plugs and leaves the cable
mated after its final charging or stop step. The caller sends EvDriverSim
``unplug`` explicitly after safe unlock. Smallest
possible end-to-end driver:

.. code-block:: python

    ctrl.start()
    ctrl.run_scenario("DcIsoD20Basic")
    assert ctrl.state_collector.wait_for_state("Charging", timeout=60)

.. code-block:: text

    run_scenario    {"name":"DcIsoD20Basic"}

Subsystems
----------

RampInterpolator
~~~~~~~~~~~~~~~~

``ramp_step(ctx, now)`` interpolates from the starting current to the requested
current on each charging tick. It applies the result to AC board parameters
or the DC charge-current request and clears the ramp at its deadline.
Each ISO 15118-2 AC current update respects the latest EVSE ceiling while
the ramp continues toward its endpoint.
The SoC integrator runs after the ramp step.

SocIntegrator
~~~~~~~~~~~~~

On each tick while the power flow is ``Charging`` or ``Discharging``, AC
power is the applied current per phase times
``ac.nominal_voltage`` times the number of active phases. The car's
``ac.max_charge_power_w`` is a three-line rating. One active phase can
draw one third of that power. Discharge power is shared across the active
lines. An ISO 15118-2 single-phase selection limits both the board and the
energy calculation to one phase.

DC uses present voltage and current. Until a measurement arrives, the model
uses the car's voltage and current request, limited by the EVSE's advertised
current and power. A later limit replaces the previous value for that field.
The ISO worker applies the EVSE ceilings to the target current in each
charge-loop request. The EV advertises its own current and power limits
throughout, including when the EVSE offers zero power (ISO 15118-2:2014,
8.4.5.4.2, Table 55). The battery's current taper and discharge floor
still apply. Negative delivered power discharges the battery.

Internal battery integration adds ``power_w * tick_interval_ms / 3600000``
watt-hours. The EV publishes the resulting energy and SoC on ``e2m/ev_info``
and forwards SoC to the ISO session. The target hook and charge taper use
this same SoC.

CurvePlayer
~~~~~~~~~~~

``CurvePlayer`` plays the session's charging curve. On entry to ``Charging``,
the pending curve's points are appended for playback. The
``curve_timer_fd`` dispatches the next point into the car's event queue;
points fire in due-time order, with insertion order breaking ties. A looping
curve repeats its points until the session ends. ``reset_session_vars``
drops the pending points and loop, so playback cannot outlive its session.
Preset timing belongs to EvDriverSim and is independent of curve playback.

Command rejection
-----------------

``e2m/command_ack`` reports ``Rejected`` with a reason when the codec
rejects the payload or the state explicitly refuses the command. States
can also ignore an inapplicable command. For example, ``resume_session``
in ``AcBasic`` or ``NoCommonMode`` produces no acknowledgment. Commands
that confirm success publish ``Accepted`` on the same channel.

Reason strings include ``"module disabled"``, ``"no session active"``,
``"slac matching in progress"``, ``"negotiation in progress"``,
``"BCB toggling in progress"``, ``"session paused"``, ``"session stopping"``,
``"charger fault"``,
``"waiting for PWM"``.

Car lifetime
------------

The installation's ``car`` initializes the pending car at startup.
``patch_car`` and unplugged ``set_behaviors`` edits accumulate in arrival order.
A physical plug consumes that car as one snapshot. Charger restart and pause
keep it. Activation initializes the next pending car from the installation
profile. Unplug releases the active snapshot and preserves pending edits. ``reset_car`` drops all pending edits and
preserves a plugged car's active snapshot and runtime behaviors.

Tests
-----

C++ unit tests
~~~~~~~~~~~~~~

With ``BUILD_TESTING=ON``, the module registers two Catch2 executables.
``everest-core_EvController_tests`` exercises the production FSM and runtime,
including profile snapshots, pilot transitions, inlet interlocks, current limits,
SoC integration, ramps, curve playback and timer dispatch.
``everest-core_EvController_iso_session_tests`` links ``IsoSession`` to a fake
ISO controller to exercise session callbacks and worker lifetime.

.. code-block:: shell

    cmake --build build --target everest-core_EvController_tests everest-core_EvController_iso_session_tests
    ctest --test-dir build --output-on-failure -R '^everest-core_EvController_(iso_session_)?tests$'

Python test controller
~~~~~~~~~~~~~~~~~~~~~~

The ``evctl_test_controller`` fixture drives EvController and its paired EvDriverSim
by connector ID. Its ``state_collector`` reports connector 1. Start the fixture,
send the commands, then wait for the state or measurement the test needs.
For example, with ``config-sil-dc.yaml``:

.. code-block:: python

    import pytest

    @pytest.mark.everest_core_config("config-sil-dc.yaml")
    def test_dc_session(evctl_test_controller):
        evctl_test_controller.start()
        evctl_test_controller.plug_in_dc_iso(payment_type="EIM")
        assert evctl_test_controller.state_collector.wait_for_state("Charging", timeout=60)
        evctl_test_controller.plug_out_iso()

To use the installation profile, call ``plug_in_default_car()``. To assemble a
custom profile, call ``patch_car()`` or ``set_soc()`` and then ``plug()``.
The complete plug helpers reset any pending edits. For a particular state and
substate pair, inspect ``state_collector.state_reports``. ``query_state()``
requests a fresh report and returns the last name in its flat representation
or ``None`` on timeout. ``last_observed_state()`` reads the last name from
the cached reports.

SIL configurations
------------------

The shipped SIL and OCPP test configurations pair each car with its own
EvDriverSim. EvController's board support and optional inlet lock connect to
that driver. The driver's board support connects to YetiSimulator. For example:

.. code-block:: yaml

    active_modules:
      ev_manager:
        module: EvController
        connections:
          ev_board_support:
            - module_id: ev_manager_driver
              implementation_id: board_support
          inlet_lock:
            - module_id: ev_manager_driver
              implementation_id: inlet_lock
      ev_manager_driver:
        module: EvDriverSim
        connections:
          ev_controller:
            - module_id: ev_manager
              implementation_id: main
          ev_board_support:
            - module_id: yeti_driver
              implementation_id: ev_board_support
      yeti_driver:
        module: YetiSimulator
        config_module:
          connector_id: 1

See :ref:`everest_modules_handwritten_EvDriverSim` for the DC supply connection
and world API. The driver withholds the pilot at startup unless a connected kvs holds a plug.

Integration coverage
~~~~~~~~~~~~~~~~~~~~

With a built and installed test prefix, run the EvController core tests from
the repository root:

.. code-block:: shell

    . build/venv/bin/activate
    ./tests/run-tests.sh core -k evctl

The suites under ``tests/core_tests/`` use the SIL configurations named in
their pytest markers. ``EvControllerConfigAdjustment`` starts profile overrides
from the configured car, or from the manifest default if the config omits it.

.. list-table::
   :header-rows: 1
   :widths: 36 64

   * - Test file
     - Coverage
   * - ``evctl_car_profile_test.py``
     - Protocol, service and payment selection, basic AC fallback, voltage
       mismatch, target SoC, pilot triggers, lock faults and profile reset.
   * - ``evctl_ac_iec_test.py``
     - A bare plug, basic AC transfer and EV-commanded pause and resume.
   * - ``evctl_timing_override_test.py``
     - Scenario pause and resume offsets and rejection of an inapplicable override.
   * - ``evctl_curve_test.py``
     - AC current ramps, measured DC taper and looping DC current curves.
   * - ``evctl_battery_full_test.py``
     - Stop at target SoC and query state over MQTT.
   * - ``evctl_dc_iso2_test.py``
     - DC ISO 15118-2 charging, charger stop, EV pause and recovery after faults.
   * - ``evctl_d20_test.py``, ``evctl_bpt_mcs_test.py``
     - DC ISO 15118-20, bidirectional DC and MCS presets.
   * - ``evctl_inproc_d20_test.py``, ``evctl_inproc_modes_test.py``
     - In-process ISO 15118-20, ISO 15118-2 and DIN sessions, including DER,
       TLS and ISO 15118-2 Plug & Charge.
   * - ``evctl_config_adjustment_test.py``
     - Updating one DC field preserves the rest of the installation car.
