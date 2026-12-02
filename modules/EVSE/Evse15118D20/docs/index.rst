.. _everest_modules_handwritten_Evse15118D20:

.. ===================
.. Evse15118D20 Module
.. ===================

This module implements the SECC side of ISO 15118-20 charging, including both AC
DER services of ISO 15118-20 Amendment 1, ``AC_DER_IEC`` (Annex L) and
``AC_DER_SAE`` (Annex M), and a ``grid_support`` provider that accepts active DER
directives and raises grid alarms from EV-reported grid-event conditions.
It also offers ISO 15118-2 and DIN SPEC 70121 (see ``supported_ISO15118_2``
and ``supported_DIN70121``). DIN SPEC 70121 sends the EVSEID from EvseManager's
``evse_id_din`` (DIN SPEC 91286 as hexBinary, e.g. ``49A80737A45678``); when that
is empty the eMI3 ``evse_id`` is packed instead, which only works for ids made of
digits and ``*``, so an eMI3 id like ``DE*PNX*E12345*1`` is sent as ``0x00``.

TLS and SECC leaf certificates
==============================

ISO 15118-2 and ISO 15118-20 prescribe different TLS profiles that cannot be
served by one certificate:

* ISO 15118-2: TLS 1.2, ``TLS_ECDHE_ECDSA_WITH_AES_128_CBC_SHA256``, SECC leaf
  on ``secp256r1`` (``prime256v1``), no client certificate.
* ISO 15118-20: TLS 1.3, ``TLS_AES_256_GCM_SHA384`` /
  ``TLS_CHACHA20_POLY1305_SHA256``, SECC leaf on ``secp521r1`` or ``Ed448``,
  mutual TLS with the vehicle certificate.

The TLS version and cipher follow whatever the EV offers in its ClientHello
(unless ``enforce_tls_1_3`` pins TLS 1.3). To also present the right leaf,
install both SECC leaf certificates (with their keys) in the ``EvseSecurity``
SECC leaf directory -- or let OCPP provision them (``V2GCertificate`` and, on
OCPP 2.1, ``V2G20Certificate``; see the OCPP module documentation). The two
are the ``EvseSecurity`` leaf types ``V2G`` (ISO 15118-2 profile) and ``V2G20``
(ISO 15118-20 profile, ``secp521r1`` / ``Ed448`` key). The module fetches every
valid leaf of both types -- newest per issuing root -- and tags each chain by
its key: ``prime256v1`` leaves are presented on TLS 1.2 connections,
``secp521r1`` / ``Ed448`` leaves on TLS 1.3 connections, anything else on both.
Within a version the EV's advertised CA list (``certificate_authorities`` on
TLS 1.3, ``trusted_ca_keys`` on TLS 1.2) picks among the chains, so the two
leaves may chain to different sub-CAs or roots. When only one leaf is installed
it is presented on every connection as before; a warning is logged at startup
if a protocol is offered without a leaf on its mandated curve. The chain list
is rebuilt on every ``certificate_store_update`` event, so a renewed leaf of
either type is served from the next connection on without a restart.

For mixed ISO 15118-2 and ISO 15118-20 deployments, set
``iso15118_20_enforce_tls_1_3: true`` with ``ACCEPT_CLIENT_OFFER`` and
leave ``enforce_tls_1_3: false``. The policy applies to both AC and DC.
Protocol selection considers ISO 15118-20 only after TLS 1.3 or later has
been negotiated, as required by [V2G20-2356] and permitted by [V2G20-1521].
ISO 15118-2 remains eligible on plain TCP and TLS 1.2. The policy defaults
to false to preserve ISO 15118-20 over plain TCP or TLS 1.2 for lab bring-up;
those ISO 15118-20 sessions are not standard-conformant.

The two DER flavors are mutually exclusive per EVSE, so at most one is ever
advertised. EvseManager enforces that when it builds the energy transfer mode
set; see "DER flavor selection" below.

Network device
==============

``device`` names the interface the SECC listens on. The module watches it over
rtnetlink, so it does not have to exist when the module starts: the SDP server
is opened as soon as the device appears. A device that disappears (USB PLC modem
unplugged, driver reloaded) terminates the running session with
``DLINK_TERMINATE`` (or reports ``DLINK_ERROR`` when the link was ready but no
EV had connected yet) and closes the SDP server. The replacement device is
picked up again; its SDP server stays silent until SLAC reports the data link
ready again. With ``device: auto`` the first interface with an IPv6 link-local
address is used once at startup, so a PLC device that is missing then is not
waited for in that mode.

Plug and Charge
===============

Contract-certificate authorization is offered whenever EvseManager passes
``Contract`` in ``session_setup`` (``payment_enable_contract``). For ISO
15118-2 this is the ``Contract`` payment option; for ISO 15118-20 the SECC lists
``PnC`` next to ``EIM`` in ``AuthorizationSetupRes`` and issues the 128 bit
``GenChallenge`` ([V2G20-697]). The ``CertificateInstallationService`` flag
follows ``supported_certificate_service``.

An ISO 15118-20 ``AuthorizationReq`` with ``PnC`` is checked in this order:
session id, offered service ([V2G20-2209]), ``GenChallenge`` match
([V2G20-2565], ``WARNING_ChallengeInvalid``), header signature over
``PnC_AReqAuthorizationMode`` with the contract leaf key ([V2G20-1063];
``ecdsa-sha512`` with SHA-512 digests or Ed448 with SHAKE256 digests, r||s per
[V2G20-1000]; a failure is ``FAILED_SignatureError`` and ends the session), then
the contract chain. The chain is validated locally against the MO and V2G root
bundles of ``EvseSecurity`` (``get_verify_file``): validity window of every
element (``WARNING_CertificateExpired`` / ``WARNING_CertificateNotYetValid``),
the Annex B profile (secp521r1 or Ed448 keys, ``ecdsa-with-SHA512`` or Ed448
signatures, critical ``KeyUsage`` and ``BasicConstraints``, no
``ExtendedKeyUsage``, no extension outside Table B.9/B.10, ``CN`` = EMAID and
``O`` in the subject, CRL or OCSP pointer; ``WARNING_CertificateValidationError``)
and the trust chain. Annex B marks the key identifiers and the revocation
pointers critical where IETF RFC 5280 does not, so those extensions are decoded
and accepted; any other unknown critical extension still fails the chain. A
chain whose eMSP root is not installed is ``WARNING_eMSPUnknown`` unless
``central_contract_validation_allowed`` is set, in which case it is still handed
to the backend.

An accepted chain is published as ``require_auth_pnc`` (eMAID plus the PEM
chain) and answered ``OK`` / ``Ongoing`` until ``authorization_response``
arrives. While that poll is open the EV repeats the request unaltered apart from
the header timestamp ([V2G20-1582]) and a freshly computed header signature,
which is verified on every repetition; a changed request is a sequence error,
so a pending result can never be consumed by a different contract. The wait is
bounded by ``auth_timeout_pnc`` ([V2G20-2102]). If an ``EIM`` authorization is
still ``Ongoing`` when the 55 s ``V2G_SECC_Ongoing_Performance_Time`` expires,
the SECC answers the next authorization request with
``WARNING_EIMAuthorizationFailure`` and ``EVSEProcessing`` set to ``Finished``,
then ends the session ([V2G20-2102]). ``Accepted`` gives
``OK``, or ``OK_CertificateExpiresSoon`` when the leaf expires within 14 days
([V2G20-2218]), which keeps ``CertificateInstallationReq`` available so the EV
can install a fresh contract ([V2G20-2232]); a rejection maps the ``CertificateStatus`` onto
``WARNING_CertificateExpired``, ``WARNING_CertificateRevoked``,
``WARNING_CertificateValidationError`` (chain, signature, no certificate) or
``WARNING_GeneralPnCAuthorizationError`` (everything else, including
``ContractCancelled``, which has no code of its own in the -20 schema), and an
``AuthorizationStatus`` of ``Unknown`` onto ``WARNING_eMSPUnknown``. After a
``WARNING`` the EV may retry with another chain, switch to ``EIM`` or send a
``CertificateInstallationReq`` ([V2G20-1583]). Once authorized the eMAID and
contract certificate are fixed for the session ([V2G20-2702]) and survive a
pause ([V2G20-1844]).

``CertificateInstallationReq`` is accepted when the service was offered. The
SECC checks the validity period of every OEM provisioning chain element
(``WARNING_CertificateExpired`` / ``WARNING_CertificateNotYetValid``,
[V2G20-2203], [V2G20-2204]), verifies the header signature over
``OEMProvisioningCertificateChain`` against the OEM provisioning leaf
([V2G20-1548], ``FAILED_SignatureError``) and relays the raw request over
``iso15118_extensions`` with
``iso15118_schema_version`` ``urn:iso:std:iso:15118:-20:CommonMessages``. Until
``set_get_certificate_response`` arrives every repetition is answered ``OK`` /
``Ongoing`` ([V2G20-1972]); the backend's complete, CPS-signed
``CertificateInstallationRes`` then goes out verbatim, and its
``RemainingContractCertificateChains`` decides whether another
``CertificateInstallationReq`` is allowed ([V2G20-1973], [V2G20-1975]), while a
relayed ``WARNING_eMSPUnknown`` allows a further attempt ([V2G20-2224]). A
backend failure, timeout, or a response that is not a ``CertificateInstallationRes``
for this session is ``WARNING_NoCertificateAvailable`` ([V2G20-2207],
[V2G20-2225]). Algorithm profile and trust of the OEM provisioning chain are
the certificate provisioning service's job ([V2G20-1548] NOTE 2).

Not implemented: ``SupportedProviders`` in ``AuthorizationSetupRes`` (optional,
omitted), ``MeteringConfirmationReq`` on the multiplexed side stream, and the
OCPP 2.1 ``maximumContractCertificateChains`` / ``prioritizedEMAIDs`` /
``remainingContracts`` pass-through (the ``RemainingContractCertificateChains``
the EV sees is whatever the backend encoded).

DER grid support
================

This section describes both directive relays. The SAE negotiation, the default
grid code and the mid-session path are covered in "AC_DER_SAE grid code" below.

Active DER directives received via ``grid_support::set_active_directives`` are
stored and relayed to the EV per annex.

The IEC relay maps three curve families, ``VoltVar`` to ``VoltVarMode``,
``WattVar`` to ``WattVarMode`` and ``WattPF`` to ``WattCosPhiMode``, each as an
absolute-unit control curve; a type that appears twice is last-wins. Non-curve
directives (frequency, volt-watt, setpoint, ride-through) have no counterpart here
and are logged and skipped. Application is next-session-dynamic: a directive
arriving mid-session takes effect at the next V2G session. The DER transfer limits
advertised at each session's charge parameter discovery derive from ``ac_limits``.

The SAE relay maps the directive table onto the inert default grid code, so a
directive that leaves the set falls back to the shipped default rather than
lingering: ``HVMustTrip``, ``HVMayTrip``, ``HVMomCess``, ``LVMustTrip``,
``LVMayTrip``, ``LVMomCess``, ``HFMustTrip``, ``HFMayTrip``, ``LFMustTrip``,
``VoltVar``, ``WattVar``, ``FixedVar``, ``VoltWatt``, ``FixedWatt``,
``FreqDroop``, ``LimitMaxDischarge``, ``FixedPFAbsorb``, ``FixedPFInject`` and
``EnterService``.
``FixedPFAbsorb`` and ``FixedPFInject`` share the single ``ConstantPowerFactor``
element, so one wins and the other is shadowed. Each Annex M element takes one
writer: the lowest priority wins, array order breaks ties, and shadowed
directives are logged by id (unlike the IEC relay, which ignores priority). A
winner that fails validation frees its element for the next candidate. Only the
single-phase fields are written. ``LimitMaxDischarge`` is an approximation: the
percentage is clamped to 0..100 and rounded, not rescaled against the EV's
maximum discharge power. The mapped grid code reaches the next session and, after
validation, the running one; see "Mid-session updates" below.

The relay owns every unit and orientation conversion, so the library below it
knows nothing about OCPP:

- ``grid_support`` trip curves arrive in OCPP orientation, threshold on ``x`` and
  seconds on ``y``. The relay swaps them into the Annex M duration-first form
  (``x`` the duration in seconds, ``y`` the threshold) and sorts by duration per
  M.2.2.1.10 and M.2.2.1.11; two points sharing a duration reject the directive.
  HV/LV thresholds stay percentages of nominal (``PercentageV``) and HF/LF stay
  Hz, so no volt conversion happens.
- ``EnterService`` voltage bands and the VoltVar ``ReferenceVoltage`` pass through
  in volts, because AMD1 Table 1 gives them in volts and so does ``grid_support``.
- ``EnterService`` ``delay``, ``random_delay`` and ``ramp_rate`` pass through in
  seconds into ``EnterServiceDelay``, ``EnterServiceRandomizedDelay`` and
  ``EnterServiceRampTime`` (OCPP 2.1 ``EnterServiceType.rampRate``, AMD1
  Table 1). A negative or non-finite value rejects the directive, since AMD1
  Table 1 allows only values >= 0, and ``delay`` without ``ramp_rate`` rejects it
  per [V2G20-3365].
- The ``FixedVar`` setpoint sign is inverted into ``VarSetpoint``, and the
  ``FixedWatt`` setpoint sign into ``WattSetpoint`` (Table M.26, negative
  discharges). Each pair of sign conventions is opposed and [V2G20-3183]
  mandates the conversion.
- ``FixedWatt`` accepts only the active-power units ``PctMaxW`` and
  ``PctWAvail`` and a setpoint within -100..100 (AMD1 Table 94); anything else
  rejects the directive. It is an EVerest-only directive with no OCPP 2.1
  DERControl equivalent; see "Known gaps" for who can send it.
- The directive ``priority`` is forwarded into every written element that carries
  one; ``EnterService`` has none. A value outside the Annex M ``uint16`` range is
  omitted with a warning rather than wrapped.
- A curve with more than ten data points is rejected, never truncated: dropping
  points would silently reshape the grid code the operator asked for.

This module does not publish DER ``capability``; an empty one is expected for
AC_DER_IEC.

The DER control functions the EV supports are surfaced in
``ChargingNeeds.der_charging_parameters.ev_supported_dercontrol``, so the backend
learns what the EV supports without the EVSE guessing. For AC_DER_IEC they come
from what the EV negotiates during service selection; for AC_DER_SAE from the
``SupportedModes`` bitmap in the charge parameter discovery request
([V2G20-3409]). Constant watt is reported as ``FixedWatt``, which has no OCPP
counterpart and is left out of the OCPP ``evSupportedDERControl``. See "Known
gaps" for what a SAE session leaves out.

Discharge power limits follow ISO 15118-20 8.3.5.2.1: negative when the
``negative_bidirectional_limits`` config key is set, with nominal discharge power
set equal to maximum discharge power so nominal never exceeds maximum in
magnitude. That constraint is normative only for ``AC_DER_SAE`` ([V2G20-3228],
[V2G20-3229], Annex M); Annex L has no equivalent numbered requirement, so the IEC
path applies it defensively.

AC_DER_SAE grid code
====================

Negotiation
-----------

SAE negotiation is declare, enable, acknowledge. The EV declares its
``SupportedModes`` bitmap in the charge parameter discovery request. The SECC
masks it with ``SAE_MODE_BITMAP_MASK`` (``0x05FFFDFB``; bits 2, 9, 25 and 27 to 31
are unused by the specification and must be ignored), then sets the per-function
``Enable`` booleans inside ``DERControlCPDRes``, clearing every ``Enable`` whose
function the EV did not declare. There is no SECC-side mode bitmap; the ``Enable``
flags are the SECC's only expression channel.

The EV acknowledges in ``EnabledModes``. The charge loop compares that against the
modes the SECC enabled, not against the EV's declaration, masked with
``SAE_ENABLED_MODE_MASK`` to ignore unused bits and bits with no ``Enable`` in
``DERControlCPDRes``. A mismatch is not an error: no requirement makes the SECC
enforce the acknowledge, so it emits one latched warning naming the missing and
extra functions and continues.

The diagram shows which side owns each step, and where the mask and the
per-function gating sit relative to the response carrying them.

.. mermaid:: sae-der-negotiation.mmd

Default grid code
-----------------

``get_default_sae_der_control(nominal_voltage_v)`` returns a complete but
functionally inactive configuration: every ``enable`` and ``permit_service`` is
false. ``DERControlCPDRes`` and all its sub-elements are mandatory, so a SAE SECC
must emit a full grid code at charge parameter discovery or not offer the service
at all. An inert one keeps a station that was never given a grid code from
claiming one.

The volt-valued fields are derived from the nominal voltage passed in: the
enter-service window is 1.05 and 0.917 of nominal (AMD1 Table 1 gives both bands
in volts) and the volt-var ``ReferenceVoltage`` is the nominal itself. A
``FrequencyDroop`` carrying a zeroed over-frequency branch is present but
disabled, because Table M.33 obliges ``UnderFrequencyDroop`` whenever
``OverFrequencyDroop`` is absent, and that holds regardless of ``enable``. The
frequency bands remain the shipped 50 Hz-family values and do not follow the
nominal frequency.

The values are structurally valid, and the two mandatory curves per trip family
carry the schema minimum of two data points, so a SAE station is conformant
without any DSO directive.

Mid-session updates
-------------------

``DERControlCLRes`` updates parameters already sent in ``DERControlCPDRes``
([V2G20-3236]). Only ``EnterServiceCLRes`` is mandatory inside it, and only
``permit_service`` inside that. The other four blocks (``voltage_trip``,
``frequency_trip``, ``reactive_power_support_cl_res``,
``active_power_support_cl_res``) are emitted only when the grid code changed
since charge parameter discovery. Sending a conditional element unconditionally
is itself non-conformant, so the unchanged path clears them.

Change detection is keyed on ``DerSaeSetupConfig::revision``, a producer-owned
counter this module bumps only when the relay input changes: the
sorted directive ids with their ``received_at`` stamps, plus the nominal voltage
and frequency the mapping converts against. The session records the revision it
sent at charge parameter discovery and after each re-send, and compares that
against the installed config. ``der_control_update_time`` is the wall clock
``UpdateTime`` on the wire and nothing else; it is never compared, because a
timestamp changes on every construction while the counter changes only with the
content. A re-apply of an unchanged directive set, or an AC-limit re-derivation,
therefore does not re-dictate the grid code.

``RequiredDEROperatingMode`` and ``GridConnectionMode`` are handled per field and
independently of the revision: each is re-sent in the charge loop response only
when it differs from the value last sent to this EV and is left unset otherwise
([V2G20-3358] to [V2G20-3361]).

The path from a directive to the wire runs once ``AC_DER_SAE`` is advertised and
its limits are derived; otherwise ``apply_active_der_directives`` logs at info and
leaves the revision untouched. ``relay_sae_grid_code`` compares the relay input,
maps the set with ``map_active_directives_to_sae_der_control``, validates the
result with ``validate_sae_der_setup`` against the SAE DER limits and AC limits
held at that moment, stores it as the next-session setup and hands it to
``TbdController::update_der_sae_limits``. The controller pushes it into the
running session as a control event, where ``install_der_sae_setup_config``
validates it once more against the session's own limits before installing it. The
next ``DERControlCLRes`` then carries the four blocks, gated by the EV's declared
``SupportedModes`` like the discovery response, and the ``EnabledModes`` mismatch
warning re-arms. An invalid grid code is rejected with a warning at either stage.
A module-stage rejection leaves the previous revision dictated. A session-stage
rejection keeps the running session on its old grid code; the new revision is
still the next-session setup. The controller also guards a caller passing no
setup config: that withdrawal is logged once per withdrawal and does not reach
the running session, which keeps its grid code until it ends. This module never
withdraws; an empty directive set produces a new inert revision instead. The
relayed setup config outlives AC-limit re-derivations: the derivation seeds it
only while none is held or the held one is still the seed (revision 0).

.. mermaid:: sae-der-relay.mmd

Transfer limits and the voltage window
--------------------------------------

Unlike the IEC limits, the SAE limits do not derive from ``ac_limits`` alone. They
also use ``evse_max_reactive_power`` (from ``update_ac_parameters``) and the
nominal voltage from ``ac_setup_config``. The nominal voltage has no fallback:
until the AC parameters arrive it is unset and the service is withheld.

The advertised voltage window is the nominal voltage times 1.10
(``GridMaximumVoltage``) and 0.88 (``GridMinimumVoltage``). Both fractions must
stay in step with the first breakpoints of the library's default over- and
under-voltage must-trip curves (110 % and 88 %): those curves carry duration on x
and ``PercentageV`` on y, and the EV denormalizes the percentage against the base
voltage for the function, usually the nominal voltage advertised here. Changing
one side alone silently moves the EV's trip thresholds.

``PercentageV`` does not carry its base voltage on the wire. For trip thresholds,
the relay assumes the EV uses the advertised nominal as its base voltage; an EV
using a different function-specific base would interpret the same percentage
differently.

Service withdrawal
------------------

If ``ac_limits.nominal_frequency`` or the nominal voltage is not yet positive when
the DER limits are derived, the module logs an error naming the missing parameter
and leaves ``der_sae_limits`` unset, which makes the library strip ``AC_DER_SAE``
from the advertised services. Advertising a placeholder grid is worse than
withholding the service: the nominal voltage is the usual base for the percentage
voltage curves, so a guess moves those thresholds on a 277 V or 120 V site, and
the nominal frequency is advertised as the ``GridNominalFrequency`` the EV adopts
as the frequency of the grid it is connecting to.

The frequency-trip curves are separate. Their y unit is ``Hz``, so their
breakpoints are absolute and not scaled by ``GridNominalFrequency``. The shipped
default carries 50 Hz-family constants (51.5 and 52 Hz over-frequency must-trip,
47.5 and 47 Hz under-frequency, a 49.5 to 50.1 Hz enter-service band). Setting the
nominal frequency to 60 does not move them; a 60 Hz operator supplying a real setup
config must supply 60 Hz curve values with it.

The withdrawal is not permanent. The derivation re-runs whenever the supported
energy services, the AC limits or the AC parameters change, not only at
``ready()``, so a service withheld at boot is picked up once they arrive.

Reactive power sign convention
------------------------------

Absorption fields are advertised non-negative and injection fields non-positive,
per ISO 15118-20 AMD1 clause 8.3.5.2, which replaces Table 94 and binds both
annexes. All four reactive power limits are mandatory on the wire, so an absent or
zero EVSE capability yields explicit zeros rather than omitted elements.

Known gaps
----------

- A SAE session's ``ChargingNeeds`` omits the reactive-power limits. SAE var
  absorption and injection do not map onto the IEC charge and discharge reactive
  fields of ``types::iso15118::DERChargingParameters``, so those are left unset.
  The supported-modes bitmap, the four excitation fields and the optional session
  total discharge energy available do pass through.
- ``required_der_operating_mode`` and ``grid_connection_mode`` are re-sent per
  field in the charge loop response when they differ from the value last sent
  ([V2G20-3358] to [V2G20-3361]). Nothing in this module changes them after boot;
  the relay carries the current values through, so in practice both are dictated
  at charge parameter discovery only.
- Directive types with no Annex M target are logged once per applied set and
  skipped: ``FreqWatt``, ``WattPF``, ``ZeroCurrent``,
  ``OvervoltageFaultRideThrough``, ``UndervoltageFaultRideThrough``,
  ``MaximumLevelDCInjection``, ``DSOQSetpoint``, ``DSOCosPhiSetpoint``,
  ``PowerMonitoringMustTrip`` and ``Gradients`` exist in Annex L or in OCPP only.
- No producer in the tree sends ``FixedWatt``: OCPP cannot carry it, and
  OCPPmulti is the only caller of ``set_active_directives``. Each call replaces
  the whole active set, so a ``FixedWatt`` directive must come from the module
  that owns that set. One sent by a second module alongside OCPPmulti is
  overwritten by the next OCPP update, and ``ConstantWatt`` reverts to disabled.
- Table M.26 also allows ``WattSetpoint`` in percent of the EV's maximum
  configured apparent power; ``grid_support`` ``DERUnit`` has no such unit.
- The SAE relay writes the single-phase fields only; every ``_L2`` and ``_L3``
  counterpart stays unset.
- ``LimitMaxDischarge`` is approximated: ``pct_max_discharge_power`` lands in
  ``PercentageValue`` clamped to 0..100 and rounded, not rescaled against the
  EV's maximum discharge power.
- ``grid_support`` ``ramp_rate`` without ``delay`` has no Annex M target and is
  dropped at debug.

DER flavor selection
====================

The diagram answers "why is my station not advertising the DER service I
configured?". An AC DER service needs ``set_der_available`` asserted and an
export-capable EVSE before the ``iso15118_der_flavor`` config key picks the annex,
and SAE needs the AC parameters on top of that. The key defaults to ``NONE``, so
AC DER is opt-in even when availability is asserted.

Asserting availability does not require a wired ``grid_support`` provider. It
normally arrives from OCPP via a ``grid_support`` capability publish, but the SIL
configs assert it directly over MQTT with no provider wired, which advertises the
service while leaving the directive path inert.

.. mermaid:: sae-flavor-selection.mmd

SECC state machine
==================

The ISO 15118-20 state machine of the underlying library, with the four AC DER
states in place. Two things to take from it: the four AC DER states sit alongside
the plain AC and DC ones rather than inside them, and ``AC_DER_SAE`` charge
parameter discovery is the only charge parameter discovery state that can hand
control back to ``ServiceDetail``, which is how an EV that rejects the dictated
grid code restarts service selection.

Terminations that any state performs on a ``SessionStopReq`` or a sequence error
are omitted, since they end the session rather than move it to another state.

On a DC ``PowerDeliveryReq`` with ``Stop``, or any ``PowerDeliveryReq`` while a
shutdown is requested, ``current_demand_finished`` and ``dc_open_contactor`` are
published before the response, and the response is held
until ``contactor_closed(false)`` reports the power path off, for at most 1.4 s
(1.5 s performance time), then it is sent anyway with a warning. Side B is disabled
before the EV learns of it (IEC 61851-23:2023 Table CC.9, t103 before t104), and the
EV leaves state C as soon as it has the response, so this withdraws the power
permissive first (IEC 61851-23-3 Table CC.111, t103 before t105). An MCS board
support treats a C exit under a standing permissive as an emergency shutdown
(CC.4.3). The ISO 15118-2 and DIN 70121 engines hold their PowerDeliveryRes the same
way, for at most 3 s and 1.4 s. An emergency shutdown reported meanwhile answers the
held response FAILED at once.

Welding detection
-----------------

The same DC stop publishes ``welding_detection`` ``Started``. ``Finished`` follows on the
``SessionStopReq``, on a renegotiation (ISO 15118-2 ``ChargeParameterDiscoveryReq``
after the stop), on a failed response or on session teardown, also when the EV sends
no ``WeldingDetectionReq`` at all. In ISO 15118-20, ISO 15118-2 and DIN 70121 alike,
every ``WeldingDetectionRes`` is held until ``update_dc_present_values`` delivered two
values with ``welding_detection`` set after the request, for at most 1.4 s (1.5 s
performance time), concurrently with the wait for CP state B. This makes sure the
response reports the voltage source EvseManager selected for welding detection, measured
after the request (IEC 61851-23:2023 CC.6.3, CC.7.6.17, Table CC.9 t105 to t106): the
first value after the request can still be a measurement taken just before it, the
second was taken after it. With one value at the deadline the response carries it
(info), with none the last present voltage (warning). A request parked when the session
ends gets no answer.

In scheduled control mode, a ``PowerDeliveryReq`` with ``Start`` whose EV power
profile asks for more charge or discharge power than the selected schedule offers
in any slot it overlaps is answered with ``FAILED_EVPowerProfileInvalid``
([V2G20-478], [V2G20-1559]); time the schedule does not cover offers 0 W
([V2G20-1811]). Each profile entry may overlap the neighbouring slots by 5 s, for
an EV clock that is slightly off the SECC's; at least one second of every entry is
checked, so entries of 10 s or less are not exempt.

On an AC ``PowerDeliveryReq`` with ``Start``, ``ac_close_contactor`` is published
and the response is held until ``ac_contactor_closed(true)`` arrives
([V2G20-861]). If it does not arrive within ``ac_close_contactor_timeout_ms``
(default 1400 ms), counted from receipt of the request ([V2G20-858]), the
response is ``FAILED_ContactorError`` and the session stops ([V2G20-862]). That
window covers the EV switching to state C, which may take up to 250 ms
([V2G20-847]), as well as the contactor closing and reporting back. The default
keeps 100 ms of the 1.5 s performance time for sending the response.

The setting accepts 100 to 10000 ms. Only part of that range conforms to
ISO 15118-20 (Table 215, transport time of up to 250 ms per round trip):

.. list-table::
   :header-rows: 1

   * - ``ac_close_contactor_timeout_ms``
     - Effect
   * - up to 1400 (recommended)
     - Conformant. The response leaves within the 1.5 s performance time. Values
       below about 1000 ms leave the contactor too little time once the EV has
       taken its 250 ms to reach state C.
   * - 1401 to 1500
     - Not conformant. The response may miss the performance time but normally
       reaches the EV before its 2 s message timeout.
   * - 1501 to about 1750
     - Not conformant. The response misses the performance time and arrives close
       to the EV's 2 s message timeout, so some EVs abort first ([V2G20-438]).
   * - above about 1750, up to 10000
     - Not conformant. A conformant EV has usually timed out before the response
       arrives. Only useful with EVs that wait longer than the specification
       requires.

A value above 1400 logs a warning at startup.

A pause requested with ``pause_charging`` is sent as ``EVSENotification`` ``Pause``
with ``NotificationMaxDelay`` 60 s ([V2G20-1850]). In scheduled control mode it may
only be sent while the applied entry of the EV's power profile, from its latest
``PowerDeliveryReq``, is 0 kW ([V2G20-1198]): until then every charge loop response
goes out without it and the check is repeated. ``pause_notified`` is published once
the notification has gone out. In dynamic control mode the SECC has to bring the power
to 0 kW before asking ([V2G20-2115]); EvseManager does that before it requests the
pause.

.. mermaid:: d20-state-machine.mmd
