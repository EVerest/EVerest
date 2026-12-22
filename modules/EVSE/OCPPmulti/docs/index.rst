.. _everest_modules_handwritten_ocppmulti:

.. *******************************************
.. OCPPmulti
.. *******************************************

This module implements and integrates OCPP within EVerest. It supports three protocol versions in a single module:
OCPP 1.6, OCPP 2.0.1 and OCPP 2.1. A connection to a Charging Station Management System (CSMS) can be established by
loading this module as part of the EVerest configuration. The module leverages libocpp, EVerest's OCPP library.

OCPPmulti is the OCPP module of EVerest. It replaces the separate ``OCPP`` (OCPP 1.6) and ``OCPP201``
(OCPP 2.0.1 / 2.1) modules, which were deprecated in 2026.10.0 and are no longer part of EVerest; see
:ref:`Migrate to the Combined OCPP Module <howto-ocpp-storage-migration>` for moving an existing deployment.

In this document, **OCPP 2.x** refers to OCPP 2.0.1 and OCPP 2.1 collectively.

Selecting the OCPP version
==========================

The protocol generation (OCPP 1.6 or OCPP 2.x) is selected by the module configuration parameter ``Mode``:

* ``Only1.6``: run OCPP 1.6.
* ``Only2``: run OCPP 2.x (the default).
* ``Prefer1.6`` / ``Prefer2``: currently behave exactly like ``Only1.6`` / ``Only2``. They are reserved for a
  possible future automatic fallback to the other protocol generation, which is not implemented yet.

The module starts the charge point stack of the selected generation at initialization; the generation is not
switched at runtime.

Within OCPP 2.x, the concrete version (2.0.1 or 2.1) is negotiated with the CSMS during the initial websocket
handshake: the charging station offers the versions as OCPP subprotocols in the ``Sec-WebSocket-Protocol`` header,
based on the device model variable **SupportedOcppVersions** of the **InternalCtrlr** component (a comma-separated
list of ``ocpp2.1`` and ``ocpp2.0.1`` in order of preference; by default both are offered). The CSMS selects one of
the offered versions and reports it in the handshake response, following the OCPP 2.1 Part 4 (JSON over WebSockets)
implementation guide.

📌 **Note:** It is planned that a device model variable listing the supported versions eventually replaces the
``Mode`` parameter. The idea is that all protocol versions, including OCPP 1.6 in combination with any OCPP 2.x
version, can then be advertised during the handshake, but only for a configurable timeout: if no initial websocket
connection succeeds within that time, the charging station falls back to either OCPP 1.6 or OCPP 2.x. This fallback
is required because authorization and offline behavior differ between the protocol generations, so the charging
station must settle on one of them to stay operational while no connection to the CSMS can be established.

Module configuration
====================

All configuration parameters of this module, including their defaults and descriptions, are listed in the generated
reference section of this page (taken from the module's ``manifest.yaml``). The OCPP 1.6-only parameters
(``ChargePointConfigPath``, ``UserConfigPath``, ``EnableLegacyConfigMigration``, ``Ocpp16KeyMappingsPath``,
``Ocpp16NetworkConfigSlot``) are described in context in the OCPP 1.6 configuration section below.

Message log directory
^^^^^^^^^^^^^^^^^^^^^

At startup, OCPPmulti creates ``MessageLogPath`` including any missing parent directories.
If the directory cannot be created, the module logs an error and continues starting.
File logging to that path will be unavailable while the path is inaccessible.

Renamed configuration keys
^^^^^^^^^^^^^^^^^^^^^^^^^^

Compared to the removed ``OCPP`` (1.6) module, two keys were renamed (the removed ``OCPP201`` module already
used the new names):

* ``PublishChargingScheduleIntervalS`` is now ``CompositeScheduleIntervalS``
* ``PublishChargingScheduleDurationS`` is now ``RequestCompositeScheduleDurationS``

Compared to the removed ``OCPP201`` module, ``CustomMrecErrorMapPath`` is replaced by
the experimental ``CustomErrorMappingPath``, which takes a file in a different format (see
:ref:`error reporting <handwritten_ocppmulti_error-reporting>`). An override ``"<error type>": "<techCode>"`` of the
old file becomes ``"<error type>": {"v2": {"tech_code": "<techCode>"}}``.

External websocket control via MQTT
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

If ``EnableExternalWebsocketControl`` is set to ``true``, the connection to the CSMS can be controlled externally via
these MQTT topics (the message payload is ignored):

* ``everest_api/ocpp/cmd/connect``: connect the OCPP websocket to the CSMS
* ``everest_api/ocpp/cmd/disconnect``: disconnect the OCPP websocket from the CSMS

This is intended for debug and testing purposes.

Network preparation via the system provider
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

If ``DelegateNetworkConfigurationToSystem`` is set to ``true``, the module asks the ``system`` provider to prepare the network
(**configure_network**) before every CSMS connection attempt and binds the websocket to the interface address the
provider returns; see :ref:`Network connection configuration <handwritten_ocppmulti_network-connection-configuration>`.
The provider must answer promptly (``NotSupported`` is acceptable). With the :ref:`system_API <everest_modules_system_API>`
module the external client must reply to ``e2m/configure_network``; a client that stays silent blocks every
connection attempt until the request times out, so the charge point never reaches the CSMS.

With the default ``false`` no request is sent and the connection is established directly (``IFace`` handling
included).

.. _handwritten_ocppmulti_device-model-component-configs:

Device model configuration via component configs
=================================================

The :term:`device model` is the primary entry point for configuring the OCPP stack of this module. It is built from
:term:`component config` JSON files located in the directory referenced by ``DeviceModelConfigPath`` (a relative path is resolved
against the ``OCPP201`` module's share directory, i.e. ``<prefix>/share/everest/modules/OCPP201/``, where the shipped
component configs are installed). The terms used for the device model are defined in the
:ref:`reference-ocpp-device-model-glossary`. The directory contains two subdirectories:

* ``standardized``: components and variables standardized by the OCPP specification. Usually untouched by
  integrators.
* ``custom``: components that are custom for a specific charging station. This is where integrators add or override
  components and variables.

The EVSE and Connector components come from the connected EVSE managers: the module registers them at runtime (see
below), so a custom component config does not need to define them. It can add variables that EVerest does not
register, such as ``DCInputPhaseControl`` for an EVSE. It must leave out the variables the module registers: the
module's registration of such a variable is rejected, and the conflict is logged as an error at every start (see
``FailOnDeviceModelConflicts``).

The standardized component configs are installed from
``lib/everest/ocpp/config/common/component_config/standardized``. The custom component configs in
``lib/everest/ocpp/config/common/component_config/custom`` are libocpp examples for a standalone use of libocpp and
are installed only with ``-DLIBOCPP_INSTALL_CUSTOM_COMPONENT_CONFIG=ON``. They define complete EVSE and Connector
components; installed next to this module, each variable of them that the module registers is a conflict.

Each JSON file describes one component and all of its variables:

* ``name``: the component name
* ``properties``: one entry per variable, each with

  * ``variable_name``: the OCPP variable name
  * ``characteristics``: ``dataType``, optional ``unit``, ``supportsMonitoring``, optional limits
    (``minLimit``/``maxLimit``, ``valuesList``)
  * ``attributes``: a list of attribute objects with ``type`` (``Actual``, ``Target``, ``MinSet``, ``MaxSet``),
    ``mutability`` (``ReadOnly``, ``WriteOnly``, ``ReadWrite``) and an optional ``value``

* ``required``: the list of variables that must be present

To configure a variable, specify the ``value`` of the attribute type you want to configure. Variables without a
configured ``value`` are only defined; their values are set at runtime. See the
:ref:`combined-module tutorial <tutorial-ocpp-combined>` for a worked component-config example.

On the first initialization, the component configs seed the SQLite device model database at
``DeviceModelDatabasePath``, using the schema migrations from ``DeviceModelDatabaseMigrationPath``. Changes made by
the CSMS at runtime are persisted in this database. To add a custom component, add another JSON config file; it is
applied and reported automatically.

OCPP 1.6 configuration: two supported paths
===========================================

Unlike the removed ``OCPP`` module, OCPP 1.6 in this module is backed by the device model as well. Two configuration paths are supported:

**(a) Legacy OCPP 1.6 JSON config.** The classic JSON configuration (``ChargePointConfigPath``, overlaid by
``UserConfigPath``) can still be used. It enters the device model via a one-time migration that is enabled by setting
``EnableLegacyConfigMigration`` to ``true``: on the first startup, while the device model database does not yet
exist, the legacy JSON (including the user config overlay) is migrated into the device model database. Once the
database is initialized, the migration is skipped and the legacy JSON is not read anymore.
``Ocpp16NetworkConfigSlot`` selects the NetworkConfiguration slot the OCPP 1.6 connection details (CentralSystemURI,
SecurityProfile, AuthorizationKey, HostName, ChargePointId) are migrated to; existing attribute values in the target
slot are overwritten, and ``0`` skips the migration of network connection details entirely.

**(b) Device model only.** OCPP 1.6 is configurable completely through the device model: with
``EnableLegacyConfigMigration`` left at ``false`` (the default), the device model is initialized only from the
component configs (``DeviceModelConfigPath``) and no legacy JSON is required. The OCPP 1.6 configuration keys are
served from the device model at runtime.

In both paths, the built-in mappings from OCPP 1.6 configuration keys to device model component/variable
combinations are documented in
`lib/everest/ocpp/config/v16_to_v2_mapping.md <https://github.com/EVerest/everest-core/blob/main/lib/everest/ocpp/config/v16_to_v2_mapping.md>`_.
The experimental ``Ocpp16KeyMappingsPath`` can point to a YAML file with custom mappings on top; it is applied both
when migrating the legacy JSON into the device model and when serving the device-model-backed configuration at
runtime. The key and the mapping file format may change without further notice, see
:ref:`howto-ocpp-storage-migration-custom-key-mappings`. Custom
mappings must not target the connection configuration (the ``NetworkConfiguration`` slots, the ``OCPPCommCtrlr``
network profile selectors, or the ``SecurityCtrlr`` connection fallbacks ``Identity`` and ``BasicAuthPassword``):
those are managed via the standardized OCPP 1.6 keys with their reboot/reconnect semantics, and an entry with such
a target is ignored with an error log. OCPP 1.6
keys without a standardized device model counterpart are kept in a dedicated ``OCPP16LegacyCtrlr`` component, whose
``NumberOfConnectors`` value is automatically patched to the actual number of connected EVSEs. An entry in the mapping
file for such a key, for example ``LightIntensity``, replaces its ``OCPP16LegacyCtrlr`` variable with a variable of
your component configuration, so that OCPP 1.6 and OCPP 2.x share the value; see
:ref:`Share an OCPP 1.6 key with your own OCPP 2.x variable <howto-ocpp-storage-migration-share-legacy-key>` for
the rules. This component is
required for OCPP 2.x operation as well: the device model is shared between all supported OCPP versions so that the
station can switch between OCPP 1.6 and OCPP 2.x seamlessly, which requires the full set of components for every
version to be present. If ``standardized/OCPP16LegacyCtrlr.json`` is absent from ``DeviceModelConfigPath``, a
built-in default schema for it is injected automatically.

.. _handwritten_ocppmulti_network-profiles-ocpp16:

Network connection profiles (OCPP 1.6)
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

In device-model-backed configuration, OCPP 1.6 sources its network connection profiles from the same per-slot
``NetworkConfiguration_<N>`` components as OCPP 2.x rather than from the single-URL legacy keys. The slot model,
the failover behavior, the runtime reconfiguration workflow and the few points where the two protocol versions
behave differently are described once in
:ref:`Network connection configuration <handwritten_ocppmulti_network-connection-configuration>`; what follows
here is only what is specific to OCPP 1.6.

``Ocpp16NetworkConfigSlot`` selects the slot the legacy migration writes into (default ``1``). It populates that one
slot (``CentralSystemURI`` → ``OcppCsmsUrl``, ``SecurityProfile`` → ``SecurityProfile``, ``AuthorizationKey`` →
``BasicAuthPassword``, ``HostName`` → ``HostName``, ``ChargePointId`` → ``Identity``), sets that slot's
``OcppInterface`` to ``"Any"`` unless the component config sets an explicit attribute ``value`` (a ``default``,
like slot 1's ``"Wired0"``, does not count and applies only when the slot is not migrated into), and points
``OCPPCommCtrlr/ActiveNetworkProfile`` at the slot. The target slot must be defined by the component configuration:
when no ``NetworkConfiguration_<N>`` component config exists for it, the network connection migration is skipped
with an error log, and when the slot is missing from ``NetworkConfigurationPriority`` (or its ``valuesList``), a
warning is logged and the migrated profile is not used until the priority is configured accordingly. The shipped
example configs cover the default slot ``1``, so a migrated legacy deployment connects as before with a single
profile on interface ``"Any"``; for any other slot, ship the matching component config and priority.

The migration also initializes the *confirmed* security profile (``SecurityCtrlr``/``SecurityProfile``) from the
legacy config's ``SecurityProfile``. Setups configured purely through the device model (no migration) that use
security profile ``0`` must set ``SecurityCtrlr``/``SecurityProfile`` to ``0`` in their component config, since the
shipped default is ``1`` and every profile below the confirmed one is pruned from the failover list.

A slot whose ``NetworkConfiguration_<N>.OcppVersion`` names any version other than ``"OCPP16"`` is ignored in OCPP
1.6 mode; leaving ``OcppVersion`` unset or setting it to ``"OCPP16"`` makes the slot usable. Runtime writes of
``OcppVersion`` are validated against the variable's ``valuesList``, so a custom component config must list
``OCPP16`` there for such a write to be accepted (the shipped slot configs do). The *active* slot is exempt from
this filter: when every listed slot is version-filtered (typically because the device model database was
previously used with OCPP 2.x, which writes back the negotiated version; OCPP 1.6 itself never writes
``OcppVersion``), the active slot still connects using the legacy single-profile connection settings instead of
leaving the charge point unable to connect. The same fallback applies when the active slot's profile is
incomplete; in OCPP 2.x an incomplete slot is simply skipped.

With ``DelegateNetworkConfigurationToSystem`` set to ``true``, the ``interface_address`` returned by the ``system`` provider's
**configure_network** *replaces* the static ``Internal``/``IFace`` configuration key when binding the websocket -
including clearing it when the provider answers ``Ready`` or ``NotSupported`` without an address, so ``IFace`` is
effectively not used on successful attempts. With the default ``false`` no configure_network round-trip is performed
and ``IFace`` binds the websocket as configured.

Who contributes to the device model
===================================

The :term:`component configuration` is one of five contributors, which all add to the device model at every start:

.. list-table::
   :header-rows: 1
   :widths: 25 45 30

   * - Contributor
     - What it adds
     - When
   * - :term:`component configuration`
     - The components and variables the integrator defines in the JSON files, with their characteristics, attributes
       and monitors
     - Read at every start
   * - libocpp
     - The availability states of the station, its EVSEs and connectors
     - Computed at runtime
   * - EVerest modules this module is connected to
     - The components EVerest provides: ``EVSE``, ``Connector``, ``ConnectedEV``, the DER controllers and others
     - Reported at startup and whenever a value changes
   * - Configuration service
     - One component per EVerest module whose configuration the OCPP module may read
     - Added at every start
   * - :term:`External owners <external owner>`
     - The components and variables that the modules connected to the ``device_model`` requirement register, such as
       the :ref:`ocpp_device_model_API <everest_modules_handwritten_ocpp_device_model_API>`
     - Registered at startup and at runtime, for as long as the owner holds them

All of it is part of the device model on both protocol paths and reachable through the ``ocpp`` interface; an OCPP
1.6 CSMS reaches only the keys that have a device model mapping. In OCPP 1.6 mode, ``monitor_variables`` on the
``ocpp`` interface does not report the values the module reports at runtime, such as ``Power``: the 1.6 path reports
only writes made through the OCPP stack or the ``ocpp`` interface. In OCPP 2.x mode every change is reported.

How the pieces are composed, in which order they arrive and what the database keeps:

.. toctree::
   :maxdepth: 1

   device_model

Integration in EVerest
======================

Libocpp fulfills a large amount of protocol requirements internally, but OCPP affects, controls, and monitors many
areas of a charging station's operation. The integration of libocpp with the other parts of EVerest is done by this
module via the interfaces it provides and requires.

📌 **Note:** The ``ocpp_1_6_charge_point`` interface (``main`` implementation) of the removed ``OCPP`` module is
NOT provided by this module. The ``ocpp_generic`` interface
covers the same functionality.

.. _handwritten_ocppmulti_control-from-outside-everest:

Control from outside EVerest
^^^^^^^^^^^^^^^^^^^^^^^^^^^^

The interfaces below are EVerest-internal: they are consumed by other modules
in the same EVerest configuration. To drive OCPPmulti from outside EVerest -
a web interface, a commissioning tool, a factory test rig, a vendor cloud
agent - add the :ref:`ocpp_consumer_API
<everest_modules_handwritten_ocpp_consumer_API>` module to the configuration.
It requires OCPPmulti's ``ocpp`` interface and republishes it on the EVerest
API MQTT surface, so the OCPP stack is controllable without writing an EVerest
module: device model access (and with it the whole configuration surface
described under `Configuration access`_), DataTransfer, and the stack state
OCPPmulti publishes. Its documentation and the generated API reference it
links to are authoritative for the exact commands, variables and payloads.

The API is part of the local channel, see :ref:`Configuration access
<handwritten_ocppmulti_configuration-access>`, and is not rate-limited or
authenticated by OCPPmulti; expose it accordingly. Its writes are subject to
the same validation as any other EVerest-side write, including the in-use
network configuration protection described under
:ref:`Network connection configuration
<handwritten_ocppmulti_network-connection-configuration>`.

Provides: auth_validator
^^^^^^^^^^^^^^^^^^^^^^^^

**Interface**: :ref:`auth_token_validator <everest_interfaces_auth_token_validator>`

Forwards authorization requests from EVerest to libocpp. Libocpp contains the business logic to either validate the
authorization request locally, using the authorization cache and local authorization list, or to forward the request
to the CSMS. This also covers the validation of Plug&Charge authorization requests.

Provides: auth_provider
^^^^^^^^^^^^^^^^^^^^^^^

**Interface**: :ref:`auth_token_provider <everest_interfaces_auth_token_provider>`

Publishes authorization requests from the CSMS (e.g. a **RequestStartTransaction.req** in OCPP 2.x or a
**RemoteStartTransaction.req** in OCPP 1.6) within EVerest.

Provides: data_transfer
^^^^^^^^^^^^^^^^^^^^^^^

**Interface**: :ref:`ocpp_data_transfer <everest_interfaces_ocpp_data_transfer>`

Provides a command to initiate a **DataTransfer.req** from the charging station to the CSMS.

.. _handwritten_ocppmulti_provides-ocpp_generic:

Provides: ocpp_generic
^^^^^^^^^^^^^^^^^^^^^^

**Interface**: :ref:`ocpp <everest_interfaces_ocpp>`

Provides an API to control the OCPP service and to set and get OCPP-specific data, independently of the active
protocol version.

.. _handwritten_ocppmulti_remote-start-validation:

Remote start validation
"""""""""""""""""""""""

.. warning::

   The remote start validation is currently **experimental**: the configuration keys
   ``RemoteStartValidationEnabled`` and ``RemoteStartValidationTimeoutMs``, the topics of the ``ocpp_consumer_API``
   module and the behavior described here may change without further notice. They are exempt from the stability
   guarantees and the deprecation period of the EVerest public API until promoted to stable (see
   :ref:`project-experimental-components`). The module logs a warning at startup when the validation is enabled.

Lets another module accept or reject a remote start of the CSMS (**RemoteStartTransaction.req** in OCPP 1.6,
**RequestStartTransactionRequest** in OCPP 2.x) before the charging station answers it. The validation is switched
on with the configuration key ``RemoteStartValidationEnabled``:

* ``false`` (default): remote starts are answered as before.
* ``true``: every remote start that passed the checks of the charging station itself (connector available, not
  reserved for another token, valid charging profile) is published as **remote_start_validation_request**. The
  request names the id token and the EVSE if the CSMS named one. A module answers with the command
  **remote_start_verdict** and the ``request_id`` of the request. Only on ``Accepted`` the charging
  profile is installed and the token is handed to the authorization. On ``Rejected`` the CSMS receives *Rejected*;
  in OCPP 2.x the reason given with the verdict is sent as ``statusInfo``, in OCPP 1.6 it is only logged.

With the validation switched on, a remote start is rejected with the reason ``ValidationTimeout`` whenever no
verdict arrives within ``RemoteStartValidationTimeoutMs``, also when no module listens. **remote_start_verdict**
returns ``false`` for a verdict that is not used: its ``request_id`` is unknown, it came too late, or the request
already has a verdict.

While a remote start waits for its verdict, the thread that handles messages of the CSMS is blocked: the charging
station handles no other message of the CSMS, including the responses to its own requests. The wait ends with the
verdict, at the latest after ``RemoteStartValidationTimeoutMs`` (100 to 500 ms, default 500).

For every remote start that was published for validation, **remote_start_result** reports what the CSMS was told,
with the ``request_id`` of the validation request. It is *Rejected* although the verdict was *Accepted* when the
verdict came too late or, in OCPP 2.x, when the charging profile of the request could not be stored. In OCPP 2.x it
is published after the response was handed over for sending, in OCPP 1.6 directly after the validation.

The :ref:`ocpp_consumer_API <everest_modules_handwritten_ocpp_consumer_API>` module forwards the request, the
verdict and the result for applications outside EVerest, on ``e2m/remote_start_validation_request``,
``m2e/remote_start_verdict`` and ``e2m/remote_start_result``. These topics are experimental. For such an
application the following applies in addition:

* It has to answer from state it already has. It must not send a command of the API, such as
  ``data_transfer_outgoing``, and wait for its reply before it sends the verdict: that reply cannot arrive while the
  remote start waits for its verdict.
* A command of the application that waits for the CSMS holds back the delivery of the application's further
  messages until it has returned, the verdict included. A remote start that has to be validated meanwhile is
  rejected.
* With a ``replyTo`` header on the verdict, the application is told whether the verdict was used.
* Neither the request nor the result is cached, so they cannot be queried with a ``get`` topic.
* The communication check of the API module has no influence on the validation: an application that is not running
  is noticed only by the timeout of each request.

Provides: session_cost
^^^^^^^^^^^^^^^^^^^^^^

**Interface**: :ref:`session_cost <everest_interfaces_session_cost>`

Publishes session costs received from the CSMS as part of the California Pricing whitepaper extension.

Requires: auth (1)
^^^^^^^^^^^^^^^^^^

**Interface**: :ref:`auth <everest_interfaces_auth>`

Typically fulfilled by the :ref:`Auth <everest_modules_Auth>` module. Used to apply authorization-related
configuration when configured and/or changed by the CSMS:

* **set_connection_timeout** (e.g. on a **SetVariables.req(EVConnectionTimeout)**)
* **set_master_pass_group_id** (e.g. on a **SetVariables.req(MasterPassGroupId)**)

Requires: charger_information (0-1)
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

**Interface**: :ref:`charger_information <everest_interfaces_charger_information>`

If connected, the module calls **get_charger_information** at startup and overrides the corresponding charging
station identity properties loaded from the configuration file(s).

Requires: data_transfer (0-1)
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

**Interface**: :ref:`ocpp_data_transfer <everest_interfaces_ocpp_data_transfer>`

If connected, **DataTransfer.req** messages from the CSMS are forwarded to this module, which can contain custom
handling logic.

Requires: display_message (0-1)
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

**Interface**: :ref:`display_message <everest_interfaces_display_message>`

Allows the CSMS to display pricing or other information on the display of the charging station
(**set_display_message**, **get_display_messages**, **clear_display_message**). Required for the California Pricing
whitepaper.

Requires: evse_energy_sink (0-129)
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

**Interface**: :ref:`external_energy_limits <everest_interfaces_external_energy_limits>`

Typically fulfilled by :ref:`EnergyNode <everest_modules_EnergyNode>` modules. Used to apply power or ampere limits
received from the CSMS via the SmartCharging feature (**set_external_limits**), one sink per EVSE plus one for EVSE
id 0 (the whole charging station). Limits become import limits, OCPP 2.1 discharge limits export limits and setpoints
are forwarded as setpoints. Per-phase values of an OCPP 2.1 period are summed up for W and collapse to the most
restrictive phase for A. See the energy management section below.

Requires: evse_manager (1-128)
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

**Interface**: :ref:`evse_manager <everest_interfaces_evse_manager>`

Typically fulfilled by the :ref:`EvseManager <everest_modules_EvseManager>` module. One connection represents one
EVSE. Commands used include:

* **get_evse** to get the EVSE id of each connection at startup
* **pause_charging** / **resume_charging** to control charging on CSMS request
* **stop_transaction** to stop a transaction (e.g. on a remote stop request)
* **force_unlock** to force the unlock of a connector on an **UnlockConnector.req**
* **enable_disable** to set the EVSE (in)operative, e.g. on a **ChangeAvailability.req** (called with OCPP's
  mid-range priority of 5000)
* **update_allowed_energy_transfer_modes** to apply energy transfer modes allowed by the CSMS
* **external_ready_to_start_charging** to signal that OCPP is ready
* **set_plug_and_charge_configuration** to apply the Plug&Charge configuration (e.g. on an **ISO15118Ctrlr**
  **SetVariables.req**)

Variables received include **session_event** (drives the state machine and transaction handling), **powermeter** and
**powermeter_public_key_ocmf**, **ev_info**, **hw_capabilities**, **supported_energy_transfer_modes**,
**waiting_for_external_ready** and **ready**.

**enforced_limits** provides the ``Current.Offered`` and ``Power.Offered`` measurands in all OCPP versions; they are
sent when the configured measurands of the meter values include them. A current limit without a power limit, the usual
case for AC charging, is reported as ``Power.Offered`` by multiplying it with the permitted phase count and the supply
voltage: the ``SupplyVoltage`` configuration key in OCPP 1.6, the ``SupplyVoltage`` variable in OCPP 2.x (230 V if
unset). The supply voltage is read when the limits change, so a changed supply voltage applies with the next changed
limit. OCPP 1.6 reports whole amperes and watts, rounded down.

**Transactions after a restart.** EvseManager publishes ``SessionResumed`` at startup for a transaction of the previous
run (see the EvseManager documentation on resuming transactions). It is followed either by ``TransactionFinished``, or
by ``TransactionResumed`` if the EV is still plugged in and EvseManager continues the transaction:

* OCPP 1.6 keeps transactions whose session ID arrived in ``SessionResumed`` before the module started, instead of
  queueing a **StopTransaction.req**. On ``TransactionResumed`` the connector reports ``Preparing`` again, sampled
  meter values are sent again, and the transaction ends with a **StopTransaction.req** carrying the original
  transaction ID. If libocpp did not keep the transaction, for example because its **StopTransaction.req** was already
  queued before the restart, the module logs an error and stops it with reason ``PowerLoss``.
* OCPP 2.x stores every transaction and restores it from its database, whatever the configuration, so that a
  transaction that is not resumed is ended with a **TransactionEvent.req** (``Ended``). On ``TransactionResumed`` the
  connector becomes ``Occupied``. Further updates and the final ``Ended`` carry the original transaction ID. If libocpp
  did not keep the transaction, because it could not be stored or the database was deleted, the module logs an error
  and stops the transaction with reason ``PowerLoss``, so that no energy is delivered that the CSMS does not learn
  about.

  * Connected with OCPP 2.1, or not connected yet: a
    **TransactionEvent.req** (``Updated``, trigger reason ``TxResumed``) is always sent (B13.FR.30, E17.FR.14). The
    transaction keeps the charging state stored before the restart, with two exceptions: it is ``SuspendedEVSE`` if
    EvseManager resumes it paused, for example without energy transfer or during the random delay, and ``Charging`` if
    it was paused by the EVSE before the restart and continues with energy transfer. Without a stored state, or with
    ``Idle``, it is ``EVConnected``. The event carries the latest meter value of the EVSE with context
    ``Interruption.End``. If EvseManager closed a signed meter record for the part before the restart, that record is
    added with context ``Interruption.Begin``, and the start record of that part, if there is one, with context
    ``Transaction.Begin``. Their value is the latest energy reading, as no energy flows during an outage; without a
    reading since the startup the records are left out. Unless ``TxCtrlr.AllowEnergyTransferResumption`` is ``true`` (it
    defaults to ``false``), EvseManager resumes the transaction paused, after an unexpected restart (E17.FR.12) as after
    a reset with resumption (B13.FR.25). ``TxResumed`` does not exist in OCPP 2.0.1: if the event was queued before
    the connection and the CSMS then selects OCPP 2.0.1, libocpp sends it with trigger reason
    ``ChargingStateChanged``, otherwise unchanged.
  * Connected with OCPP 2.0.1: the transaction continues as ``EVConnected``, reported with a
    **TransactionEvent.req** (``Updated``, trigger reason ``CablePluggedIn``) unless it was stored in that state. The
    CSMS learns about the resumption from this event and the charging state changes that follow.

  A restored transaction ends with trigger reason ``AbnormalCondition`` and the timestamp of ``TransactionFinished``,
  which is the time EvseManager was last alive. Its meter value is the reading after the restart, or none if the meter
  did not report one yet. The stop reason of EvseManager is kept unless it is ``PowerLoss``. If a stop was requested
  before the restart, for example by a **RequestStopTransactionRequest** or a reset of type ``Immediate``, that is the
  reason of the request (``Remote``, ``ImmediateReset``), and the trigger reason is that of the request as well
  (``RemoteStop``, ``ResetCommand``). For ``PowerLoss`` the stop reason is ``Reboot`` if the boot reason names a restart the station caused (a reset, a firmware update, a
  watchdog or a trigger), and ``PowerLoss`` if not (E17.FR.22). Once the events EvseManager published before the module
  started are processed, the module ends every restored transaction that no EvseManager reported, in the same way but
  with the current time and without a meter value.

  EvseManager decides whether a transaction is resumed after an unexpected restart (``resume_transaction_on_startup``,
  ``resume_transaction_max_outage_s``), before the CSMS is connected. The module therefore calls
  ``set_transaction_resumption_policy`` on every EvseManager when it starts, on every connection to the CSMS, and
  whenever ``TxCtrlr.ResumptionTimeout``, ``TxCtrlr.AllowEnergyTransferResumption`` or
  ``TxCtrlr.EnergyTransferResumptionRandomRange`` changes. Transactions are resumed only if ``ResumptionTimeout`` is
  greater than zero, after an outage of at most ``ResumptionTimeout`` (the lower of it and
  ``resume_transaction_max_outage_s`` applies), with energy transfer only if ``AllowEnergyTransferResumption`` is
  ``true``, and after a random delay of up to ``EnergyTransferResumptionRandomRange`` seconds (E17.FR.10 to E17.FR.13,
  E17.FR.18, E17.FR.20). EvseManager stores the policy with the transaction, so it applies at the next startup.

  OCPP 2.1 defines these variables. With OCPP 2.0.1 they apply in the same way, as an extension: OCPP 2.0.1 allows
  variables that it does not list, by agreement between the manufacturer and the CSMS operator (part 1, section 4.5).
  A station that shall continue charging after a restart needs ``AllowEnergyTransferResumption`` set to ``true``.
  ``InternalCtrlr.ResumeTransactionsOnBoot`` is deprecated and has no effect.

**Resets that keep transactions.** By default a reset ends all transactions before the system restarts, as OCPP 1.6
and 2.0.1 require. The transactions are kept and resumed after the restart with:

* OCPP 2.1: a **ResetRequest** of type ``ImmediateAndResume`` (B13). It is rejected unless ``TxCtrlr.ResumptionTimeout``
  is greater than zero (B13.FR.01). Each ongoing transaction is reported with a **TransactionEvent.req** (``Updated``,
  trigger reason ``ResetCommand``, B13.FR.04). A transaction that libocpp could not store cannot be resumed; it is
  stopped with reason ``ImmediateReset`` as for a reset of type ``Immediate``.
* OCPP 2.0.1, as a deviation from the specification: ``InternalCtrlr.ResumeTransactionsOnReset`` set to ``true``
  makes a reset of type ``Immediate`` behave like ``ImmediateAndResume``. It needs
  ``TxCtrlr.ResumptionTimeout`` greater than zero; otherwise the reset stops the transactions as usual.
* OCPP 1.6, as a deviation from the specification: the internal configuration key ``ResumeTransactionsOnReset`` set
  to ``true`` makes a **Reset.req** (``Hard`` or ``Soft``) keep the transactions; no **StopTransaction.req** is sent.
  The transactions are kept only when the module carries out the reset; if it does not, for example because it is
  shutting down, they are stopped as on any other stop.
  With OCPP 1.6 a **Reset.req** that arrives while an accepted one is still in progress is rejected.

Right after accepting the reset, the module calls ``prepare_resume_after_reset`` on every EvseManager, with
``allow_energy_transfer`` from ``TxCtrlr.AllowEnergyTransferResumption`` for OCPP 2.x and ``true`` for the 1.6
deviation. EvseManager pauses the energy transfer and keeps the transaction (B13.FR.03). An EvseManager that cannot keep
its transaction (no ``store`` connection), or that does not answer, gets ``stop_transaction`` with reason ``SoftReset``
for an OCPP 1.6 ``Soft`` reset and ``HardReset`` otherwise; the module waits up to 30 s for those transactions to end,
so that the stop is reported. It then waits until every EVSE that was charging reported its pause, which EvseManager
does once the relays are open. With OCPP 2.x it also waits until the CSMS acknowledged all transaction messages, the
``SuspendedEVSE`` updates among them; messages the CSMS has not acknowledged in time stay queued and are sent after the
restart. With OCPP 1.6 it does not wait for the **StatusNotification.req** with ``SuspendedEVSE`` to be acknowledged.
Both waits together take at most ``OCPPCommCtrlr.MessageTimeout`` (OCPP 2.x) or
``WaitForStopTransactionsOnResetTimeout`` (OCPP 1.6), or ``ResetStopDelay`` if that is longer. An EV that takes longer
to pause, which an ISO 15118-20 pause can, is cut off by the reset. The module waits at least ``ResetStopDelay`` before
it stops the OCPP connection and resets the system. If the reset fails before the OCPP connection is stopped, for
example because stopping it fails, the module calls ``cancel_resume_after_reset`` on every EvseManager, which returns
the pause to the state requested last. If only the system reset request fails, the OCPP connection is already stopped,
so the transactions stay paused and kept for the next start rather than delivering energy the CSMS does not learn about.
After the restart the transactions continue as described above if the EV is still plugged in. EvseManager unlocks the
cable once the reset is prepared (B13.FR.20). Not supported: resetting a single EVSE (``evseId`` in the request is
rejected), and the random delay of ``TxCtrlr.EnergyTransferResumptionRandomRange`` (E17.FR.18) after a reset.

**Known limitation: Inoperative scheduled before a restart.** A **ChangeAvailability.req** to ``Inoperative`` during a
transaction is answered with ``Scheduled`` and applies once the transaction has ended. If the station restarts before
that and the transaction is resumed, the request is not carried out as announced:

* OCPP 1.6 stores the requested availability when it accepts the request and applies it at startup. The EVSE is
  disabled right after the restart, which ends the resumed transaction with reason ``Other``.
* OCPP 2.x stores the requested availability only once it applies. The transaction is resumed, but the request is lost
  and the connector becomes ``Available`` after the transaction. The CSMS has to send the request again after the
  restart.

Requires: extensions_15118 (0-128)
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

**Interface**: :ref:`iso15118_extensions <everest_interfaces_iso15118_extensions>`

Shares data between ISO 15118 and OCPP, e.g. **set_get_certificate_response** to deliver the CSMS response for a
Plug&Charge EV contract certificate installation. Variables received include **iso15118_certificate_request** (to
trigger the corresponding request) and **charging_needs**.

Each mapped connection provisions an **ISO15118Ctrlr** component for the served EVSE. Its **Enabled** variable is
derived from the ``hlc_capable`` field reported by the serving :ref:`EvseManager <everest_modules_EvseManager>` via
**get_evse**, collapsed per EVSE by **any** of its connectors, since the session runs on whichever plug can carry it.
**Enabled** is provisioned ``ReadOnly``, so it states a static capability of the station rather than offering a CSMS
runtime control: a station with an extensions_15118 provider mapped but HLC switched off now reports ``false`` where
it previously reported a hardcoded ``true``. A provider mapped to an EVSE id the station does not serve is logged as
an error and provisions no **ISO15118Ctrlr** component for that id.

Requires: grid_support (0-128)
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

**Interface**: :ref:`grid_support <everest_interfaces_grid_support>`

This optional requirement connects the module to per-EVSE DER devices (inverter / grid-support hardware
abstraction) implementing the grid_support interface, exposing the OCPP 2.1 DER / grid-code functional block (block R).
DER is an OCPP 2.x-only feature: when the active protocol is OCPP 1.6, any wired grid_support connection is inert.
One connection represents one EVSE and is routed by its framework ``mapping``: the connection whose mapping names an
EVSE serves that EVSE. A connection without a mapping is a configuration error and is excluded from routing.

The module maintains a per-EVSE snapshot of the DER directives currently applied by the CSMS and pushes it to that
EVSE's connection through the **set_active_directives** command. When libocpp applies, schedules, clears, supersedes, or
expires a DER control, the snapshot is rebuilt and re-sent for every registered EVSE on its own connection.

At startup the module pre-provisions an ``ACDERCtrlr`` or ``DCDERCtrlr`` device-model component for every EVSE with a
wired grid_support connection, so no static device-model JSON is required for the DER controllers. Which of the two an
EVSE gets follows the charge mode the serving EvseManager reports through ``get_evse``. Both facts are static and
available before the device model is built, so the decision is made once, at provisioning.

The component is deliberately not derived from the EVSE's supported energy-transfer modes: those are published
asynchronously and are not waited on, so an EVSE whose modes had not arrived in time received no DER controller at all
for the lifetime of the process and answered every DER message ``UnknownComponent``.

The decision fails closed. An EVSE with no grid_support connection, or one whose EvseManager reports no charge mode,
gets no DER controller, and the reason is logged. Whichever component was *not* selected is forced to
``Available="false"`` and ``Enabled="false"`` after provisioning, since a component written by an earlier boot is
otherwise retained in the device-model database; the forcing only clears a persisted ``"true"``, so a CSMS-written
``"false"`` and its source survive an unwire/rewire cycle.

The device declares its inverter capability through the ``capability`` variable. The module stores the capability, writes
its config variables (``ModesSupported`` and the DC nameplate values) through the device model, and republishes the
current active directives filtered to the declared control types. If the device model rejects a capability re-report, the
module rolls back to the last accepted capability; an EVSE whose very first capability is rejected is unregistered.

The CSMS may write the ``Enabled`` variable (``ReadWrite``). Writing ``Enabled="false"`` makes the module push an empty
directive replacement set to that EVSE, so the device clears the EV's curves; writing ``Enabled="true"`` republishes the
filtered active set for that EVSE. A CSMS-written ``Enabled`` persists across reboots and is restored at boot. The
curve-clearing effect applies to an EVSE configured for the ISO 15118-20 ``AC_DER_IEC`` annex: the push itself always
happens, but the device's directive relay maps IEC control functions only, so nothing reaches a session running the
``AC_DER_SAE`` annex.

The device reports grid event faults through the ``alarm`` variable, forwarded to the CSMS as a **NotifyDERAlarm.req**.
Alarms raised before the backend has accepted a capability for any EVSE are buffered and delivered once the first
capability is accepted; if no capability is ever accepted, the buffered alarms are dropped. Capability and alarm updates
received before the charge point is initialized are queued and replayed once the charge point is ready.

In addition to enabling the DER device-model component, the module asserts DER availability to the matching EvseManager
via its **set_der_available** command, so that EvseManager can advertise an ISO 15118-20 AC DER energy transfer mode.
Which annex is advertised (``AC_DER_IEC`` or ``AC_DER_SAE``, or neither) is EvseManager's own
``iso15118_der_flavor`` config choice, not something OCPP selects; it defaults to ``NONE``, so asserting
availability alone does not advertise a DER service. If the device model rejects the capability, DER availability is
withdrawn instead.

The configuration parameter **GridSupportHeartbeatS** sets the interval (in seconds) at which the current active
directive set is re-sent for every registered EVSE. A value of ``0`` disables the heartbeat; the set is then sent only
when it changes.

Requires: reservation (0-1)
^^^^^^^^^^^^^^^^^^^^^^^^^^^

**Interface**: :ref:`reservation <everest_interfaces_reservation>`

Optional. If connected, reservation requests from the CSMS are handled via **reserve_now**, **cancel_reservation**
and **exists_reservation**; reservation status updates are received via the **reservation_update** variable. If not
connected, reservation requests from the CSMS are rejected.

Requires: security (1)
^^^^^^^^^^^^^^^^^^^^^^

**Interface**: :ref:`evse_security <everest_interfaces_evse_security>`

Typically fulfilled by the :ref:`EvseSecurity <everest_modules_EvseSecurity>` module. Used to execute
security-related operations and to manage certificates and private keys: installing, deleting and listing CA
certificates, updating and verifying leaf certificates, generating certificate signing requests, providing
certificate and key paths for TLS connections, and maintaining the OCSP cache.

Requires: system (1)
^^^^^^^^^^^^^^^^^^^^

**Interface**: :ref:`system <everest_interfaces_system>`

The :ref:`System <everest_modules_System>` module can be used to fulfill this requirement (note that it is not meant
for production use without modification). Used to execute and control system-wide operations triggered by the CSMS:

* **update_firmware** and **allow_firmware_installation** for firmware updates
* **upload_logs** for log upload requests
* **is_reset_allowed** and **reset** for reset requests
* **set_system_time** to apply the time communicated by the CSMS
* **get_boot_reason** for the boot notification at startup
* **configure_network** to prepare the network for a connection attempt on a network profile slot (see
  :ref:`Network connection configuration <handwritten_ocppmulti_network-connection-configuration>`); only called
  when ``DelegateNetworkConfigurationToSystem`` is ``true``; a provider without special network handling answers
  ``NotSupported``

The **log_status** and **firmware_update_status** variables are received to report the corresponding status
notifications to the CSMS, and **configure_network_status** (subscribed only when ``DelegateNetworkConfigurationToSystem``
is ``true``) reports the asynchronous outcome of **configure_network** requests.

.. _handwritten_ocppmulti_error-reporting:

Error reporting
===============

The ``enable_global_errors`` flag of this module is set in its manifest, so the module retrieves and processes all
errors reported by other modules in the same EVerest configuration.

Error reporting follows the Minimum Required Error Codes (MRECs, https://inl.gov/chargex/mrec/). The module maps
EVerest error types to MREC codes using a built-in mapping table shared by OCPP 1.6 and 2.x.

.. warning::

   ``CustomErrorMappingPath`` and the custom error mapping file format are currently **experimental**: the keys,
   fields, placeholders and overlay behavior may change without further notice. They are exempt from the stability
   guarantees and the deprecation period of the EVerest public API until promoted to stable (see
   :ref:`project-experimental-components`).

``CustomErrorMappingPath`` can point to a custom error mapping file, following
``lib/everest/ocpp_module_common/schemas/custom_error_mapping.schema.json``. Its keys are EVerest error types,
optionally refined by a sub type as ``<type>#<sub_type>``. The file is an overlay on the built-in mapping: every
error is first converted as described below, then the fields its entry sets replace the converted ones. The ``v16``
section overrides OCPP 1.6 fields and the ``v2`` section OCPP 2.x fields; every field an entry leaves out keeps its
built-in value, so without a file errors are reported exactly as described below. **evse_manager/Inoperative**
cannot be mapped; over OCPP 1.6 the errors that caused it can be reported as faults with their own mapping, see below.
How to write, configure and check such a file is described in
:ref:`Customize How Errors Reach the CSMS <howto-ocpp-custom-error-mapping>`.

A misconfigured file never stops the module. An entry that breaks the schema or uses an undeclared error type is
logged as a warning and ignored, so the built-in mapping applies to its errors. Unknown placeholders, text longer than
the OCPP field and, for OCPP 2.x, components or variables the device model does not contain are only warned about. A
missing or malformed file is ignored as a whole.

For both protocol generations, an EVSE is reported as **Faulted** while an error of the special type
**evse_manager/Inoperative** is active for it; this type indicates that the EVSE is not available for energy transfer.
The EVSE/connector an error is reported for is derived from the EVerest mapping of the error's origin; without a
mapping, or with EVSE 0, it is reported for the whole charging station (connector 0). The custom error mapping file
cannot change this. Errors that do not make the EVSE inoperative are reported without changing the connector status.
How errors are reported is version-specific.

OCPP 1.6
^^^^^^^^

Errors are reported via the error fields of additional **StatusNotification.req** messages. Each error is converted
as follows:

* If the EVerest error type has a built-in MREC mapping, ``errorCode`` is taken from that mapping,
  ``vendorId`` is set to the MREC vendor id, and ``vendorErrorCode`` carries the MREC techCode. The error message is
  written to ``info`` instead of ``vendorId``, truncated to 50 characters; if the error was raised without a message,
  ``info`` is omitted.
* Otherwise, if it maps to a standard OCPP 1.6 error code, ``errorCode`` is set accordingly and ``vendorId`` carries
  the error message (up to 255 characters).
* Otherwise, ``errorCode`` is ``OtherError``, ``info`` carries the error origin, ``vendorId`` the error message
  (up to 255 characters, the largest field), and ``vendorErrorCode`` a code derived from the EVerest error type
  (``info`` and ``vendorErrorCode`` are limited to 50 characters).

The ``v16`` section of the error's custom error mapping entry then replaces each of ``errorCode``, ``vendorId``,
``vendorErrorCode`` and ``info`` that it sets.

A connector is reported as **Faulted** exactly while **evse_manager/Inoperative** is active for its EVSE. An error
that makes the EVSE inoperative is called a blocking error below. The module config ``ReportInoperativeError``
selects how a blocking error and the **Faulted** status reach the CSMS:

* ``true`` (default): in two **StatusNotification.req**. One reports the blocking error with the status the connector
  had, the other reports **Faulted** with the fields of **evse_manager/Inoperative**.
* ``false``: in a single **StatusNotification.req**, which reports **Faulted** with the fields of the blocking error,
  including those of its custom error mapping entry. **evse_manager/Inoperative** is not reported. Errors are then
  held back for up to ``ErrorReportHoldTimeMs`` (default ``500``), see below.

In both cases every other error is reported in a **StatusNotification.req** of its own, with the status the connector
has at that moment.

The examples show the **StatusNotification.req** of a connector that is **Available** when its board support module
raises a ground fault and then an over-current, which are cleared in the same order. Both are blocking errors.

**ReportInoperativeError: true (default)**

.. list-table::
   :header-rows: 1
   :widths: 22 12 20 24 22

   * - Event
     - status
     - errorCode
     - vendorErrorCode
     - info
   * - Ground fault raised
     - Available
     - GroundFailure
     - CX002
     - message of the error
   * -
     - Faulted
     - OtherError
     - MREC2GroundFailure
     - caused_by:evse_board_support/MREC2GroundFailure
   * - Over-current raised
     - Faulted
     - OverCurrentFailure
     - CX004
     - message of the error
   * -
     - Faulted
     - OtherError
     - MREC2GroundFailure, MREC4OverCurrentFailure
     - caused_by:evse_board_support/MREC2GroundFailure
   * - Ground fault cleared
     - Faulted
     - OtherError
     - MREC4OverCurrentFailure
     - caused_by:evse_board_support/MREC4OverCurrentFailu
   * - Over-current cleared
     - Available
     - NoError
     -
     -

**evse_manager/Inoperative** is reported like any other error: ``errorCode`` is ``OtherError``, ``vendorId`` its
vendor id, ``vendorErrorCode`` its description, which lists the blocking errors, and ``info`` is ``caused_by:``
followed by the type of the earliest blocking error. When the blocking errors change, it is reported again with
status **Faulted** if that changes these fields. The two messages of one event can arrive in either order.

**ReportInoperativeError: false**

.. list-table::
   :header-rows: 1
   :widths: 22 12 20 24 22

   * - Event
     - status
     - errorCode
     - vendorErrorCode
     - info
   * - Ground fault raised
     - Faulted
     - GroundFailure
     - CX002
     - caused_by:evse_board_support/MREC2GroundFailure
   * - Over-current raised
     - Faulted
     - OverCurrentFailure
     - CX004
     - caused_by:evse_board_support/MREC4OverCurrentFailu
   * - Ground fault cleared
     - no message
     -
     -
     -
   * - Over-current cleared
     - Available
     - NoError
     -
     -

Each blocking error is reported once, with status **Faulted**. ``errorCode``, ``vendorId`` and ``vendorErrorCode``
are converted as described above, including the custom error mapping entry of the error. ``info`` is the ``info`` of
that entry if it sets one, and otherwise ``caused_by:`` followed by the type of the error, cut to the 50 characters of
the field. **evse_manager/Inoperative** is not reported.

What to know about the hold time ``ErrorReportHoldTimeMs``, which only applies while ``ReportInoperativeError`` is
``false``:

* The module learns which errors are blocking from the ``caused_by`` attribute of **evse_manager/Inoperative**, see
  :ref:`the EvseManager error handling <everest_modules_handwritten_EvseManager>`, which arrives after the error.
  Every error is therefore held back until **evse_manager/Inoperative** names it, and for the hold time at most.
  A blocking error is reported without waiting for the rest of the hold time; every other error reaches the CSMS
  later by the hold time.
* The hold time has to cover the delay between an error and the **evse_manager/Inoperative** it causes, which is one
  pass through the EvseManager. That takes a few milliseconds on a desktop and more on a loaded embedded target, so
  the default of ``500`` leaves a wide margin; the value can be set from ``1`` to ``5000``. A larger value only
  delays the errors that are not blocking. A blocking error that is named only after its hold time has passed is
  reported twice: first like any other error, then with status **Faulted**.
* An error that is raised and cleared within the hold time is still reported: with status **Faulted** if
  **evse_manager/Inoperative** names it, otherwise it is reported and cleared when the hold time has passed.
* **evse_manager/Inoperative** itself is only reported, as it is by default, if the module knows none of the errors
  it names when the hold time has passed, for example because they were raised before the module started. An error it
  names that becomes known later takes its place.
* ``MinimumStatusDuration`` delays every **StatusNotification.req** further and replaces a pending one by the next,
  so with several blocking errors only the last of them is reported while it is set.

When the OCPP service is started again after it was stopped, it takes over the errors that are active at that
moment, and the **StatusNotification.req** each connector sends after the **BootNotification.req** describes its
fault. An error that was raised and cleared in between is not reported.

OCPP 1.6 limitations: individual errors cannot be cleared selectively via **StatusNotification.req**, and, deviating
from MREC, simultaneous errors are reported in one message per error instead of a single semicolon-separated
message, because of the field length limits.

The ``info`` field has a second, unrelated use: reporting why a connector is suspended. See
:ref:`suspend reason reporting <handwritten_ocppmulti_suspend-reason-reporting>` below.

OCPP 2.x
^^^^^^^^

In contrast to OCPP 1.6, error information is not transmitted in **StatusNotification.req** (it is only sent with
status **Faulted** for the Inoperative case above). All other errors are reported via **NotifyEvent.req**, whose
**eventData** structure requires mapping each error to a component-variable combination:

* **ChargingStation**, without an EVSE, if the error origin has no mapping or is mapped to EVSE 0
* **EVSE** otherwise; when a connector is also mapped, its id is carried in the component's ``connectorId`` (the
  component name stays **EVSE**, a dedicated **Connector** component is not used yet)

The variable is set to **Problem**. A ``v2`` section of a custom error mapping entry can name another component and
variable, but the component's ``evse`` (EVSE id and ``connectorId``) always follows the EVerest mapping of the error's
origin. The only exception is the **ChargingStation** component, which is reported without an EVSE even when the
raising module is mapped to one. A component that needs an EVSE or connector, such as **EVSE** or **Connector**, is
only reported completely for errors of modules whose mapping provides them.

The remaining **eventData** properties are filled as follows:

* ``techCode`` is set to the MREC techCode if the EVerest error type has an MREC mapping, and to the EVerest error
  type itself otherwise.
* ``techInfo`` is set to the message of the EVerest error, truncated to 500 characters. If the error was raised
  without a message, the description of the error type is sent instead.
* ``severity`` is only reported when the ``v2`` section of the error's custom error mapping entry sets it, and only
  over OCPP 2.1. It is a static value per entry, unrelated to the severity the EVerest error is raised with.
* ``actualValue`` is ``"true"`` when the error is raised and ``"false"`` when it is cleared. The ``cleared``
  property is set accordingly.
* ``cause`` is only set for **evse_manager/Inoperative**. It is the ``eventId`` of the event that reported the first
  error named in its ``caused_by`` attribute, that is the earliest error that blocks charging, see
  :ref:`the EvseManager error handling <everest_modules_handwritten_EvseManager>`. The event that clears
  **evse_manager/Inoperative** carries the same ``cause``. ``cause`` only ever names an event the module reported: an
  error that is already cleared is named by the event it was raised with, and an error the module has not reported
  when **evse_manager/Inoperative** is raised is skipped in favour of the next one named. ``cause`` is left out if
  none of the named errors was reported, for example because **evse_manager/Inoperative** reaches the module before
  its cause, or because it names no cause.
* An update of **evse_manager/Inoperative**, which the EvseManager makes when the set of errors that block charging
  changes, is not reported: OCPP 2.x has no message for an event that changed. ``cause`` therefore names the earliest
  error that blocked charging when **evse_manager/Inoperative** was raised. The errors that block charging are
  reported as events of their own.

With the module config ``ReportInoperativeError`` set to ``false``, no **NotifyEvent.req** is sent for
**evse_manager/Inoperative**, neither when it is raised nor when it is cleared, because the errors that block charging
are reported as events of their own. **StatusNotification.req** still reports **Faulted** and the status that
follows it. ``ErrorReportHoldTimeMs`` is not used over OCPP 2.x. For a ground fault and an over-current, both blocking
charging:

.. list-table::
   :header-rows: 1
   :widths: 30 35 35

   * - Event
     - ReportInoperativeError: true (default)
     - ReportInoperativeError: false
   * - Ground fault raised
     - NotifyEvent (ground fault), NotifyEvent (Inoperative, ``cause``), StatusNotification Faulted
     - NotifyEvent (ground fault), StatusNotification Faulted
   * - Over-current raised
     - NotifyEvent (over-current)
     - NotifyEvent (over-current)
   * - Over-current cleared
     - NotifyEvent (over-current, cleared)
     - NotifyEvent (over-current, cleared)
   * - Ground fault cleared
     - NotifyEvent (ground fault, cleared), NotifyEvent (Inoperative, cleared, ``cause``), StatusNotification
       Available
     - NotifyEvent (ground fault, cleared), StatusNotification Available

What to know when setting ``ReportInoperativeError`` to ``false`` over OCPP 2.x:

* No event carries ``cause`` then, so the CSMS cannot tell from the messages which of several active errors blocks
  charging.
* **evse_manager/Inoperative** is still reported if it names no cause, so that the **Faulted** status always has an
  event that explains it.
* The ``eventId`` of an **evse_manager/Inoperative** that is not reported is not used by another event, which leaves
  gaps in the ``eventId`` sequence.

The ``v2`` section of the error's custom error mapping entry then replaces each of ``techCode``, ``techInfo``,
``severity`` and the component and variable names and instances that it sets. Since ``actualValue`` is always ``"true"`` or
``"false"``, an entry should name a boolean variable.

.. _handwritten_ocppmulti_error-placeholders:

Placeholders in custom error mapping texts
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

The ``vendor_id``, ``vendor_error_code`` and ``info`` (OCPP 1.6) and ``tech_code`` and ``tech_info`` (OCPP 2.x) fields of
a custom error mapping entry may contain ``${name}`` placeholders, which are replaced by fields of the reported EVerest
error:

.. list-table::
   :header-rows: 1

   * - Placeholder
     - Replaced by
   * - ``${type}``
     - Error type, for example ``evse_board_support/MREC3HighTemperature``
   * - ``${sub_type}``
     - Error sub type
   * - ``${message}``
     - Message the error was raised with
   * - ``${description}``
     - Description the error was raised with
   * - ``${vendor_id}``
     - Vendor id of the error
   * - ``${origin}``
     - Module id, implementation id and mapping of the raising module, as one string
   * - ``${origin_module}``
     - Module id of the raising module
   * - ``${origin_implementation}``
     - Implementation id of the raising module
   * - ``${evse}``
     - EVSE id of the raising module's mapping; empty without a mapping
   * - ``${connector}``
     - Connector id of the raising module's mapping; empty without a mapping or connector
   * - ``${severity}``
     - Severity the EVerest error was raised with: ``Low``, ``Medium`` or ``High``. Unrelated to the ``severity``
       field of the entry
   * - ``${state}``
     - ``Active``, ``ClearedByModule`` or ``ClearedByReboot``
   * - ``${timestamp}``
     - Time the error was raised, RFC 3339
   * - ``${uuid}``
     - Unique id of the error instance
   * - ``${trigger_value}``
     - Value the error was raised with, from the error's ``trigger_value``; empty when the error names none

Any other name, and a ``${`` without a closing ``}``, is warned about and sent as written. Substituted values are not
scanned for placeholders again. The character limits of the OCPP fields, 255 for ``vendorId``, 500 for ``techInfo`` and
50 for the others, apply after substitution, so the text around the placeholders should leave room for the values.

For example, ``"tech_info": "${severity} ${type} on EVSE ${evse}: ${message}"`` is reported as
``High evse_board_support/MREC3HighTemperature on EVSE 1: Temperature above limit``.

.. _handwritten_ocppmulti_suspend-reason-reporting:

Suspend reason reporting in OCPP 1.6
====================================

While a connector sits in **SuspendedEVSE**, the reason can change without the status changing: a user pause during an
energy shortage, or a fault raised on an already suspended connector. OCPP 1.6 has no field for that, so the reason set
is reported in the free-text ``info`` field of a further **StatusNotification.req**, reusing the field the error path
above writes.

The feature is off by default. Set the ``InternalCtrlr`` variable ``ReportSuspendedEVSEReasonChange`` (boolean,
ReadWrite, default ``false``) to enable it. It doubles as an OCPP 1.6 configuration key of the same name and is read on
every suspend event, so **ChangeConfiguration** takes effect without a restart.

With it enabled, a reason change on an already suspended connector emits one **StatusNotification.req** with ``status``
unchanged at **SuspendedEVSE**, ``errorCode`` **NoError** (or the most recent active error's code), and the reasons in
``info``: ``UserPause``, ``Error`` and/or ``NoEnergy``, comma joined. Repeats are suppressed, and an empty set omits
``info`` rather than sending an empty string. **TriggerMessage(StatusNotification)** reports the current reason when
no error is active.

Limitations:

* All energy-related causes collapse into the single ``NoEnergy`` value. A schedule limit, load balancing and a
  missing PV surplus are not distinguishable at the CSMS.
* ``SwitchingPhases`` shares the ``info`` field with the pause reasons, so a phase switch followed by a pause
  alternates between the two, one message per cycle.
* When a fault clears while the connector is paused, the notification carries the cleared error's ``info`` rather than
  the live pause reason; a **TriggerMessage(StatusNotification)** recovers it.
* Turning the variable off at runtime does not clear a reason already reported; the CSMS holds it until the connector
  leaves **SuspendedEVSE**.

Energy management and smart charging
====================================

Both OCPP 1.6 and OCPP 2.x define a SmartCharging feature profile that allows the CSMS to control or influence the
power consumption of the charging station. This module integrates the resulting composite schedules with EVerest's
energy management through the optional ``evse_energy_sink`` requirements (interface ``external_energy_limits``).

Each composite limit is communicated via a separate sink, including the composite schedule for EVSE id 0
(representing the whole charging station). For a charging station with two EVSEs, three modules implementing
``external_energy_limits`` need to be connected: one representing EVSE id 0 and two representing the actual EVSEs.
If at least one sink is connected, the module warns once at startup for every EVSE id without one; composite
schedules for those EVSE ids are not applied. Without any connected sink, external limits are skipped silently.

📌 **Note:** An EVSE mapping must be configured for each module connected via the ``evse_energy_sink`` connection, so
the module can identify which requirement to use when communicating the limits. See
:doc:`3-tier module mappings </explanation/tier-module-mappings>`.

Whenever charging profiles are added, changed or removed by the CSMS (and periodically, driven by
``CompositeScheduleIntervalS``), the module retrieves the composite schedules for all EVSEs from libocpp, publishes
them via the provided :ref:`ocpp_generic <handwritten_ocppmulti_provides-ocpp_generic>` implementation, and calls
**set_external_limits** on the respective sinks. ``RequestCompositeScheduleDurationS`` defines the duration of the
requested schedules starting now; it shall be greater than ``CompositeScheduleIntervalS``, otherwise time periods
could be missed. ``RequestCompositeScheduleUnit`` selects the unit (Amps or Watts) in which schedules are requested
and shared.

Certificate management
======================

Up to three leaf certificates are managed by the OCPP communication enabled by this module:

* CSMS client certificate (used for mTLS with security profile 3)
* SECC server certificate for ISO 15118-2 (TLS 1.2, ``prime256v1`` key; OCPP certificateType
  **V2GCertificate**)
* SECC server certificate for ISO 15118-20 (TLS 1.3, ``secp521r1`` key; OCPP 2.1 certificateType
  **V2G20Certificate**)

The two SECC certificates are distinct: ISO 15118-2 and ISO 15118-20 mandate incompatible key algorithms, so one
leaf cannot serve both protocol generations. Both are stored in the ``EvseSecurity`` SECC leaf directory and are
told apart by their key algorithm; their sub-CA certificates arrive with the signed chain in **CertificateSigned.req**
and their roots -- which may or may not be the same for the two -- are installed into the V2G root bundle via
**InstallCertificate.req** (``V2GRootCertificate``).

The subject of a SECC CSR is built from **ISO15118Ctrlr.CountryName** (C), **ISO15118Ctrlr.OrganizationName** (O)
and **ISO15118Ctrlr.SeccId** (CN), plus the domain component ``CPO`` for the -2 leaf (ISO 15118-2 Table F.2) or
``CSO`` for the -20 leaf (ISO 15118-20 Table B.5). The requested keyUsage is critical ``digitalSignature`` for the -2
leaf and critical ``digitalSignature, keyAgreement`` for the -20 leaf, as the same tables specify. ISO 15118-20 requires the -20 CN to be a SECCID per its
Annex C.3 (country code, operator ID, ``S``, controller ID, check digit; at least 39 characters); since one
``SeccId`` serves both leafs, use a SECCID for it.

In OCPP 2.x, 60 seconds after the first **BootNotification.req** has been accepted by the CSMS, the charging station
checks whether these certificates are missing or expire within 30 days and, if so, initiates a
**SignCertificate.req** towards the CSMS (a missing certificate is requested the same way as an expiring one, which
is how the initial certificate is provisioned). For the CSMS leaf certificate this is only done when security
profile 3 is used; for the ISO 15118-2 SECC leaf only when Plug&Charge is enabled via
**ISO15118Ctrlr.V2GCertificateInstallationEnabled**, which per OCPP 2.1 governs use cases A02 and A03 for both SECC
leafs; the ISO 15118-20 SECC leaf is additionally only maintained when the connection is OCPP 2.1, because a 2.0.1
CSMS does not know **V2G20Certificate**. Expiry is re-checked every 12 hours
(``V2GCertificateExpireCheckIntervalSeconds``); the two SECC leafs are checked and renewed independently, and
because only one **SignCertificate.req** may be outstanding, when both are due one is requested per check,
alternating which leaf goes first so that a leaf the CSMS never issues does not block the other. On OCPP 2.1 every
**SignCertificate.req** carries a ``requestId`` and a
**CertificateSigned.req** whose ``requestId`` does not belong to the outstanding request is rejected (A02.FR.24 /
A02.FR.26); a SECC leaf request also names the V2G root it shall be issued under in ``hashRootCertificate``
(A02.FR.27). Candidates are the installed V2G roots whose key algorithm matches the requested leaf (``secp521r1`` or
``Ed448`` roots for the -20 leaf, all others for the -2 leaf); among them the root of the installed leaf is named, or
the only candidate, and the field is omitted when neither identifies one. A **CertificateSigned.req** that omits
``certificateType`` is installed as the type of the outstanding request (the CSMS is only recommended to echo the
type). The CSMS can also trigger either request via **TriggerMessage.req** (``SignV2GCertificate`` /
``SignV2G20Certificate``). A newly installed SECC leaf is picked up by the ``Evse15118D20`` module without a restart
via the ``certificate_store_update`` event. In OCPP 1.6, the equivalent
functionality for the CSMS and ISO 15118-2 SECC certificates is provided via the OCPP 1.6 security whitepaper
extension and the Plug&Charge extension implemented via **DataTransfer.req** messages; the ISO 15118-20 SECC leaf is
not managed over OCPP 1.6.

In addition, the charging station periodically (by default every seven days) updates the OCSP responses of the sub-CA
certificates of the V2G certificate chain. The cached OCSP response can be used as part of the ISO 15118 TLS
handshake with EVs. An update is attempted at every startup and then on the periodic interval.

.. _handwritten_ocppmulti_configuration-access:

Configuration access
====================

OCPP configuration can be read, written and monitored through three channels:

- **CSMS**: via the OCPP protocol itself — ``GetVariables`` /
  ``SetVariables`` / ``SetVariableMonitoring`` in OCPP 2.x,
  ``GetConfiguration`` / ``ChangeConfiguration`` in OCPP 1.6.
- **EVerest modules**: require the ``ocpp`` interface and call
  ``call_get_variables`` / ``call_set_variables`` / ``call_monitor_variables``
  / ``call_monitor_and_get_variables``; subscribe ``event_data`` for monitor
  notifications.
- **External integrations** (web interface, configuration tools, vendor cloud
  agents): the :ref:`ocpp_consumer_API
  <everest_modules_handwritten_ocpp_consumer_API>` module, which republishes
  OCPPmulti's ``ocpp`` interface on the EVerest API MQTT surface. Every
  ``get_variables`` / ``set_variables`` / ``monitor_variables`` example in this
  section applies verbatim there; the payloads shown *are* the API payloads.
  Configuration access is only part of what it exposes; see
  :ref:`Control from outside EVerest
  <handwritten_ocppmulti_control-from-outside-everest>`, and its own
  documentation for the full surface and the transport details.

The two EVerest-side channels together are the *local channel*: the
integrator's own code in the charging station, trusted by OCPPmulti, as
opposed to the CSMS. On both, addressing and semantics are identical,
regardless of whether OCPP 1.6 or 2.x is active. The CSMS channel
uses whatever the active protocol version prescribes (configuration keys in
1.6, component/variable in 2.x); the rest of this section covers the local
channel.

Reading and writing (canonical form)
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

Read (``get_variables``):

.. code-block:: json

   {"items": [
     {"component_variable": {"component": {"name": "OCPPCommCtrlr"}, "variable": {"name": "HeartbeatInterval"}}}
   ]}

Write (``set_variables``):

.. code-block:: json

   {"variables": {"items": [
     {"component_variable": {"component": {"name": "OCPPCommCtrlr"}, "variable": {"name": "HeartbeatInterval"}},
      "value": "300"}
   ]}, "source": "webinterface"}

Results echo the requested ``component_variable`` and carry a status:
``Accepted``, ``RebootRequired`` (writes only; persisted; takes effect on next
(re)connect or reboot), ``Rejected``, ``UnknownComponent`` / ``UnknownVariable``,
or ``NotSupportedAttributeType``.

A variable that exists but has no value reads as ``Accepted`` with an empty
``value`` (OCPP 2.x B06.FR.13) and can be written, in both protocol modes. In
OCPP 1.6 mode, a custom-mapped key without a value appears in
``GetConfiguration.conf`` without a ``value``, and ``ChangeConfiguration`` can set it.
``NotSupportedAttributeType`` is reserved for an attribute type the variable does
not have. A write-only variable reads as ``Rejected`` (B06.FR.09), whether or not
it has a value.

The status is the whole answer: the reason codes the stack computes internally
(``PriorityNetworkConf``, ``NoSecurityDowngrade``, ``InvalidNetworkConf``, ...)
are **currently not** carried on this interface; its result has no ``statusInfo`` field,
in either protocol mode. A rejected write therefore has to be diagnosed from the
module log, which names the reason code and the offending component/variable.

``ReadOnly`` mutability constrains the CSMS, not the local channel: ``set_variables``
also writes ``ReadOnly`` variables of the component configuration, e.g.
``InternalCtrlr``/``ChargePointModel``, in both protocol modes. A variable that a
runtime owner registered is written through its owner, like the CSMS writes it,
and only when it is ``ReadWrite``: a module configuration view or DER ``Enabled``
is written, a ``ReadOnly`` one such as ``EVSE``/``Power`` is a value the owner
reports and is ``Rejected``, see
:ref:`How the device model is composed <everest_modules_handwritten_OCPPmulti_device_model>`.
In OCPP 1.6 mode, keys whose value the stack computes stay
``Rejected``, e.g. ``NumberOfConnectors``, ``SupportedFeatureProfiles`` or
``SupportedMeasurands``. ``CentralSystemURI`` is one of them: change the CSMS URL
through ``NetworkConfiguration``/``OcppCsmsUrl`` of a slot that is not in use, as in
OCPP 2.x. Most ``ReadOnly`` values are only read at boot or on (re)connect, so an
accepted write takes effect then.

The CSMS remains bound by ``ReadOnly``: a ``ChangeConfiguration.req`` for a
``ReadOnly`` key is ``Rejected``. ``CentralSystemURI`` is always ``ReadOnly`` in
OCPP 1.6 mode, and OCPP 1.6 has no ``SetNetworkProfile``, so a 1.6 CSMS cannot
change the CSMS URL.

Addressing rules:

- Standard OCPP 2.x variables: their standard component (``OCPPCommCtrlr``,
  ``SecurityCtrlr``, ...). Works for the same datum in both protocol modes.
- 1.6-only/vendor keys: component ``OCPP16LegacyCtrlr``, variable = key name,
  unless the mapping file replaces the mapping of the key (see below).
- Custom-mapped keys (station-specific YAML): the mapped component/variable
  from the mapping file.
- The deprecation warning emitted for legacy requests names the canonical
  address for each key in use — the simplest migration discovery mechanism.

.. _handwritten_ocppmulti_network-connection-configuration:

Network connection configuration
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

Connection settings live in network profile **slots**: one
``NetworkConfiguration`` component per slot, addressed with the slot number as
component ``instance``, plus
``OCPPCommCtrlr``/``NetworkConfigurationPriority`` - a comma-separated, ordered
list of the slots to try. Slots are set up in the component configuration and can be changed at runtime through this API. Both
protocol versions read this same representation, so everything below applies to
OCPP 1.6 and 2.x alike; the handful of behavioral differences is collected at
the end of this section.

Setting up slots
""""""""""""""""

Which slots exist is decided by the component configuration: ship one
``NetworkConfiguration_<N>.json`` per slot and list every usable slot in
``NetworkConfigurationPriority`` - both in its value (or default) and in its
``valuesList``, which gates runtime priority writes. The shipped configuration
contains two slots as an example; provide as many as your setup needs. A
typical setup is slot 1 on a cellular modem (``OcppInterface`` ``"Wireless0"``
plus APN settings) with slot 2 as a wired fallback (``"Wired0"``).

A slot is only usable once its profile is complete: ``OcppCsmsUrl``,
``SecurityProfile``, ``OcppInterface``, ``OcppTransport`` and ``MessageTimeout``
are all mandatory, and a slot missing any of them is skipped. ``Identity`` and
``BasicAuthPassword`` are optional per slot: when empty, the ``SecurityCtrlr``
global of the same name is used (B09.FR.16). The example
``NetworkConfiguration_1.json`` carries defaults for everything except the URL
(``SecurityProfile`` ``1``, ``OcppInterface`` ``"Wired0"``, ``OcppTransport``
``"JSON"``, ``MessageTimeout`` ``30``), so slot 1 only needs an
``OcppCsmsUrl``; ``NetworkConfiguration_2.json`` deliberately carries no
defaults for the mandatory fields, so each of them must be set explicitly - in
the component config or at runtime.

.. list-table::
   :header-rows: 1

   * - Setting
     - Component
     - Variable
   * - CSMS endpoint URL
     - ``NetworkConfiguration`` / instance ``<slot>``
     - ``OcppCsmsUrl``
   * - Security profile (0–3)
     - ``NetworkConfiguration`` / instance ``<slot>``
     - ``SecurityProfile``
   * - Network interface
     - ``NetworkConfiguration`` / instance ``<slot>``
     - ``OcppInterface``
   * - Transport and message timeout
     - ``NetworkConfiguration`` / instance ``<slot>``
     - ``OcppTransport``, ``MessageTimeout``
   * - Basic-auth password (AuthorizationKey)
     - ``NetworkConfiguration`` / instance ``<slot>``
     - ``BasicAuthPassword`` (write-only)
   * - Charge point identity
     - ``NetworkConfiguration`` / instance ``<slot>``
     - ``Identity``
   * - OCPP version of the profile
     - ``NetworkConfiguration`` / instance ``<slot>``
     - ``OcppVersion``
   * - Slot priority order (activation selector)
     - ``OCPPCommCtrlr``
     - ``NetworkConfigurationPriority`` (ReadWrite)
   * - Currently active slot (report only)
     - ``OCPPCommCtrlr``
     - ``ActiveNetworkProfile`` (ReadOnly)

Failover between slots
""""""""""""""""""""""

Slots are tried in priority order, and the list wraps around. A slot is skipped
when ``DelegateNetworkConfigurationToSystem`` is ``true`` and the ``system`` provider's
**configure_network** answers ``Failed``/``Rejected`` or answers ``Processing``
without publishing **configure_network_status** within
``InternalCtrlr``/``NetworkConfigTimeout`` seconds (default 60), when the
resulting profile is invalid, or when the websocket connection fails
``OCPPCommCtrlr``/``NetworkProfileConnectionAttempts`` times in a row. Setting
``NetworkProfileConnectionAttempts`` to ``-1`` means retry-forever and thereby
disables the websocket-failure-driven part of the failover; only do that
deliberately. There is no automatic fall-back to a higher-priority slot while a
lower-priority one is connected. With ``DelegateNetworkConfigurationToSystem`` the
address the ``system`` provider returns from **configure_network** is what the
websocket is bound to for that attempt; without it no provider request is made.

The **configure_network** command itself is called synchronously on libocpp's
connectivity thread, so a provider that does not answer the command at all is
bounded by the EVerest framework command timeout (300 seconds), not by
``NetworkConfigTimeout``. Each connection attempt then blocks for that long
before the slot is retried, which is why the flag must only be enabled with a
provider (and, for ``system_API``, an external client) that answers promptly.

Profiles with a ``SecurityProfile`` below the *confirmed* security profile -
the ``SecurityCtrlr``/``SecurityProfile`` value, which is raised only after a
successful connect - are pruned from the failover list, so security profile
upgrades are one-way. Failed attempts on a higher-security-profile slot do not
prune anything.

Changing connection details at runtime
""""""""""""""""""""""""""""""""""""""

The whole reconfiguration below is doable from outside EVerest: the
:ref:`ocpp_consumer_API <everest_modules_handwritten_ocpp_consumer_API>`
module exposes ``get_variables`` / ``set_variables`` / ``monitor_variables``
on the EVerest API MQTT surface, and the payloads in this section are exactly
what that API takes. A web interface or commissioning tool can therefore
repoint the charging station at a different CSMS, rotate credentials or switch
to a fallback interface without an EVerest module and without CSMS
involvement. The same API is the natural way to *observe* the result; monitor
``OCPPCommCtrlr``/``ActiveNetworkProfile`` for the slot actually in use. It
controls the OCPP stack well beyond network configuration; see
:ref:`Control from outside EVerest
<handwritten_ocppmulti_control-from-outside-everest>`.

Workflow - fully populate a spare profile slot (here: slot 2, which ships
without defaults, so every field has to be written; an incomplete slot cannot
be put into the priority):

.. code-block:: json

   {"variables": {"items": [
     {"component_variable": {"component": {"name": "NetworkConfiguration", "instance": "2"},
                             "variable": {"name": "OcppCsmsUrl"}},
      "value": "wss://csms.example.com/ocpp"},
     {"component_variable": {"component": {"name": "NetworkConfiguration", "instance": "2"},
                             "variable": {"name": "SecurityProfile"}},
      "value": "2"},
     {"component_variable": {"component": {"name": "NetworkConfiguration", "instance": "2"},
                             "variable": {"name": "OcppInterface"}},
      "value": "Any"},
     {"component_variable": {"component": {"name": "NetworkConfiguration", "instance": "2"},
                             "variable": {"name": "OcppTransport"}},
      "value": "JSON"},
     {"component_variable": {"component": {"name": "NetworkConfiguration", "instance": "2"},
                             "variable": {"name": "MessageTimeout"}},
      "value": "30"},
     {"component_variable": {"component": {"name": "NetworkConfiguration", "instance": "2"},
                             "variable": {"name": "BasicAuthPassword"}},
      "value": "0123456789abcdef"}
   ]}, "source": "webinterface"}

then activate it by putting slot 2 first in the priority order:

.. code-block:: json

   {"variables": {"items": [
     {"component_variable": {"component": {"name": "OCPPCommCtrlr"}, "variable": {"name": "NetworkConfigurationPriority"}},
      "value": "2,1"}
   ]}, "source": "webinterface"}

Keeping slot 1 in the list retains it as a fallback, but with only the two
shipped slots it also means no slot is left that can be rewritten (see the
protection rules below). Write ``"2"`` instead if you want to keep slot 1 free
for the next reconfiguration, or ship a third slot to rotate through.

Committed writes persist immediately, are picked up right away and take effect
on the next (re)connect; an already-established connection is not interrupted.
The status returned for a connection-config write differs between the protocol
versions (see below), but in neither case is a reboot actually required.

The in-use configuration is protected (B09.FR.21/22), which is why the workflow
above prepares a spare slot first:

- Writes targeting the currently *active* slot, or any slot listed in
  ``NetworkConfigurationPriority``, are rejected with ``PriorityNetworkConf``.
  Keep at least one slot out of the priority list so there is always a slot you
  can rewrite.
- Writes to a slot outside the priority list are stored as they are
  (B09.FR.23), so a complete slot can be switched between ``ws://`` and
  ``wss://`` in either order. The slot is checked when it is added to
  ``NetworkConfigurationPriority``.
- A ``NetworkConfigurationPriority`` write that adds a slot without a complete
  profile, or whose URL scheme does not match its security profile (``ws://``
  needs profile < 2, ``wss://`` needs profile 0 or >= 2), is rejected with
  ``InvalidNetworkConf``. Slots that are already listed are not checked
  again, so a write that only removes slots passes these checks.
- In OCPP 2.x, a ``NetworkConfigurationPriority`` write is also rejected with
  ``InvalidNetworkConf`` if a listed slot has a security profile above the
  confirmed one and the certificates it needs are missing: a CSMS root
  certificate for profile 2 or 3, a ChargingStationCertificate for profile 3.
  OCPP 2.1 skips this check for a write that only removes slots (B09.FR.20);
  OCPP 2.0.1 runs it for every listed slot. OCPP 1.6 skips it; a missing
  certificate surfaces at connect time through slot failover.
- Lowering a slot's ``SecurityProfile`` below the confirmed one is rejected
  with ``NoSecurityDowngrade``.

Because the active slot is always protected, credentials for the running
connection cannot be rotated per slot. Write the ``SecurityCtrlr`` globals
instead: a committed write to ``SecurityCtrlr``/``Identity`` or
``SecurityCtrlr``/``BasicAuthPassword`` clears the corresponding per-slot
override on the active slot (B09.FR.26/27), so the new global value is what the
next connection attempt uses - even when a legacy migration had populated the
per-slot value. ``BasicAuthPassword`` is write-only; reads do not return it.

``set_variables`` on this API may write ReadOnly variables: it is the local
channel, and ReadOnly mutability models the CSMS-facing contract, not this
API (the protection above still applies regardless of mutability). Some cells
are nevertheless stack-owned runtime state, written on every successful
connect; writing them here desyncs the device model from the
connection logic. Do not write:

- ``OCPPCommCtrlr``/``ActiveNetworkProfile`` - reports which slot is in use;
  a manual write is corrected only on the next successful connect.
- ``SecurityCtrlr``/``SecurityProfile`` - the *confirmed* security profile,
  raised after a successful connect and used to permanently prune slots below
  it from the failover list; raising it by hand can leave no attemptable slot.
- ``NetworkConfiguration``/``OcppVersion`` - written back with the negotiated
  version on 2.x connects; a value other than ``"OCPP16"`` removes the slot
  from the usable set in OCPP 1.6 mode.

Where the protocol versions differ
""""""""""""""""""""""""""""""""""

- **Status of a committed write.** OCPP 1.6 answers connection-config writes
  with ``RebootRequired``, OCPP 2.x with ``Accepted``. The persisted value and
  the moment it takes effect are the same.
- **Priority changes.** In OCPP 1.6 a ``NetworkConfigurationPriority`` write is
  picked up immediately and is effective on the next (re)connect. In OCPP 2.x
  it is persisted but only taken into account after a reboot; plan one when
  switching slots this way.
- **Unusable slots.** OCPP 1.6 additionally ignores slots whose ``OcppVersion``
  names another version, and falls back to the legacy single-profile settings
  when the *active* slot is filtered out or incomplete; OCPP 2.x uses every
  listed slot and simply skips incomplete ones. See
  :ref:`Network connection profiles (OCPP 1.6) <handwritten_ocppmulti_network-profiles-ocpp16>`
  for the details.
- **Deprecated key-only writes.** Only in OCPP 1.6 mode, the legacy
  ``SecurityProfile`` and ``AuthorizationKey`` keys can still be written
  (empty component name); they act on the active slot and bypass the validation
  above, and the profile used for **configure_network** and for
  security-profile pruning keeps its previous contents until a canonical write,
  a security-profile switch or a restart. ``SecurityProfile`` is not a quiet
  write either: it triggers the 1.6 security-profile switch, which reconnects
  immediately and falls back to the previous profile if the new one does not
  connect within ``SwitchSecurityProfileConnectionTimeout``.
  ``CentralSystemURI`` is *not* writable this way; it is read-only in the key
  path, so the canonical ``NetworkConfiguration`` addressing is the only way to
  change a CSMS URL.

Monitoring configuration changes
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

``monitor_variables`` with canonical addresses; changes are published on
``event_data`` with the same ``component_variable`` used at registration:

.. code-block:: json

   {"items": [
     {"component": {"name": "OCPPCommCtrlr"}, "variable": {"name": "HeartbeatInterval"}}
   ]}

Legacy-form registrations (empty component name) receive legacy-shaped events.
Registrations are additive across calls. Changes to write-only variables (e.g.
``BasicAuthPassword``) are published with an empty value.

``monitor_and_get_variables`` takes the same request, registers the same
monitors and additionally returns the current values in the reply (same result
shape, order and echo semantics as ``get_variables``). The monitors are
registered before the values are read, so no update is lost: every change from
registration on is published as ``event_data``, and the returned value
reflects the variable's state at some point after registration. The reply is
not ordered against the event stream, however: a change around the call may
show up both in the reply and as an event, and an event may arrive before the
reply does. Treat ``event_data`` as authoritative for a variable once its
first event arrived; use the returned value only until then. Use the command
at startup to register monitors and obtain the initial values in a single
call, without losing an update between the first read and the monitor
registration.

.. _handwritten_ocppmulti_migration-from-ocpp16-key-addressing:

Migration from OCPP 1.6 key addressing
======================================

Existing 1.6 integrations keep working in v16 mode: empty component name,
``variable.name`` = configuration key.

.. code-block:: json

   {"items": [
     {"component_variable": {"component": {"name": ""}, "variable": {"name": "HeartbeatInterval"}}}
   ]}

The first use of each key logs a deprecation warning naming the canonical
address. This form is not accepted when OCPP 2.x is active (returns
``UnknownComponent``) and will be removed per the deprecation policy, it is strongly recommended to migrate
to canonical addressing. Requests with a non-empty component name are never
reinterpreted as configuration keys.

Behavioral difference to the removed OCPP module
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

The removed ``OCPP`` module ignored ``component.name`` entirely and always
treated ``variable.name`` as a configuration key. OCPPmulti resolves the
component: a request whose non-empty component name is not a known address
returns ``UnknownComponent`` instead of being treated as a key, and a
``monitor_variables`` registration with such an address never fires.
Integrations that pass placeholder component names must migrate to the
canonical address (or, transitionally, the deprecated empty-component form)
when switching to this module.
