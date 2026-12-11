.. _exp-configuration-service:

#############################
EVerest Configuration Service
#############################

The EVerest Configuration Service manages EVerest module configurations at
runtime. It runs as part of the EVerest manager process, which exposes stable
Async APIs over MQTT and manages the full lifecycle of EVerest modules —
starting, stopping and restarting them as needed. The manager process stays
alive independently of the module lifecycle, so the Configuration API and the
Lifecycle API are served at all times, even while no module is running.

This page explains the architecture and the observable behavior. For the YAML
configuration format the service consumes, see :ref:`exp-yaml-files`. For the
manager states referred to below — ``Idle``, ``StartingModules``, ``Running`` —
see :ref:`exp-manager-lifecycle`.

***********
Terminology
***********

ConfigServiceCore
  The core component within the EVerest manager responsible for managing EVerest
  configurations in memory and persisting them to storage. It is a single-writer
  actor: every operation is serialized, while readers get the active
  configuration as an immutable snapshot without blocking.

Configuration API
  Stable Async API exposed by the manager over MQTT to access configuration data
  and functionality. Used only by external applications, not directly by EVerest
  modules. Part of the set of public EVerest APIs.

Lifecycle API
  Stable Async API exposed by the manager over MQTT to handle module lifecycles
  (for example start, stop, restart).

Configuration API Client
  Any application or component that uses the Configuration API. This includes
  external applications such as a cloud backend or a user interface.

EVerest Manager
  Long-lived process that hosts the ConfigServiceCore, manages the module
  lifecycle and exposes the Configuration API and Lifecycle API. The manager is
  always running — it starts before modules and can remain available after
  modules are stopped or terminated.

EVerest Internal API
  MQTT-based communication mechanism between the manager and EVerest modules.
  Used for configuration handling and distribution at startup as well as runtime
  queries and updates of parameters. Internal EVerest modules always use this
  Internal API, never the Configuration API.

Configuration slot
  A mechanism for managing and switching between different EVerest module
  configurations, that is, specific sets of connected modules and their
  parameters. While configurations are traditionally loaded from a YAML file, a
  configuration slot translates this concept to the internal database, allowing
  it to store and swap multiple alternative configurations seamlessly.

.. warning::

   The options ``--reset-from-yaml``, ``--into-idle`` and ``--idle-on-failure``
   used on this page are :ref:`experimental <project-experimental-components>`:
   they are exempt from the EVerest stability guarantees and may change or be
   removed in any release. The manager logs a warning at startup when one of
   them is used. See :ref:`reference-manager-cli` for the full option reference.

*******************
Configuration Slots
*******************

A configuration slot holds one complete EVerest configuration: the set of active
modules, their parameters and their connections. The database can hold several
slots side by side, and exactly one of them is the **active** slot — the one the
running modules were started from.

Marking a different slot active does not switch anything immediately. It records that
slot as the **next boot slot**; the switch takes effect the next time the
modules are restarted. This is what keeps the running module processes from ever
desynchronizing from the in-memory configuration.

.. note::

   These configuration slots are unrelated to the OCPP **network configuration
   slots** used to describe CSMS connection profiles, despite the similar name.
   For those, see :ref:`tutorial-ocpp2-adding-slots`.

*******************************************
Boot Sources and the Configuration Database
*******************************************

Which configuration the manager boots from is resolved from the command line
options. There are three cases. They only decide where module configurations
come from; manager settings (installation paths, MQTT broker and prefixes,
telemetry, schema validation) come from ``--settings`` in all of them, see
:ref:`exp_config_service_settings`.

**No** ``--db`` **(with** ``--config`` **or the default config lookup)**
  The YAML config is authoritative. It is parsed, including the user-config
  merge, and seeded into a process-private **in-memory** database on every
  start. Nothing is persisted to disk except runtime configuration writes,
  which go to the user-config YAML. The user-config is
  ``user-config/<config-name>.yaml`` in the directory of the config file, or
  the file given with ``--user-config``.
  The default config file ``<prefix>/etc/everest/default.yaml`` is optional: if
  neither ``--config`` is given nor that file exists, the manager starts with an
  empty configuration on built-in defaults (and exits with no modules unless
  ``--into-idle`` or ``--idle-on-failure`` is given). Runtime writes are then
  kept in memory only.

``--db`` **only**
  The database file is the only configuration source for module
  configurations. The database never holds manager settings, so they come from
  ``--settings``, or from built-in defaults without it. Deployments that need
  any non-default setting pass ``--settings`` alongside ``--db``.

  Databases created before the multi-configuration schema stored these
  settings in a ``SETTING`` table. Schema migration 4 drops that table without
  carrying the values over; a database upgraded from such a release therefore
  needs ``--settings`` alongside ``--db`` to keep a non-default broker or
  prefix.

``--config`` **and** ``--db``
  The database wins when its boot slot holds at least one module, and the YAML
  is then ignored. Otherwise (no boot slot yet, or a boot slot without modules)
  the boot slot is seeded from the YAML config. If the YAML fails to load or
  validate, the boot slot is still written, as an empty placeholder: its
  ``config_file_path`` points at the YAML and its ``description`` records the
  error. The manager then behaves as for a configuration without modules (exit,
  or ``Idle`` with ``--into-idle``/``--idle-on-failure``), and the next start
  re-seeds the slot once the YAML is fixed.

In every case the boot slot exists after the bootstrap, so the slot reported as
active by the Configuration API is always present in the database.

Related options:

- ``--reset-from-yaml`` (experimental) replaces the contents of the boot slot
  from the YAML config file, even if it holds modules; with an invalid YAML it
  aborts without touching the database. Intended for development use, when you
  want to reset to a known YAML state. Requires ``--config``.
- ``--db-init`` is deprecated and has no effect. Seeding the database from YAML
  when its boot slot holds no modules is now the default; use
  ``--reset-from-yaml`` to force re-seeding.
- ``--conf`` is a deprecated alias for ``--config``. Passing both at once is
  rejected as ambiguous.

.. note::

   Without ``--db``, the in-memory database is still a complete multi-slot
   database, so all slot operations of the Configuration API work at runtime:
   list, duplicate, load from YAML, mark active, delete. They are **ephemeral**.
   On the next start a fresh in-memory database is seeded from the YAML plus
   user-config, so slots and the next-boot-slot selection do not survive a
   restart, and only active-slot parameter writes are persisted, through the
   user-config mirror. The ``everest-config-tool`` cannot inspect an in-memory
   database.

.. _exp_config_service_settings:

Manager Settings
================

Manager settings are read from a YAML file passed with ``--settings``,
validated against the schema ``<prefix>/share/everest/schemas/settings.yaml``.
Relative paths are resolved against the installation prefix:

.. code-block:: yaml

   mqtt_broker_socket_path: /run/mosquitto/mosquitto.sock
   telemetry_enabled: true

Example settings files are installed next to the example configs in
``<prefix>/etc/everest``:

``settings-all-options.yaml``
  Every available setting with its built-in default and a short explanation.
``settings-mqtt-tcp.yaml``
  An MQTT broker reachable over TCP.
``settings-mqtt-uds.yaml``
  An MQTT broker reachable over a Unix domain socket.

The keys are ``configs_dir``, ``schemas_dir``, ``modules_dir``,
``interfaces_dir``, ``types_dir``, ``errors_dir``, ``logging_config_file``,
``mqtt_broker_socket_path``, ``mqtt_broker_host``, ``mqtt_broker_port``,
``mqtt_everest_prefix``, ``mqtt_external_prefix``, ``telemetry_prefix``,
``telemetry_enabled``, ``validate_schema`` and ``forward_exceptions``. Unknown
keys, including the deprecated ones below, are rejected. There is no default
settings file: without ``--settings``, the deprecated ``settings:`` block of
the config file applies, and built-in defaults fill in what it does not set.

The ``settings:`` block of the config file is deprecated. Without
``--settings`` it is still applied, and the manager logs a deprecation warning.
With ``--settings`` it is ignored, with a warning. Its keys ``www_dir``,
``controller_port`` and ``controller_rpc_timeout_ms`` belonged to the removed
admin panel backend: a config that still sets them is accepted, the values are
ignored and the manager logs a warning for each of them at startup. The
deprecated ``run_as_user`` is only accepted in the config's ``settings:`` block.

*******************
Communication Paths
*******************

There are two communication paths in this architecture, both over MQTT.

Configuration API
  The public Async API exposed by the manager. External applications use this
  interface for all configuration operations: reading and writing configuration,
  managing slots and subscribing to change notifications.

EVerest Internal API
  The interface between the manager and EVerest modules. The manager uses it to
  distribute module configuration at startup. For runtime configuration
  parameter changes targeting the active slot, the ConfigServiceCore uses this
  same interface to deliver changes to the target module and to receive the
  module's verdict. Modules use it to request configuration operations.

The concrete MQTT topics and message payloads of the Internal API are documented
in
`MQTTCommunication.md <https://github.com/EVerest/EVerest/blob/main/lib/everest/framework/docs/MQTTCommunication.md>`_.

On a high level the Configuration API offers the following operations:

- Read module configuration
- Write module configuration
- Read the manifests of the installed modules
- Write configuration slots (from a YAML config)
- Add configuration slots (from a structured configuration)
- List configuration slots and duplicate them or set their description
- Notify on configuration changes
- Notify on active-slot and module-status changes
- Delete configuration slots
- Select the configuration slot to boot from

Starting, stopping and restarting EVerest modules is handled by the Lifecycle
API, not the Configuration API.

The Configuration API has no operations that edit the module structure of an
existing slot, that is:

- Adding a module
- Deleting a module
- Renaming a module
- Connecting a module to another module

All of the above are achieved by loading a complete configuration that contains
those changes, either as YAML or in structured form, into a new slot or over the
existing one, see :ref:`exp-configuration-service-composing`.

***************
Manager Startup
***************

1. Populate the manager settings, from the YAML file or from built-in defaults
with ``--db`` only. 2. Initialize the database according to the resolved boot
source. 3. Initialize the ConfigServiceCore, which relies on a valid database
being present. It opens the database and loads the configuration slot marked for
the next reboot. Without ``--db``, a persistence mirror routes active-slot
parameter writes to the user-config YAML in addition to the in-memory slot
storage. 4. Connect to the MQTT broker, set up the EVerest Internal API and
register it with the ConfigServiceCore as the runtime-parameter forwarder.
Expose the APIs giving access to configuration and module lifecycle handling. 5.
Start the modules. 6. The EVerest modules use the Internal API to request their
own configuration.

Step 5 has exceptions. With ``--into-idle`` the manager enters ``Idle`` without
starting modules. A configuration that fails to load or validate, or that
contains no modules, makes the manager exit with an error; ``--into-idle`` and
``--idle-on-failure`` both keep it in ``Idle`` instead, which is reported as
``FailedToStart``.
See the startup-failure behavior in :ref:`exp-manager-lifecycle` for the full
set of outcomes.

.. mermaid:: images/config_service_manager_startup.mmd

***********************
Module Stop and Restart
***********************

The manager can stop and restart modules without itself restarting. This enables
runtime configuration changes that require a module restart, and switching to a
different configuration slot, all without losing the Configuration API.

Marking a slot only records it as the next boot slot and answers immediately; it
does not stop any module. The switch takes effect on the next module restart,
which must be requested separately. The manager reloads the marked slot only
while the modules are at rest — a reload is skipped while modules are running or
mid-transition, so the running processes can never desynchronize from the
in-memory configuration.

.. mermaid:: images/config_service_slot_switch_restart.mmd

If the reloaded configuration is invalid or contains no modules, the restart
fails: the manager exits with an error, or, with ``--idle-on-failure``, stays in
``Idle`` and reports ``FailedToStart``. A restart requested while the manager is
already ``Idle`` is the exception: it settles back into ``Idle`` and reports
``FailedToStart`` regardless of ``--idle-on-failure``, because nothing was
running and exiting would take the APIs away from the very client that must push
a corrected configuration.

**********************
Manager Unavailability
**********************

Since the ConfigServiceCore is part of the manager process, a manager crash
makes the Configuration API unavailable, and the modules are down as well. On
restart the manager reinitializes the ConfigServiceCore, loads the boot slot and
starts the modules.

*************************
Manifest Default Changes
*************************

Every stored parameter value records its origin: ``default`` if it was taken
from the default in the module manifest, ``user`` if it was given explicitly,
in the config file or via the Configuration API, even when it equals the
default. Whenever a slot is loaded as the active configuration, at boot or on a
module restart, values of origin ``default`` follow the current manifests:

- If the manifest default changed (in value or datatype), the new default
  replaces the stored value.
- If the manifest no longer defines a default, the stored value is kept and its
  origin becomes ``user``. A stored integer is widened to a decimal if the
  manifest changed the datatype accordingly. If the datatype changed in any
  other way, the slot fails validation and is not loaded, just as for a value
  of origin ``user`` with the wrong datatype.
- If the manifest defines a new parameter with a default, the parameter is
  added to the slot with origin ``default``.

Each such change is written to the database for the loaded slot only and is
logged as a warning. Other slots are migrated when they are loaded. Values of
origin ``user`` are never changed this way.

Values stored by a release that did not record the origin have none in the
database. Their origin is settled, and written to the database, the first time
their slot is loaded as the active configuration:

- A value that equals the manifest default gets the origin ``default``.
- A value that the manifest rejects, because of its datatype or its allowed
  values, is replaced by the manifest default, gets the origin ``default`` and
  is logged as a warning. Such a value cannot be told apart from a former
  default, so a value that was set explicitly is replaced as well.
- Any other value gets the origin ``user``, also if the manifest defines no
  default.

**********
Deployment
**********

The manager is the single long-lived process. It is started by the system init,
for example via systemd, but does not depend on systemd for module lifecycle
management. Systemd only ensures the manager itself starts on boot.

No special tooling is required for production or development deployments:

.. code-block:: bash

    # YAML is authoritative; in-memory database, re-seeded on every start
    ./manager --config my_config.yaml

    # Database-backed: used once its boot slot holds modules,
    # seeded from YAML otherwise
    ./manager --config my_config.yaml --db everest.db

    # Force re-importing the YAML
    ./manager --config my_config.yaml --db everest.db --reset-from-yaml

There is no distinction between the development and production process
architecture — both use the same single-process model as in previous versions.

***************
Read Operations
***************

By a Configuration API Client
=============================

A Configuration API Client sends a read request to the manager via the
Configuration API. The ConfigServiceCore validates the request and returns the
requested configuration data. This works regardless of whether modules are
running.

.. mermaid:: images/config_service_read_api_client.mmd

By an EVerest Module
====================

An EVerest module sends a read request to the manager via the Internal API. The
ConfigServiceCore validates the request and returns the requested configuration
data.

.. mermaid:: images/config_service_read_module.mmd

.. _exp-configuration-service-composing:

*************************
Composing a Configuration
*************************

A client such as a configuration editor needs to know which modules it can use
and how they fit together, and it needs a way to hand the result to EVerest.
The Configuration API offers one operation for each.

``get_modules`` returns the manifests of the modules installed in the modules
directory of this EVerest installation, either all of them or the ones named in
the request. A manifest lists the implementations a module provides with their
interfaces, its requirements with their interface and the minimum and maximum
number of connections, and the configuration parameters of the module and of
each implementation. A parameter comes with its datatype, mutability and default
value and with its JSON schema as the manifest declares it, so that a client can
check a value against every constraint before sending it. A module whose
manifest is not valid is left out. ``get_modules`` is a read operation and is
available in read-only mode.

The manifests of all installed modules together are a large message.
``get_module_names`` returns only the names of the same modules. A client that
requests the names first and then only the manifests it needs transfers less
data and receives smaller messages. It is available in read-only mode as well.

``load_from_modules`` loads a complete configuration, given as a list of
modules: each with its module id, the name of an installed module, its
connections, its mapping and its parameter values. It is the structured
counterpart of ``load_from_yaml``: it stores the same kind of slot and takes
the same optional slot id and description. The configuration is validated as a
whole against the manifests, exactly like a YAML configuration, and nothing is
stored unless it is valid, so modules that require each other are given in the
same request. Two differences to a YAML
configuration follow from the structured form:

- Parameter values are strings and are converted to the datatype the manifest
  declares. A value that does not convert is rejected, as is ``1`` or ``yes``
  for a boolean. A number is given in plain decimal notation, with an optional
  exponent: ``nan``, ``inf``, hexadecimal numbers, a leading plus sign and
  surrounding whitespace are rejected.
- A parameter or an implementation that the manifest of the module does not
  declare rejects the request. In a YAML configuration an unknown parameter is
  only logged and ignored.

Both requests store the configuration in a new slot unless a slot id is given.
With a slot id, an existing slot is replaced and a slot that does not exist is
created with that id. The active slot is replaced only while the modules are
stopped.

****************
Write Operations
****************

Two independent mechanisms gate every write:

- The **access rules** embedded in each module's configuration decide whether
  the caller may touch the parameter at all. A request they do not permit is
  answered with ``AccessDenied``.
- The parameter's **mutability** (``ReadOnly``, ``ReadWrite`` or ``WriteOnly``)
  decides whether it can change at runtime, as opposed to only on the next boot.
  A caller granted ``allow_set_read_only`` is the exception connecting the two:
  for that caller ``ReadOnly`` parameters are treated as writable, so the write
  is accepted and persisted, but it typically only takes effect after a reboot.

Values are validated before anything is persisted, first against the
parameter's **datatype** and then against its entry in the module **manifest**
(``enum``, ``minimum``, ``maximum`` and the other schema keywords), the same
check a configuration file gets. A value that fails either check is rejected
with the reason, so a slot never stores a value it could not boot with. A value
that passes can still be refused by the module at runtime.

By a Configuration API Client
=============================

Writes to the **active** slot are refused while the modules are mid-transition,
that is starting, stopping or restart-triggered. The whole request then reports
``ModulesInTransientState``, every parameter reports ``RetryLater``, and nothing
is persisted.

If the target is an **inactive** slot, the change is validated and persisted
directly to the database. It will be applied when EVerest boots from that slot.

If the target is the **active** slot, the change is first persisted, marking it
to be applied on the next restart. Then, if the module is running and the
parameter is mutable at runtime, the change is delivered to the target module
and the manager waits for the module's verdict:

- If the module applies the change immediately, the in-memory configuration is
  updated and the parameter reports ``Applied``.
- If the module requires a restart, the change is already persisted and will be
  loaded on the next boot.
- If the module rejects the runtime change, it will still be applied on the next
  boot, because it has already been persisted.
- If no runtime-change forwarding is set up in the manager, the change is not
  delivered to the module. It has already been persisted and simply applies on
  the next restart, reported as ``WillApplyOnRestart``.

When the manager runs without ``--db``, the user-config YAML mirror is written
*before* the in-memory database: a failed mirror write rejects the update,
because the mirror is then the only persistence that survives a restart.

Finally the ConfigServiceCore sends a notification about the configuration
change — only if at least one parameter was written — and returns a detailed
result to the client for each parameter. The request-level status is ``Ok`` on
success, ``ModulesInTransientState`` in the transient case above, and ``Error``
otherwise. The outcome of every individual parameter (``Applied``,
``WillApplyOnRestart``, ``DoesNotExist``, ``RetryLater``, ``AccessDenied`` or
``Rejected``) is reported per parameter together with an explanation.

.. mermaid:: images/config_service_write_api_client.mmd

By an EVerest Module
====================

An EVerest module sends a write request to the manager via the Internal API.
Unlike the Configuration API, modules update a single parameter at a time and
always target the active slot. The change is first persisted to the database,
guaranteeing it will be active after a restart. If the parameter is mutable at
runtime, it is then forwarded to the target module to be applied immediately.
The final status — ``Accepted``, ``RebootRequired`` or ``Rejected`` — is
returned to the calling module, with an explanation carrying the reason, for
example the module's runtime veto.

A module may call the configuration service client from several threads at
once; every call receives the reply to its own request. The manager
handles the requests one after the other, so the runtime-change handlers of one
target module never run concurrently with each other.

.. mermaid:: images/config_service_write_module.mmd

.. _exp-configuration-service-change-notifications:

**************************************
Change Notifications for Other Modules
**************************************

A module can follow the configuration of another module, for example to mirror
some of its parameters. It registers a handler for that module with the
framework's configuration service client:

.. code-block:: cpp

    get_config_service_client()->register_config_update_handler(
        "auth", [](const Everest::config::ConfigUpdateNotification& notification) {
            // notification.identifier, notification.value, notification.status, notification.origin
        });

The manager sends a notification for every parameter change of the active slot
that the ConfigServiceCore accepted, whether it came from a Configuration API
Client or from an EVerest module. ``status`` is ``Accepted`` if the target
module applied the value at runtime, and ``RebootRequired`` if it applies on the
next start. ``origin`` names the module that requested the change and is empty
for changes from outside EVerest. Changes that were not persisted, and changes of
inactive slots, are not sent.

A notification reaches a module only if its access rules allow it to read the
configuration of the changed module, through ``allow_read`` for that module or
``allow_global_read``. The changed module itself is notified as well, so it can
follow changes that others make to its own configuration:

.. code-block:: yaml

    active_modules:
      ocpp:
        module: OCPPmulti
        access:
          config:
            modules:
              auth:
                allow_read: true

Registering a handler for an unknown module, or for one the access rules do not
allow reading, fails: ``register_config_update_handler`` logs a warning and
returns ``std::nullopt`` instead of the function that unregisters the handler.

The module that requested a change is not notified about it; it receives the
result as the reply to its write request. Notifications are not retained, so a
module reads the current values after registering its handler. The handler runs
on the module's MQTT dispatch thread, and notifications for one module arrive in
the order the changes were accepted.
