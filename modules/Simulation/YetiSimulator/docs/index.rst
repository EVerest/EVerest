.. SPDX-License-Identifier: Apache-2.0
.. Copyright Pionix GmbH and Contributors to EVerest

.. _everest_modules_handwritten_YetiSimulator:

YetiSimulator
=============

In SIL, EvseManager drives the charger side of YetiSimulator.
:ref:`EvDriverSim <everest_modules_handwritten_EvDriverSim>` connects the car
to its EV-side board support and controls physical plug and unplug.

Pilot and contactor feedback
----------------------------

An EV-side CP command for A, B, C or D updates the simulated car voltage
and clears the car's CP E latch. While the charger forces F, the simulator
remembers those settings and suppresses their EV-side echoes. It ignores
an EV-side E command during forced F. Otherwise, E latches the fault and
publishes an E event to the car.

With PWM running, the charger side detects a missing diode from mirrored
pilot voltages. A normal negative half-cycle, a CP short near 0 V or an
open pilot clears the detector's latch. Turning PWM off alone can leave
the diode fault latched.

The EV side reports the simulated relay through ``PowerOn`` and ``PowerOff``.
Withdrawing power permission requests a fresh report. If the relay is open, was
last reported open and CP is still C or D, the simulator defers the report.
Disabling the simulator opens the relay. The simulation thread still sends
a pending report or a final open edge while disabled. EvController uses
this feedback before releasing a powered inlet. DC inlet voltage in SIL comes from
EvDriverSim's optional DC supply connection.

The charger-side connector lock logs lock and unlock commands. EvDriverSim
models the EV inlet latch and publishes its feedback.
