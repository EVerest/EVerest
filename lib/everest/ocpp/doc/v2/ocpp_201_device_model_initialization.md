# OCPP 2.0.1 and 2.1: Device model initialization and inserting of config values

If there is no custom database used for the device model, and 'initialize_device_model' is set to true in the 
constructor of ChargePoint, the device model will be created or updated when ChargePoint is created. This document will
give more information about the files you need and what will be updated when the 'initialize_device_model' is set
to true.


## Database, component config and config file paths

Along with the 'initialize_device_model' flag, a few paths must be given to the constructor:
- The path of the device model migration files (normally `resources/v2/device_model_migration_files`).
- The path of the device model database.
- The path of the directory with the device model config. There should be two directories in it: 'standardized' and 
  'custom', both containing device model config.


## Component config

When the database is created for the first time, it will insert all components, variables, characteristics and 
attributes from the component config. 

An attribute may set `persistent` and `constant` next to `type`, `mutability` and `value`. An attribute without
`persistent` is persistent, one without `constant` is not constant. A change of either flag in the component config is
applied to the database at the next start, like a change of the mutability.


## Update config values

Each time the ChargePoint class is instantiated, the component config is read and the values will be set to the database 
accordingly. Only the initial values will be set to the values in the component config. So if for example the CSMS 
changed a value, it will not be updated to the value from the component config file.


## Values in memory

When `DeviceModel` is created, it loads the device model from its storage, including the values of all attributes.
The values of registered variables are held in memory too, see
[Components registered at runtime](#components-registered-at-runtime). After loading, every read is answered from
memory.

A write goes to the database first. Memory is only updated once the database has accepted the write. If the database
rejects it, the request is rejected and memory keeps the old value.

Attributes that are not persistent are the exception. A write to such an attribute only changes the value in memory
and is lost on restart. At the next start, the attribute gets the value stored in the database again. That is usually
the value from the component config. If something else wrote the value while the attribute was still persistent, that
value is kept, because the component config only overwrites values whose source is `default`. An attribute counts as
persistent unless its `persistent` flag is set to false.

Because values are loaded only once, edit the database only while the charging station software is stopped. Changes
made while it runs are not seen until the next start.

### Writes answered with RebootRequired

Memory always holds the value in effect. A write answered with `RebootRequired`, by the storage or by the owner of a
registered variable, is held by whoever answered it for the next start. Until then nothing changes: memory keeps the old
value, no listener is notified and no monitor is triggered. The owner of a registered variable must keep to this as
well: it must not report the held value with `notify_value_changed`.

A GetVariables.req returns the old value until the charging station restarts, which may be much later, for example once
no session is in progress; OCPP 2.x leaves open what a read returns in the meantime. A later write reaches the storage
or owner like any other, also one that writes the value in effect, so it replaces the held value.
The SQLite storage of libocpp does not answer `RebootRequired`.

The OCPP 1.6 key `CentralSystemURI` does not follow this rule: libocpp stores the new value at once and answers
ChangeConfiguration.req with `RebootRequired`, so GetConfiguration.req returns the new value before the restart.

## Update component config

To update a component, just place the correct json component config in the `component_config/custom` or 
`component_config/standardized` folder. When restarting the software, it will:
- Check if there are Components in the database that are not in the component config's. Those are removed from the
  database with their variables, and a warning is logged for each of them. Their monitors are kept, see below. A
  `NetworkConfiguration` component is kept: the migration of the legacy `NetworkConnectionProfiles` blob creates the
  slots it needs from an embedded default schema, without a config file. If the database contains a component with a
  required variable (see `required_variables` in `ctrlr_component_variables.cpp`) that the component config lacks, the
  config is taken as incomplete, for example a wrong or partly deployed config directory. Then no component is removed
  and an error is logged, so the stored values survive until the config is fixed.
- Check if there are Components in the component config's that are not in the database. Those will be added.
- Check if anything has changed inside the Component (`Variable`, `Characteristics` or `Attributes`). 
  Those will be removed, changed or added to the database as well. 
  
Note: When the `evse_id` or `connector_id` of a component is changed, the component with the new key is added and
the component with the old key is removed, like any other component without a config file.

Note: OCPP requires EVSE and Connector numbering starting from 1 counting upwards.

Note: There should be no duplicate components or variables in the component config files. Duplicates that differ
only in case are rejected.

## Database schema

The device model database (schema version 4) has two kinds of tables.

The component tables `COMPONENT`, `VARIABLE`, `VARIABLE_CHARACTERISTICS` and `VARIABLE_ATTRIBUTE` hold the structure
from the component config and the values of its variables. They are linked by foreign keys, and removing a component
or variable removes its characteristics and attributes with it.

Two tables are keyed by the identity of a component and variable instead of a foreign key, so they can hold data on
variables that have no row in the component tables:

| Table | Holds |
|---|---|
| `VARIABLE_MONITORING` | every monitor. `ID` is `AUTOINCREMENT`, so monitor ids stay unique and are never reused. |
| `VARIABLE_ATTRIBUTE_VALUE` | attribute values of variables without a row in the component tables, written by `DeviceModelStorageSqlite::set_stored_value`. `set_variable_attribute_value` rejects a variable without a row. The primary key is the name key plus the attribute type. `OWNER` records the owner of the variable when the value was stored. |

The name key consists of the columns `COMPONENT_NAME`, `COMPONENT_INSTANCE`, `EVSE_ID`, `CONNECTOR_ID`,
`VARIABLE_NAME` and `VARIABLE_INSTANCE`. Names and instances compare case-insensitively, like OCPP identifiers. SQLite
treats NULLs as distinct in keys, so an absent instance is stored as `''` and an absent EVSE or connector id as `0`. A
component config with an empty component or variable instance, or with an EVSE or connector id of `0`, therefore stops
the initialization with an error that names the file. Two variables of one component whose names or instances differ
only in case would share monitors and stored values, so they stop the initialization as well, as do two files of one
directory that define the same component, whatever their case. Component and variable names and instances are also
matched case-insensitively against the database and between the custom and standardized directories: a custom config
replaces the standardized config of a component it spells differently, and a spelling change updates the rows in the
database and keeps their monitors and values. The migration to schema version 4 stores an EVSE or connector id of `0`
as absent and removes component and variable rows that share a name key with a row of a lower id, since lookups that
ignore case used the row with the lowest id. Variables that only a removed component had are created again from the
component config with their default value.
Any other invalid component config, for example a monitor on a variable without `supportsMonitoring`, stops the
initialization too. No file is skipped: the standardized config of the same component would replace a skipped custom
config, and the variables only the custom config defines would be removed with their monitors.

Monitors are not linked to variable rows. Removing a variable from the component config keeps its monitors, custom
monitors included, so they apply when an owner registers the variable at runtime; the values of the variable are not
kept. See [Components registered at runtime](#components-registered-at-runtime) for when such monitors are removed.
Removing a whole component config file removes the component the same way: its variables go, its monitors stay,
see [Update component config](#update-component-config).
`DeviceModelStorageSqlite::get_device_model` returns the component tables without monitors, and `get_all_monitors`
returns all monitors.

Migration 4 moves the monitors of schema 3 into the name-keyed table. Monitors keep their ids, and the id sequence is
kept, so ids of monitors deleted before the migration are not handed out again. It also drops `VARIABLE.SOURCE`: the
component tables hold only the component config, and the `source` key of a component config variable is not read. The
down migration keeps only the monitors whose variable has a row in the component tables, drops the values in
`VARIABLE_ATTRIBUTE_VALUE` and restores `VARIABLE.SOURCE` empty.

## Components registered at runtime

Besides the component config, the integrating firmware can register components and variables at runtime through
`DeviceModelRegistryInterface::register_components`. A registration is not persisted and has to be repeated after
every start of the process, before the first `ChargePoint::start`. Like the component config, the values of registered
variables are held in memory: the owner keeps them current with `notify_value_changed`.

### Across restarts

Monitors and stored values are kept by component and variable name, so they survive restarts and re-registrations. A
registration applies them if they fit its characteristics and removes them otherwise. The first `ChargePoint::start`
removes the monitors of variables that nobody defines and the stored values of variables that nobody registers (N04,
remarks). This is why every owner must register before the first `start`. A later `start`, a restart of the charging
station at runtime, removes nothing, so an owner may unregister and register again in the meantime. The OCPP 1.6 charge
point has no such step: an integration that runs it on the device model calls
`DeviceModel::remove_monitors_and_values_of_absent_variables` itself once every owner has registered, as OCPPmulti does
in OCPP 1.6 mode.

A registration replaces all previous entries for its owner. A variable the owner no longer registers, because it is left
out or rejected, loses its monitors and stored values at once, so a configuration change at runtime that drops a
variable also drops its monitors. A variable that moves to another owner at runtime therefore loses them too, while one
that moves across a restart keeps them. A storage error while a registration applies or removes monitors and stored
values is logged and does not fail the registration.

### Ownership

Every variable has exactly one definition: the component config or one runtime owner. Ownership is per variable, so
the component config and runtime owners can contribute different variables to the same component. A variable that is
already defined is rejected, and the result names the owner that defines it; so is a second definition of a variable in
one registration. The owners `COMPONENT_CONFIG` and `OCPP_STACK` are reserved for libocpp: `register_components`,
`unregister_components` and `notify_value_changed` reject them.

The integrator is responsible for owners not defining the same variable. Otherwise the owner that registers first gets
it, with its monitors and stored values; owners start in no fixed order, so after a restart that can be another owner.

The variables that libocpp sets from its own state through `set_read_only_value` are defined by the component config
or by libocpp, and a registration of one of them is rejected: `AuthCacheCtrlr.Storage`, `LocalAuthListCtrlr.Entries`,
the `AvailabilityState` of the charging station, the EVSEs and the connectors, `OCPPCommCtrlr.ActiveNetworkProfile`,
`OCPPCommCtrlr.MessageTimeout` and `SecurityCtrlr.SecurityProfile`. A component config that leaves out such a variable, for
example by leaving out `LocalAuthListCtrlr`, leaves out what libocpp maintains in it.

`SecurityCtrlr.Identity` and the variables of `NetworkConfiguration` slots may be registered. libocpp writes slot
variables with `set_value` and `allow_read_only_update`, so `SetNetworkProfile`, the OCPP 1.6 connection keys and the
negotiated `OcppVersion` reach the owner's `VariableValueProvider` even for a `ReadOnly` attribute. A CSMS
`SetVariables` to a slot reaches the owner only for a `ReadWrite` attribute. `write_profile_to_device_model` fails when
the owner rejects `OcppCsmsUrl`, `SecurityProfile`, `OcppInterface`, `OcppTransport`, `MessageTimeout`, or an
`Identity` or `BasicAuthPassword` the profile carries, and then restores the variables it had written. The APN and VPN
variables and `OcppVersion` are written best effort: a rejection is logged and the rest of the profile is kept.
Writes through `set_read_only_value`, such as `set_security_ctrl_identity`, and `clear_value` are rejected for a
registered variable: its value belongs to the owner, and libocpp holds a copy. libocpp therefore leaves an owned
`SecurityCtrlr.Identity` as the owner reported it. To clear the `Identity` or `BasicAuthPassword` of the active slot
(B09.FR.26/27), it writes an empty value with `set_value` instead, which reaches the owner's `VariableValueProvider`. The
slot keeps its value when the owner rejects the write or registered the variable with a `minLimit` above 0.

libocpp itself registers the `AvailabilityState` of the charging station, the EVSEs and the connectors under
`OCPP_STACK` where the component config does not define it: the number of EVSEs and connectors is only known at runtime,
and the `ChargePoint` requires the variable for each of them. The `ChargePoint` constructor that takes a storage does
so; a caller that builds the `DeviceModel` itself calls `register_availability_states` before constructing the
`ChargePoint`.

Registered variables follow the name key rules of the component config: a variable with an empty instance, or of a
component with an empty instance or an EVSE or connector id of `0`, is rejected, because its monitors and stored values
would be read back under the key without the instance or id.

### Values and writes

Every owner reports the values of its variables with `notify_value_changed`: the registration carries the initial
values, and the owner reports every change after that. `DeviceModel` serves reads from memory, so a value that changes
at the owner reaches the model only when the owner reports it.

A write, a SetVariables.req for example, is checked against the characteristics and mutability of the variable first.
What happens then depends on whether the owner registered a `VariableValueProvider`:

- With a provider, the write is forwarded to the provider, which may reject it by its own rules and keeps persistent
  values itself: libocpp does not store them in the database, and removes a value it stored while the owner registered
  the variable without a provider. The provider is called synchronously on the thread of the write, a SetVariables.req
  for example, without a deadline, so a provider that forwards to another process enforces its own timeout, well within
  the message timeout of the CSMS. Its answer is returned as it is. `Accepted` means that the owner applied exactly
  the written value, and libocpp stores it in memory, so the owner does not report it; an owner that would apply
  another value, a clamped one for example, rejects the write. A provider whose `reports_accepted_values` returns
  true reports the accepted value itself with `notify_value_changed` before `set_value` returns, and libocpp does not
  store it. `RebootRequired` means that the owner holds the value
  for the next start and registers with it then, see
  [Writes answered with RebootRequired](#writes-answered-with-rebootrequired).
- Without a provider, libocpp stores the values of persistent attributes itself, and the owner learns of writes through
  the variable listeners.

The local channel is the integrator's own code calling `ChargePoint::set_variables`, as opposed to the CSMS; in
EVerest it is the `ocpp` interface of the OCPPmulti module. Its writes may change a ReadOnly variable of the component
config, which the integrator maintains that way: ReadOnly constrains the CSMS, not the integrator. A registered
variable is written like a SetVariables.req writes it: through the owner, and only when it is ReadWrite, since a
ReadOnly registered variable is a value the owner reports.
SetMonitoringBase and SetMonitoringLevel, which change a ReadOnly variable, an OCPP 1.6 ChangeConfiguration.req, which
is rejected for a read-only key before anything is written, and the other writes of libocpp, to `NumberOfConnectors`
for example, reach the owner like a SetVariables.req.

libocpp stores the value of a write once the owner accepted it, if the variable is still registered by that owner and
the value still fits it, so a change that the owner reports with `notify_value_changed` while the write is in progress
is overwritten by it. An owner whose change must outlast the write reports it after `set_value` returned, or reports
accepted values itself, see `VariableValueProvider::reports_accepted_values`, so that its reports and registrations
are applied in the order it made them.

An owner keeps its provider until it unregisters: a registration with another provider, or without one, while the
owner is registered with a provider is rejected with `ProviderChanged` and changes nothing. A registration with the
same provider while a write is in progress keeps the written value when the owner accepts it.

How EVerest uses this is described in
[How the device model is composed](../../../../../modules/EVSE/OCPPmulti/docs/device_model.rst), the documentation
of the OCPPmulti module.

## Required variables

There are some required Variables, which can be found in the OCPP spec.  
Some `Variables` are only required if the `Component` is `Available`, for example `Reservation` and `Smart Charging`. 
There are  some Components that are always required because that is how libocpp works: `AlignedDataCtrlr` and 
`SampledDataCtrlr`.  
When libocpp is started and initialized, all required Variables will be checked and an DeviceModelError is thrown if 
one of the required Variables is not there.

`InternalCtrlr.ChargeBoxSerialNumber` and `InternalCtrlr.ChargePointSerialNumber` are each optional, but at least one
of them must have a value. The BootNotification `serialNumber` and the common name of the ChargingStationCertificate
CSR use `ChargeBoxSerialNumber` and fall back to `ChargePointSerialNumber`.

This also implies, that if you write code that needs a required `Variable`, when trying to get that variable with 
`DeviceModel::get_value(...)`, you should first check if the Component that Variable belongs to is `Available`.

## DER control: construct-on-enable

The DER functional block (`ocpp::v21::DERControl`) follows a stricter variant of the `Available`-gated pattern above.
Admission and block construction are strictly opt-in. It is **not** constructed eagerly during `ChargePoint`
initialization. A component counts as active only when `Available == true` **and** `Enabled == true`, evaluated per EVSE.
Both variables are read with `value_or(false)`, so a missing `Available` or `Enabled` variable means disabled. Static
device-model configs must therefore define `Enabled` (typically `"true"`) alongside `Available` for the DER block to build
at boot; a config that defines only `Available` leaves the block unbuilt. DC directive admission likewise requires
`Available == true` (in addition to `Enabled` and `ModesSupported`). The lazy construction path still exists for
components enabled later at runtime: `ChargePoint` registers a device-model variable listener on the `DCDERCtrlr` /
`ACDERCtrlr` `Available` and `Enabled` variables and builds the DER block the first time a component of either type
becomes active via `SetVariables`. Integrators who need DER control active from the start must ensure at least one EVSE
has an active `DCDERCtrlr` / `ACDERCtrlr` component; otherwise the DER block stays unbuilt and DER messages are answered
with `NotImplemented` until a component is enabled.
