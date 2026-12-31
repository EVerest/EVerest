.. _howto-ocpp-storage-migration:

####################################
Migrate to the Combined OCPP Module
####################################

This is a goal-oriented how-to guide on migrating an existing deployment from
the separate ``OCPP`` (1.6) or ``OCPP201`` module to the combined OCPP module
:ref:`OCPPmulti <everest_modules_OCPPmulti>`, which supports OCPP 1.6, 2.0.1,
and 2.1 from a single module instance. The ``OCPP`` and ``OCPP201`` modules,
deprecated in 2026.10.0, are no longer part of EVerest, so an installation that
still uses one of them switches to OCPPmulti when it upgrades.

The migration has up to three parts:

* **Module-level switchover**: replace the old module with OCPPmulti in
  your EVerest configuration and map the module config keys.
* **Storage migration** (OCPP 1.6 only, optional): carry an existing OCPP 1.6
  JSON configuration over into the device model database.
* **Module wiring**: check the connections (``requires``/``provides``) of the
  module in your EVerest configuration.

Module-level switchover
=======================

Change the module type to ``OCPPmulti`` in your EVerest configuration and map
the module config keys as described below for the module you are coming from.

Coming from OCPP201
-------------------

These ``OCPP201`` config keys exist unchanged in OCPPmulti:
``MessageLogPath``, ``CoreDatabasePath``, ``DeviceModelDatabasePath``,
``DeviceModelDatabaseMigrationPath``,
``DeviceModelConfigPath``, ``EnableExternalWebsocketControl``,
``MessageQueueResumeDelay``, ``CompositeScheduleIntervalS``,
``RequestCompositeScheduleDurationS``, ``RequestCompositeScheduleUnit``,
``DelayOcppStart``, and ``ResetStopDelay``.

``CustomMrecErrorMapPath`` has no counterpart. OCPPmulti reads a custom error
mapping file from the :ref:`experimental <project-experimental-components>`
``CustomErrorMappingPath`` instead, in a different format that covers OCPP 1.6
and 2.x (see the error reporting section of
:ref:`OCPPmulti <everest_modules_OCPPmulti>`). An ``OCPP201`` techCode
override ``"<error type>": "<techCode>"`` becomes the entry
``"<error type>": {"v2": {"tech_code": "<techCode>"}}``.

One new module config key is relevant: ``Mode`` selects the protocol
generation. Its default ``Only2`` runs OCPP 2.x, matching the behavior of the
old ``OCPP201`` module, so no change is needed. Which OCPP 2.x version (2.0.1
or 2.1) is offered to the CSMS during the websocket handshake is still
controlled by the device model variable ``SupportedOcppVersions`` of the
``InternalCtrlr`` component (a comma-separated preference list, e.g.
``ocpp2.1,ocpp2.0.1``). Apart from the custom error mapping, everything else
in an existing ``OCPP201`` configuration carries over without changes.

``EverestDeviceModelDatabasePath`` is deprecated. OCPPmulti keeps the whole
device model in the database at ``DeviceModelDatabasePath``. At the first
start, it takes over the database at ``EverestDeviceModelDatabasePath``: the
``Enabled`` values of the DER controllers that the CSMS set are imported, and
the file is renamed to ``*.migrated``. Its other values are not carried over.
OCPP 1.6 has no DER controllers, so in OCPP 1.6 mode the imported values are
kept in the database unused, and they apply at a later start in OCPP 2.x mode.
If the database at ``EverestDeviceModelDatabasePath`` cannot be read, or the
device model database cannot store a value, it keeps its name and the import
is repeated at the next start. The components EVerest provides (``EVSE``, ``Connector``, ``ConnectedEV`` and
others) are registered at every start, and module configuration values are
read from the configuration service. Monitors the CSMS set are kept, since the
old module stored them in the database at ``DeviceModelDatabasePath``. Once
the module has started, the ``*.migrated`` file can be deleted and the key
removed from the configuration.

A component configuration at ``DeviceModelConfigPath`` must not define the
variables EVerest registers, such as ``EVSE`` / ``Power`` or ``Connector`` /
``Available``. Such a variable is a conflict: it keeps its component
configuration definition, and the module logs every conflict as an error at
each start, naming what to remove. Set ``FailOnDeviceModelConflicts`` to stop
the module instead. Variables of these components that EVerest does not
register may stay in the component configuration. Removing a variable from a
file, or the whole file, takes it out of the database at the next start; the
monitors the CSMS set on it are kept and apply to the variable EVerest
registers. A component configuration of an EVSE or connector that does not
exist stops the start, since the number of EVSEs and connectors in the device
model no longer matches the station.

Coming from OCPP (1.6)
----------------------

.. list-table:: Renamed keys
   :header-rows: 1
   :widths: 50 50

   * - OCPP module key
     - OCPPmulti key
   * - ``PublishChargingScheduleIntervalS``
     - ``CompositeScheduleIntervalS``
   * - ``PublishChargingScheduleDurationS``
     - ``RequestCompositeScheduleDurationS``

.. list-table:: Dropped keys
   :header-rows: 1
   :widths: 50 50

   * - OCPP module key
     - Replacement
   * - ``ConfigBackend``
     - None. The device model is the only configuration storage backend; there
       is no ``legacy`` JSON backend. The ``device_model_with_migration``
       variant is replaced by the boolean ``EnableLegacyConfigMigration``.
   * - ``EnableDeviceModelFallbackToLegacyJson``
     - None. There is no fallback to the JSON backend.

.. list-table:: New keys
   :header-rows: 1
   :widths: 30 70

   * - Key
     - Purpose
   * - ``EnableLegacyConfigMigration``
     - Boolean. If ``true``, a one-time migration of the legacy OCPP 1.6 JSON
       config into the device model database runs on the first startup, while
       the database has not been initialized yet. See
       `Storage migration (OCPP 1.6)`_.
   * - ``Mode``
     - Selects the protocol generation. The default is ``Only2`` (OCPP 2.x),
       so to keep a deployment on OCPP 1.6, set it to ``Only1.6``.

The protocol generation is selected via the new module config key ``Mode``.
Since its default is ``Only2``, an OCPP 1.6 deployment must set
``Mode: Only1.6`` explicitly.

Unchanged keys: ``ChargePointConfigPath``, ``UserConfigPath``,
``DatabasePath``, ``DeviceModelDatabasePath``,
``DeviceModelDatabaseMigrationPath``, ``DeviceModelConfigPath``,
``Ocpp16KeyMappingsPath``, ``Ocpp16NetworkConfigSlot``,
``EnableExternalWebsocketControl``, ``MessageLogPath``,
``MessageQueueResumeDelay``, ``RequestCompositeScheduleUnit``,
``DelayOcppStart``, and ``ResetStopDelay``.

Example module config for an OCPP 1.6 deployment that migrates its existing
JSON configuration:

.. code-block:: yaml

   ocpp:
     module: OCPPmulti
     config_module:
       Mode: Only1.6
       EnableLegacyConfigMigration: true
       ChargePointConfigPath: ocpp-config.json
       UserConfigPath: user_config.json
       DeviceModelDatabasePath: device_model_storage.db
       DeviceModelDatabaseMigrationPath: device_model_migrations
       DeviceModelConfigPath: component_config

Storage migration (OCPP 1.6)
============================

OCPPmulti stores OCPP 1.6 configuration in the device model database,
the same unified storage used for OCPP 2.0.1 and OCPP 2.1. This provides a
single source of truth across protocol versions and enables protocol switching
without configuration loss.

If your deployment already has an OCPP 1.6 JSON configuration, possibly with a
user-config overlay, set ``EnableLegacyConfigMigration`` to ``true`` to have
EVerest initialize the device model database from these values on first
startup.

.. note::

   The legacy-JSON migration is one option, not a requirement. An OCPP 1.6
   deployment can skip the JSON files entirely and configure everything
   through the component configs / the device model from the start, see the
   OCPP 1.6 configuration section of the OCPPmulti
   :ref:`module documentation <everest_modules_OCPPmulti>`.
   With ``EnableLegacyConfigMigration`` at its default ``false``, the device
   model is initialized from the component configs only and
   ``ChargePointConfigPath`` is not read.

Configure the migration
-----------------------

Set ``EnableLegacyConfigMigration`` to ``true`` and provide the following
module configuration parameters:

* **ChargePointConfigPath**: base OCPP 1.6 JSON configuration (migration
  source, must exist)
* **UserConfigPath**: JSON overlay with persisted local and CSMS-initiated
  changes (migration source; an empty one is created if missing)
* **DeviceModelDatabasePath**: target SQLite file for the device model
  (created on first run)
* **DeviceModelDatabaseMigrationPath**: SQL migration directory for the device
  model schema
* **DeviceModelConfigPath**: component-config directory used as the structural
  baseline
* **Ocpp16NetworkConfigSlot** *(optional, default: 1)*: the
  ``NetworkConfiguration`` slot that network connection details
  (``CentralSystemURI``, ``SecurityProfile``, ``AuthorizationKey``,
  ``HostName``, ``ChargePointId``) are written to during migration. Any
  existing attribute values in the target slot are overwritten, the slot's
  ``OcppInterface`` is pinned to ``Any`` unless the component config sets an
  explicit attribute ``value`` (a ``default`` does not count), and
  ``OCPPCommCtrlr/ActiveNetworkProfile`` is pointed at the
  slot. Set to ``0`` to skip migration of network connection details entirely.

  The target slot must be defined in the component configuration at
  ``DeviceModelConfigPath``: a ``NetworkConfiguration_<N>`` component config
  must exist for it; a missing component config skips the network connection
  migration with an error log. Two independent gates apply afterwards: a slot
  missing from the ``OCPPCommCtrlr/NetworkConfigurationPriority`` *value* is
  migrated but not used for connecting, and a slot missing from that
  variable's ``valuesList`` cannot be added to the priority at runtime
  (each is logged as a warning). With the shipped example configs,
  the default slot ``1`` satisfies all of this out of the box.

These parameters define the source configuration, the target database, and the
structural baseline that receives the migrated values.

The component configuration JSON files at ``DeviceModelConfigPath`` serve a
dual purpose:

* they define the available component/variable structure
* they may define initial/default values

During migration, the OCPP 1.6 values are patched on top of this baseline.
Values present in the OCPP 1.6 JSON take precedence over defaults in the
component configuration.

.. _howto-ocpp-storage-migration-custom-key-mappings:

Add mappings for custom OCPP 1.6 keys
-------------------------------------

.. warning::

   The ``Ocpp16KeyMappingsPath`` configuration key and the mapping file are
   currently **experimental**: the file format and its behavior, including
   which entries are accepted, may change without further notice. They are
   exempt from the stability guarantees and the deprecation period of the
   EVerest public API until promoted to stable (see
   :ref:`project-experimental-components`). The built-in mappings are not
   experimental.

Standard OCPP 1.6 keys are migrated through the built-in mapping table. The
full list of built-in key mappings is documented in
`lib/everest/ocpp/config/v16_to_v2_mapping.md <https://github.com/EVerest/everest-core/blob/main/lib/everest/ocpp/config/v16_to_v2_mapping.md>`_
in the repository. A machine-readable list, generated from the code at build
time, is installed as
``share/everest/modules/OCPP/default_ocpp-16_mappings.yaml``. That file is a
reference only: do not point ``Ocpp16KeyMappingsPath`` at it. Custom or
vendor-specific keys that are not covered by the built-in table need an
explicit YAML mapping file.

The terms used below, such as built-in key, custom key, mapping target and
override, are defined in the :ref:`reference-ocpp-device-model-glossary`.

Example:

.. code-block:: yaml

   mappings:
     - ocpp16_key: ExampleConfigurationKey
       component:
         name: OCPP16LegacyCtrlr
       variable:
         name: ExampleConfigurationKey

Point ``Ocpp16KeyMappingsPath`` to this file. The mappings are applied
both during the one-time migration and when serving the device-model-backed
configuration at runtime.

The mapping file does not create the target variable. The migration writes a
value only into a target that the component configuration at
``DeviceModelConfigPath`` defines. At runtime, the target may also be a variable
that an external application registers through the
:ref:`ocpp_device_model_API <everest_modules_handwritten_ocpp_device_model_API>`:

- A :term:`custom key` is looked up at each request. While its target is not
  registered, the key is unknown to the CSMS.
- A :term:`built-in key` mapped to such a variable needs it registered at startup.
  Otherwise the entry is ignored with an error log, and the key keeps its
  built-in mapping until the next start.

An external application can also declare the key of its variable itself, with
``ocpp16_key`` in its registration, see :ref:`howto-ocpp-device-model`. The
mapping file takes precedence: a key or a variable that the file names, whether
or not its entry is used, is not available to an application.

Other variables that are added to the device model at runtime, for example an
EVerest module configuration value or a component that EVerest provides, are
not mapping targets: an entry that names one is ignored with an error log. An
OCPP 2.x CSMS and the ``ocpp`` interface still reach such a variable by its
component and variable.

An entry stores its key in the ``Actual`` attribute of the variable, and each
attribute stores exactly one OCPP 1.6 key. Built-in keys can share a variable
through different attributes: ``MeterValuesAlignedData`` is stored in the
``Actual`` attribute of ``AlignedDataCtrlr`` ``Measurands``, and
``MeterValuesAlignedDataMaxLength`` in its ``maxLimit``. Entries that break
this rule are ignored with an error log, and the remaining entries still
apply. Entries are read in file order, so of two entries for the same key or
the same component and variable the first one is used. An entry is also
ignored when it targets a variable whose ``Actual`` attribute stores a
built-in key, for example ``OCPPCommCtrlr`` ``HeartbeatInterval``, the
connection configuration, or a variable whose value the OCPP 1.6 stack
computes: the ``SupportedFeatureProfiles`` variable and the variables that hold
the limit of a max-length key, for example ``LocalAuthListCtrlr`` ``Entries``.

Check the log after changing the mapping file. An ignored entry for a built-in
key leaves the key on its built-in mapping, and the migration writes its value
to the ``OCPP16LegacyCtrlr`` variable. The value of an ignored custom key is not
migrated.

A custom key whose variable has no ``Actual`` attribute, or is registered at
startup by EVerest rather than by an external application, is reported with an
error log at every start and is not available to OCPP 1.6.

A file that cannot be read or does not match the mapping file schema stops the
module at startup.

A built-in mapping stays reserved for its key even when the file replaces it:
the freed ``OCPP16LegacyCtrlr`` variable cannot be used by another entry, and
two keys cannot swap variables. An entry may map a built-in key to its own
``OCPP16LegacyCtrlr`` variable, which has no effect.

.. _howto-ocpp-storage-migration-share-legacy-key:

Share an OCPP 1.6 key with your own OCPP 2.x variable
-----------------------------------------------------

Built-in OCPP 1.6 keys without a standard OCPP 2.x equivalent, such as
``LightIntensity`` or ``Language``, are stored in the ``OCPP16LegacyCtrlr``
component. If your component configuration already has an OCPP 2.x variable for
the same setting, add an entry for the built-in key to the mapping file. The
key is then stored in your variable instead, so OCPP 1.6 and OCPP 2.x read and
write the same value:

.. code-block:: yaml

   mappings:
     - ocpp16_key: LightIntensity
       component:
         name: VendorStation
       variable:
         name: LightIntensity

The entry replaces the built-in mapping everywhere: during the one-time
migration, for ``GetConfiguration`` and ``ChangeConfiguration``, and for the
canonical address of the key. The module removes the ``OCPP16LegacyCtrlr``
variable of the key from the device model at every startup, so an OCPP 2.x CSMS
does not see it in reports and cannot get or set it. Your variable keeps the
mutability of your component configuration, also for keys that are read-only in
OCPP 1.6. The module logs every replaced mapping at startup.

The module ignores the entry with an error log, and the key keeps its built-in
mapping and its ``OCPP16LegacyCtrlr`` variable, when the entry:

* replaces the mapping of a built-in key that is not stored in
  ``OCPP16LegacyCtrlr``. Keys with a standard OCPP 2.x or ``InternalCtrlr``
  variable already share it between protocol versions.
* replaces the mapping of ``NumberOfConnectors``, ``SupportedFeatureProfiles``,
  ``MeterPublicKeys`` or ``DefaultPriceText``, which the OCPP 1.6 stack derives
  or expands itself.
* maps a built-in key to a variable that does not exist in the component
  configuration. The migration then writes the value to the
  ``OCPP16LegacyCtrlr`` variable of the key.
* maps a built-in key to a variable whose ``dataType`` differs from the key's
  ``OCPP16LegacyCtrlr`` variable, for example a ``boolean`` variable for the
  ``integer`` key ``LightIntensity``. The migration then writes the value to
  the ``OCPP16LegacyCtrlr`` variable of the key.
* maps a built-in key to a variable without an ``Actual`` attribute, which
  stores the key's value. The migration then writes the value to the
  ``OCPP16LegacyCtrlr`` variable of the key.

The value is not carried over when a mapping is replaced after the database was
migrated: the key then reads the current value of the new variable, and the
``OCPP16LegacyCtrlr`` variable is removed together with its value. To keep the
value, read it before you add the entry and set it on the new variable, or
delete the database to repeat the migration. When you remove the entry again,
the ``OCPP16LegacyCtrlr`` variable comes back with the value of the component
configuration, and the value set through the key stays in your variable.

Run the migration
-----------------

Start EVerest with the parameters above configured.

On first startup the module:

1. checks whether the device model database has already been initialized; if
   so, migration is skipped and the module updates the database from the
   component configuration only
2. reads the effective OCPP 1.6 configuration from the base JSON and the user
   overlay
3. loads the component-config baseline from ``DeviceModelConfigPath``
4. patches the OCPP 1.6 values onto that baseline
5. writes the result into the device model database at
   ``DeviceModelDatabasePath``
6. opens the device model backend and validates its integrity

On subsequent starts the database is already initialized. The legacy JSON is not read,
``EnableLegacyConfigMigration`` is ignored, and no migration is performed.

Differences to the old OCPP module's migration path
---------------------------------------------------

If you previously used the ``OCPP`` module's device-model support, note these
behavioral differences in OCPPmulti:

* There is no ``device_model``-vs-``legacy`` backend choice: the device model
  is always used. The only decision is whether the one-time JSON migration
  runs (``EnableLegacyConfigMigration``).
* There is no fallback to the JSON backend if device model initialization or
  the integrity check fails (``EnableDeviceModelFallbackToLegacyJson`` does
  not exist).
* ``NumberOfConnectors`` is kept in sync with the number of connected EVSEs
  automatically, both during migration and when initializing from component
  configs.

Verify the result
-----------------

After the first migrated start:

* verify the device model database exists at ``DeviceModelDatabasePath``
* read back a representative set of OCPP 1.6 configuration keys through your
  normal OCPP integration path
* verify that keys previously changed by the CSMS and present in
  ``UserConfigPath`` are correctly reflected
* if custom mappings were configured, read back each mapped key and verify
  a writable mapped key can be updated through the device-model-backed
  interface

If a custom key is missing after migration, the most common causes are a
missing mapping entry, a mismatched component or variable name, or a target
variable that is not part of the component configuration baseline.

Rerun the migration
-------------------

The migration runs exactly once when the device model database has not been initialized.
To rerun it — for example after updating the source JSON
configuration or the component-config baseline — delete the database file at
``DeviceModelDatabasePath`` and restart EVerest. The absent database causes
the module to treat the next start as a first run and execute the migration
again.

.. note::

   Deleting the database discards any values that were written by the CSMS at
   runtime after the initial migration. Only do this deliberately.

What to keep in mind
--------------------

* Relative paths for ``DeviceModelDatabasePath``,
  ``DeviceModelDatabaseMigrationPath``, ``DeviceModelConfigPath``, and
  ``Ocpp16KeyMappingsPath`` are resolved against the module share path.
* Only keys with a built-in mapping or an explicit custom mapping entry are
  migrated. Unknown keys produce a warning log at startup and are otherwise
  ignored. The complete built-in mapping table is in
  `lib/everest/ocpp/config/v16_to_v2_mapping.md <https://github.com/EVerest/everest-core/blob/main/lib/everest/ocpp/config/v16_to_v2_mapping.md>`_
  and, generated from the code, in the installed
  ``share/everest/modules/OCPP/default_ocpp-16_mappings.yaml``.
* Some OCPP 1.6 values are represented differently in the device model than in
  the JSON configuration. For example, the ``MeterPublicKeys`` array is stored
  as one comma-separated ``OCPP16LegacyCtrlr`` ``MeterPublicKeys`` value, which
  ``GetConfiguration`` reports as one ``MeterPublicKey<N>`` key per connector, and
  ``ChargingScheduleAllowedChargingRateUnit`` values ``Current``/``Power`` are
  converted to ``A``/``W``.
* ``CertificateStoreMaxLength`` is stored in the ``maxLimit`` of
  ``SecurityCtrlr`` ``CertificateEntries``. The shipped component configuration
  sets no such ``maxLimit``, so the key is reported only if the migrated JSON
  configuration contained it or ``characteristics.maxLimit`` of
  ``CertificateEntries`` is set in the ``SecurityCtrlr`` component
  configuration. The key cannot be written at runtime, neither by the CSMS nor
  locally. In 2026.10 the key reported the ``Actual`` value of the variable
  instead, ``100`` by default.
* The ``OCPP16LegacyCtrlr`` component configuration is always required, for
  OCPP 1.6 as well as OCPP 2.x operation: the device model is shared between
  all supported OCPP versions so that a station can switch between them
  seamlessly, which requires the full set of components for every version to
  be present. If it is absent from ``DeviceModelConfigPath`` (for example in a
  directory copied from a release before this component existed), the module
  injects a built-in default schema for it automatically.
* Once configuration was migrated or changed by the CSMS the configuration is
  protected from being overwritten by defaults in the component configuration.
  This ensures that values are not accidentally reset to defaults on
  subsequent starts after migration or when values were changed by the CSMS.
  If you want to deliberately set or reset a configuration value, do it via
  the :ref:`OCPP stable API <everest_modules_handwritten_ocpp_consumer_API>`.

EVerest config (module wiring)
==============================

The ``requires`` surface of OCPPmulti is the union of the old modules',
so existing connections carry over:

* ``reservation`` is optional (0..1 connections, as in ``OCPP201``; the old
  ``OCPP`` module required it).
* ``charger_information`` is supported (0..1 connections, as in ``OCPP``; the
  old ``OCPP201`` module did not have it).
* ``grid_support`` is new in OCPPmulti (optional, 0..128 connections);
  neither old module had it, so no wiring change is needed unless you want
  to use it.
* All other requirements (``auth``, ``data_transfer``, ``display_message``,
  ``evse_energy_sink``, ``evse_manager``, ``extensions_15118``, ``security``,
  ``system``) are identical to both old modules.

.. note::

   OCPPmulti can delegate network preparation before every CSMS connection
   attempt to the ``system`` provider's ``configure_network`` command. This is
   off by default (``DelegateNetworkConfigurationToSystem: false``) and then behaves like
   the old modules. Before enabling it, make sure the ``system`` provider
   implements ``configure_network`` (``NotSupported`` is a valid answer), and
   with the ``system_API`` module that every external client replies to
   ``e2m/configure_network`` (again, ``NotSupported`` suffices). A client that
   stays silent blocks each connection attempt until the request times out;
   consider lowering ``system_API``'s ``cfg_request_reply_to_s`` accordingly.

On the ``provides`` side, OCPPmulti offers the same interfaces as
``OCPP201`` (``auth_validator``, ``auth_provider``, ``data_transfer``,
``ocpp_generic``, ``session_cost``); the 1.6-specific ``main``
(``ocpp_1_6_charge_point``) interface of the old ``OCPP`` module is not
provided.
