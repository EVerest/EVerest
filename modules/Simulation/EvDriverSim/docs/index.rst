.. SPDX-License-Identifier: Apache-2.0
.. Copyright Pionix GmbH and Contributors to EVerest

.. _everest_modules_handwritten_EvDriverSim:

EvDriverSim
===========

EvDriverSim simulates the world around an EvController in software-in-the-loop
(SIL). It connects the car to a simulated charging station, disconnects it, and
injects electrical faults. Hardware configurations leave it out: the physical
cable, pilot and electrical circuit drive those events.

Wiring
------

The car requires EvDriverSim's ``board_support`` implementation of
``ev_board_support``. EvDriverSim's single ``ev_board_support`` requirement
connects to YetiSimulator's EV board support implementation::

    EvController -> EvDriverSim/board_support -> YetiSimulator/ev_board_support

For example, the driver's configuration is:

.. code-block:: yaml

    ev_manager_driver:
      module: EvDriverSim
      connections:
        ev_controller:
          - module_id: ev_manager
            implementation_id: main
        ev_board_support:
          - module_id: yeti_driver
            implementation_id: ev_board_support

In DC SIL, connect the optional ``dc_supply`` requirement to the charger
connector's ``power_supply_DC`` implementation. While the pilot is passed,
the driver forwards each ``voltage_current`` sample, including repeated zero
readings after shutdown, on ``board_support.inlet_voltage`` with circuit
``DC``. ``power_supply_DC`` carries no acquisition time, so the driver
stamps each sample with its UTC receipt time. EvController requires a sample acquired after power withdrawal
to confirm discharge before unlocking.

With ``dc_supply`` unwired, the DC pins have no voltage source. While the car
is plugged in, EvDriverSim publishes 0 V DC on ``board_support.inlet_voltage``
every 500 ms, with the UTC acquisition time of each sample. Sampling stops
on unplug.

The car starts on the pilot and connects its ``ev_board_support``
requirement to module ``ev_manager_driver``, implementation ``board_support``.
The driver's ``ev_controller`` requirement connects to the car's ``main``
implementation of ``ev_manager``. The connected module id selects the
heartbeat, acknowledgment and intent topics.

In the shipped SIL configurations, each car has its own driver named
``<car module id>_driver``. For example, ``config-sil.yaml`` connects one
car and ``config-sil-two-evse.yaml`` connects two. The pilot starts withheld.

.. mermaid:: images/wiring.mmd

Pilot gate
----------

By default, the pilot starts ``Withheld``. At readiness, the driver commands
board CP A and publishes one ``Disconnected`` event to the car. While withheld,
board events, measurements and EV information are dropped, and the car's CP
commands do not reach the board. Diode and RCD commands pass through unless a
matching world fault is active, as described below. Other board commands are
forwarded unchanged.

``plug`` changes the gate to ``Passed`` and publishes A to the car. Board events,
measurements and EV information then pass through. ``unplug`` withholds the
pilot, commands board CP A and publishes ``Disconnected``.

With an optional ``kvs`` connection, the driver stores the plug state under
``ev_driver_sim.<module id>.plugged`` on every plug and unplug. After a
restart, readiness publishes ``Disconnected`` and then, if the stored state
is plugged, plugs again.

``plug`` while already passed is rejected with reason ``already plugged``.
``unplug`` while withheld is rejected with reason ``already unplugged``.
If the inlet is locked or its release is unconfirmed, the driver rejects
normal unplug with ``connector_locked``. The pilot remains passed.
Neither rejection sends a board command or a car event, including when CP E is
active.

EV inlet lock
-------------

EvDriverSim provides ``inlet_lock`` using the existing ``connector_lock``
interface. EvController's optional ``inlet_lock`` requirement connects to
it. The car owns lock timing and safe release. The driver owns the
mechanical latch and failure injection. Lock commands return immediately.
When feedback is enabled, the driver publishes ``Unlocked`` or ``Locked``
on ``inlet_lock.lock_state`` at startup and after actuation.
A lock command on an already-locked inlet publishes ``Locked`` again.
The driver reports mechanical ``inlet_locked`` separately in
``e2m/world_state``, and includes ``inlet_lock_state`` once feedback was sent.
While ``inlet_lock_no_feedback`` is active, ``inlet_lock_state`` is absent.

The installation setting ``inlet_lock_confirmation_delay_ms`` (default 0)
delays feedback after startup, change or an already-locked command.
The world fault ``inlet_lock_no_feedback`` suppresses feedback for timeout
testing while mechanical operations still execute. Normal unplug requires
published Unlocked feedback and is refused while it is active. Clearing it
publishes the current position after the delay. Unlock or forced removal
cancels older delayed Locked publications. Failures preserve mechanical
state and raise the corresponding ``connector_lock`` error. Successful unlock
publishes ``Unlocked`` with the configured delay.

Normal ``unplug`` is rejected with ``connector_locked`` while the inlet
is locked or its release is uncertain. The caller stops the car, awaits
safe unlocking, and retries. ``unplug`` with ``{"abrupt":true}`` forces
removal, reports ``AbruptUnplug`` in the world state, and sends a physical
disconnect. It clears mechanical mating without reporting a clean unlock.
The global EvController disconnect path still runs on actual removal.

``inject_fault`` accepts ``inlet_lock_fail_lock``,
``inlet_lock_fail_unlock`` and ``inlet_lock_no_feedback``. Under a fail fault,
the corresponding actuator command fails and keeps the mechanical state. ``clear_fault`` accepts an optional matching
``type`` and clears that failure and its interface error. It permits a later
retry without moving the latch. An empty ``clear_fault`` clears the active fault. A nonmatching type is an accepted no-op.

The charger-side lock logs commands. EvDriverSim checks the EV inlet latch.
See :ref:`YetiSimulator <everest_modules_handwritten_YetiSimulator>` for pilot,
diode and contactor feedback.

Unplug ownership
----------------

Only an explicit caller ``m2e/unplug`` action removes the simulated cable.
Presets, timers, watchdogs, failures, completed sessions and completed unlocks
leave it mated. On hardware, a real cable pull supplies the unplug event.
Python test helpers may enforce a timeout and call the unplug API, which is
test-code cleanup. No timed unplug field is supported in the world API.
Readiness can announce an initially absent pilot, which observes startup
state and removes no cable that was already mated.

World API
---------

Topics use the prefix ``everest_api/1/ev_driver_sim/<module id>/``. The API is
defined by its AsyncAPI specification,
``docs/source/reference/EVerest_API/ev_driver_sim_API.yaml``, rendered in the :doc:`EvDriverSim API reference </reference/EVerestAPI/ev_driver_sim_API>`.
Commands arrive on ``m2e/<command>``:

.. list-table:: Commands
   :header-rows: 1
   :widths: 20 35 45

   * - Command
     - Payload
     - Effect
   * - ``plug``
     - None
     - Pass the pilot and announce A.
   * - ``unplug``
     - ``{"abrupt":false}`` (default)
     - Require confirmed unlocked inlet, then disconnect. Abrupt forces removal with a fault.
   * - ``inject_fault``
     - ``{"type":"DiodeFail"}``
     - Set the board's diode failure flag.
   * - ``inject_fault``
     - ``{"type":"RcdError","rcd_mA":30.0}``
     - Set residual current in mA; a finite, nonnegative value is required.
   * - ``inject_fault``
     - ``{"type":"CpErrorE"}``
     - Command board CP E; the board's echo delivers E to the car.
   * - ``inject_fault``
     - ``{"type":"inlet_lock_fail_lock"}`` or ``{"type":"inlet_lock_fail_unlock"}``
     - Fail the matching actuator operation without moving the latch.
   * - ``inject_fault``
     - ``{"type":"inlet_lock_no_feedback"}``
     - Suppress lock_state feedback until cleared.
   * - ``clear_fault``
     - ``{}`` or ``{"type":"inlet_lock_fail_unlock"}``
     - Undo the active fault or clear the named inlet actuator failure.
   * - ``run_scenario``
     - ``{"name":"AcIecBasic","timing":{"stop_after_ms":1000}}``
     - Run a preset after the controller heartbeat; see Scenarios below.

``inject_fault`` also accepts an optional string ``message`` for the caller's
annotation. Only one fault can be active; a second injection is rejected.
Diode and RCD faults may be injected while unplugged and remain set across
unplug. Each world fault owns its board state until cleared. During DiodeFail,
car ``diode_fail`` commands are remembered without reaching the board; during
RcdError, the same holds for car ``set_rcd_error`` commands. Without a matching
world fault, these commands are forwarded and remembered. ``clear_fault``
restores the car's last remembered value, defaulting to ``false`` for the diode
and YetiSimulator's ``0.1`` mA for RCD current if the car has not commanded a value.
After forwarding car ``enable(false)``, the driver reapplies the active world
fault (including its injected RCD current) and then CP A if the pilot is withheld,
since disabling YetiSimulator resets its board state.

CP E injection while withheld is rejected with reason ``unplugged``. While CP E
is active, car CP commands are remembered and each command re-sends board CP E.
``clear_fault`` restores the latest car CP command. Unplug clears CP E because
the cable is gone, then applies the usual CP A and disconnection sequence.
YetiSimulator clears its E latch when commanded to A, B, C or D.

The board is the only source of E events; EvDriverSim does not synthesize them.
Each reassertion of E can produce another board echo, so the car may receive E
more than once while the fault is active.

YetiSimulator does not report forced F to the EV side. When the EVSE forces
``pwm_error_f``, YetiSimulator ignores an E command without latching the fault
or publishing an E event. The driver still accepts the injection and retains
the world fault, and until the board echoes E it re-sends E on every board
measurement. YetiSimulator keeps publishing measurements under F, so the
next measurement after F clears can apply E. A car CP command re-sends E as
well, and a car disable starts the wait for the echo again.

.. mermaid:: images/pilot_gate.mmd

The driver publishes:

* ``e2m/world_state`` at readiness and on every change, for example
  ``{"pilot":"Passed","fault":"DiodeFail","inlet_locked":false,"inlet_lock_state":"Unlocked"}``. The ``fault`` field is omitted
  when no fault is active.
* One ``e2m/command_ack`` publication attempt for every command, including
  malformed fault payloads.
  Accepted example: ``{"command":"plug","status":"Accepted"}``.
  Rejected example:
  ``{"command":"inject_fault","status":"Rejected","reason":"unplugged"}``.
* ``e2m/heartbeat`` as a JSON unsigned counter, starting at zero.

If publishing ``command_ack`` throws, the external MQTT callback logs the failure
and returns so later commands can be handled. The request retains its chosen
local state, whether accepted or rejected; an active scenario continues and a
terminal run remains terminal. The driver makes no retry or second acknowledgment.
A transport failure cannot guarantee that the acknowledgment reached the client.

The optional bridge communication check uses ``m2e/communication_check`` with a
JSON boolean, following the other EVerest API modules.

Plug, charge, unplug
--------------------

In this basic AC session the pilot gate passes the car's CP commands while
plugged. Power permission always goes to the board. Normal unplug follows a
stop and confirmed inlet release.

.. mermaid:: images/plug_charge_unplug.mmd

Scenarios
---------

``m2e/run_scenario`` takes ``{"name":"AcIecBasic","timing":{"stop_after_ms":1000}}``.
The ``timing`` object is optional. The driver refuses the request until it
has seen the selected EvController's heartbeat, while another preset is
pending or running, and while the pilot is already passed. Rejection publishes
both a Rejected ``command_ack`` with ``reason`` and a Rejected ``scenario_event`` with ``message``. Malformed payloads
produce a rejected acknowledgment; an unknown name cannot form a typed event.

Each preset merges its profile into the pending car. It sends no ``reset_car``.
It publishes ``patch_car`` to the car and waits for its
Accepted acknowledgment before attempting the initial plug. The pending wait
is armed before publication. The driver listens to the paired car's
``everest_api/1/ev_controller/<ev_controller module id>/e2m/command_ack`` topic
and ignores acknowledgments for other commands. A Rejected acknowledgment
fails the run with the car's reason. No acknowledgment within 10 seconds fails
the run with a timeout reason. Neither path passes the pilot.

The protocol has no request id. The single pending run owns the next
``patch_car`` acknowledgment; concurrent independent publishers of that
command to the same car cannot be correlated. A late acknowledgment after a
timeout can also be mistaken for a subsequent run's reply.

Timed offsets start when the driver receives patch acceptance, immediately
before it plugs. The configuration wait has its own 10 s deadline.
Intent steps use
``everest_api/1/ev_controller/<ev_controller module id>/m2e/<verb>``.
World steps use the same pilot and fault path as the driver's MQTT commands.
Internal steps do not produce command acknowledgments, so they cannot claim
a reply belonging to an external command.

Each preset patches the listed protocol and service, with EIM payment.
At acceptance the driver plugs. Times below are the default offsets in seconds.

.. list-table::
   :header-rows: 1

   * - Preset
     - Car patch
     - Timed actions
   * - ``AcIecBasic``
     - IEC61851, AC, 16 A, three phases
     - Stop at 30 s.
   * - ``AcIecPauseResume``
     - IEC61851, AC, 16 A, three phases
     - Pause at 30 s, resume at 60 s, stop at 120 s.
   * - ``AcIsoBasic``
     - ISO15118_2, AC, 16 A, three phases
     - Stop at 60 s.
   * - ``AcIsoD20Basic``
     - ISO15118_20, AC, 16 A, three phases
     - Stop at 120 s.
   * - ``DcIsoBasic``
     - ISO15118_2, DC
     - Finish the preset at plug. The car can keep charging.
   * - ``DcIsoD20Basic``
     - ISO15118_20, DC
     - Stop at 180 s.
   * - ``DcIsoPauseResume``
     - ISO15118_2, DC
     - Pause at 45 s, resume at 75 s, stop at 180 s.
   * - ``DcIsoBpt``
     - ISO15118_20, DC_BPT. Discharge up to 50 A and 11 kW, target 30 A, SoC floor 20 %.
     - Stop at 180 s.
   * - ``DcIsoMcs``
     - ISO15118_20, MCS service and inlet
     - Stop at 180 s.
   * - ``DiodeFailSmoke``
     - IEC61851, AC, 32 A, three phases
     - Inject DiodeFail at 15 s, clear at 20 s.
   * - ``AcIecRampUp``
     - IEC61851, AC, three phases, initially 0 A. Curve points at 2, 8 and 20 s from
       transfer start request 8, 16 and 32 A with ramps of 2, 2 and 4 s.
     - Stop at 60 s.
   * - ``DcIsoTaper``
     - ISO15118_2, DC. The curve requests 100, 50, 20 and 5 A at 0, 30, 60 and 90 s
       from transfer start. The last three requests ramp over 10, 10 and 5 s.
       The car and EVSE limits bound the delivered current.
     - Stop at 120 s.

The optional timing fields are ``pause_at_ms``, ``resume_at_ms``,
``stop_after_ms``, ``fault_at_ms`` and
``clear_fault_at_ms``. Values replace offsets from preset start. They must
be positive, apply to a phase that the preset contains, and preserve the
strict ordering of timed steps. Omitted fields retain their preset defaults.

``e2m/scenario_event`` carries ``name``, ``kind`` and optional ``message``.
Kinds are ``Started``, ``StepFired``, ``Finished`` and ``Rejected``.
An Accepted ``run_scenario`` command acknowledgment means the start was accepted
for processing; there is exactly one command acknowledgment publication attempt
per request, subject to the transport limit above.
The run may subsequently emit Rejected if configuration is refused, its
acknowledgment times out, or a world step fails. Rejected carries the reason
and cancels remaining steps. A failed step emits no StepFired, and a failed
run emits no Finished. Started means the car accepted the initial configuration
and the initial plug succeeded. A StepFired message names the successful world
step or published intent verb. Finished means all preset steps succeeded or
were dispatched as intents; it does not mean the car has finished charging.
For example, DcIsoBasic finishes immediately after configuring and plugging.
A rejected overlapping request leaves the original preset running.

Exceptions from scenario actions or event publication cancel the run. The driver
attempts to publish Rejected with the failed step, paired car and exception reason.
If rejection reporting also fails, it logs that reporting failure separately;
the run remains canceled and MQTT command handling continues. A failed world
operation is explicitly reported as ``world state may be partially applied``:
a transport exception cannot establish which board or car effects arrived.
The driver's gate and fault latches retain their last local state, so
``world_state`` is not confirmation of delivery after such a failure. The driver
does not retry or roll back side effects automatically. Recovery must explicitly
re-establish board and car state before another preset; local idempotency guards
still apply to world commands.

ScenarioRunner
~~~~~~~~~~~~~~

``main/ScenarioRunner.{hpp,cpp}`` contains the preset table and
``TimingResolver``. The module's scenario timer thread waits for each
absolute deadline, including the configuration timeout, on its state monitor.
A configuration acknowledgment wakes the timer to recalculate its deadline.
Callbacks execute under the same monitor as MQTT world commands, maintaining the pilot and fault ownership
rules. Late callbacks dispatch all due steps in order. A car session ending
or unplugging does not reset the driver timeline. Charging curves remain in
EvController's CurvePlayer and end with the car's session.

Configuration
-------------

.. list-table:: Module configuration
   :header-rows: 1
   :widths: 35 15 50

   * - Key
     - Default
     - Meaning
   * - ``heartbeat_timeout_s``
     - ``10``
     - Seconds without a controller heartbeat before the driver raises a fault.
   * - ``cfg_heartbeat_interval_ms``
     - ``1000``
     - Driver heartbeat interval; zero disables it.
   * - ``cfg_communication_check_to_s``
     - ``0``
     - Bridge communication check timeout; zero disables it.

   * - ``inlet_lock_confirmation_delay_ms``
     - ``0``
     - Delay from actuation or startup to publication, in milliseconds.
The driver subscribes to
``everest_api/1/ev_controller/<ev_controller module id>/e2m/heartbeat``.
If none arrives for ``heartbeat_timeout_s`` after readiness or the last
heartbeat, it raises ``generic/CommunicationFault`` ``EvControllerHeartbeat``
naming the controller id. The next heartbeat clears it. Keep the
EvController's ``cfg_heartbeat_interval_ms`` nonzero and below
``heartbeat_timeout_s``. A disabled heartbeat raises the fault for good, and
an interval at or above the timeout makes it flap.

Tests
-----

Configure with ``BUILD_TESTING=ON``, build ``everest-core_EvDriverSim_tests``,
and run ``ctest -R EvDriverSim --output-on-failure``. The Catch2 cases carry
``[evdriver]`` and cover the pure pilot gate, electrical faults and framework
adapter boundary, all 12 presets, timing overrides, heartbeat and overlap
gates, scenario events and the real module timer, without starting a broker or a SIL configuration.
