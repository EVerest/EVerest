.. _tutorial-ocpp2:

*****************************
OCPP 2.0.1 and 2.1 in EVerest
*****************************

.. note::

  The combined OCPP module OCPPmulti supports OCPP 1.6, 2.0.1 and 2.1 in one
  module. This tutorial runs it with ``Mode: Only2``. See also the
  :ref:`combined module tutorial <tutorial-ocpp-combined>` and the
  :ref:`module documentation <everest_modules_OCPPmulti>`.

.. note::

  EVerest has an implementation of OCPP 1.6J and 2.0.1 and 2.1. This tutorial is about
  the 2.0.1 and 2.1 implementation. To get documentation about all implemented versions,
  see `lib/ocpp in the EVerest repository <https://github.com/EVerest/EVerest/tree/main/lib/everest/ocpp>`_.

OCPP2.0.1 and OCPP2.1 in EVerest
=================================

EVerest provides an implementation of OCPP 2.0.1 and 2.1 based on
`libocpp` which is hosted as part of the `EVerest repository <https://github.com/EVerest/EVerest/tree/main/lib/everest/ocpp>`_. Since OCPP 2.0.1 and 2.1
is mostly backwards compatible, the implementation of OCPP 2.1 is based on the
2.0.1 implementation. Every functionality that is provided as part of OCPP 2.0.1
is also available in OCPP 2.1.

In EVerest, the :ref:`OCPPmulti module <everest_modules_OCPPmulti>`
provides the OCPP 2.0.1 and 2.1 functionality.

Where applicable the following documentation uses "2.x" to refer to both versions.

.. note::
  
  Which OCPP2.x version are supported can be controlled using the ``SupportedOcppVersions`` variable
  of the ``InternalCtrlr`` component of the device model. Please see the
  :ref:`Device Model Configuration <tutorial-ocpp2-configure-ocpp>` section for more information.
  By default, both versions are supported. It still depends on the CSMS which version is actually used.
  For more information about the version negotiation, please refer to the
  **OCPP 2.1 Part 4 - JSON over WebSockets implementation guide**

-----------------------------------------------

This tutorial includes:

- How to run EVerest SIL with a `simple CSMS <https://github.com/EVerest/ocpp-csms>`_
- How to configure the OCPP 2.x device model
- How to connect to different CSMS
- How to load the OCPP 2.x module as part of the EVerest configuration

.. _tutorial-ocpp2-prerequisites:

Prerequisites
=============

If you're new to EVerest, start with our
:ref:`Quick Start Guide <htg_getting_started_sw>`
to get a simulation in EVerest running for the first time.
If you have done that successfully, you can move on with this tutorial.

.. _tutorial-ocpp2-run-with-csms:

Run EVerest SIL with OCPP 2.x and a simple CSMS
=================================================

EVerest provides a `simple CSMS <https://github.com/EVerest/ocpp-csms>`_ that
can be used for testing. It works with both OCPP 2.0.1 and 2.1.
It responds "friendly" to all OCPP messages initiated by the charging station.
Follow the instruction of its README to start up the CSMS locally.

The EVerest repository provides a configuration that you can use
to run EVerest with OCPP 2.x.
By default, this configuration is connecting to `localhost:9000` which is also
the default address and port of our simple CSMS.

Simply run

.. code-block:: bash

    ${EVEREST_WORKSPACE:?}/EVerest/build/run-scripts/run-sil-ocpp201-pnc.sh

to start EVerest with OCPP 2.x support and Plug&Charge enabled. You can start playing around with the EVerest
simulation to start charging sessions.

You can find the OCPP message log in different formats in the
`/tmp/everest_ocpp_logs` directory.

.. _tutorial-ocpp2-configure-ocpp:

Device Model Configuration
==========================

OCPP 2.x defines a device model structure and a lot of standardized variables
that are used within the functional requirements of the protocol.
Please see "Part 1 - Architecture & Topology" of the OCPP 2.0.1 specification
for further information about the device model and how it is composed.
You should be familiar with the terms OCPP 2.x terms **Component**,
**Variable**, **VariabeCharacteristics** and **VariableAttributes**,
**VariableMonitoring** to be able to follow the further explanations.
The :ref:`reference-ocpp-device-model-glossary` defines these and the
EVerest-specific terms, such as component config and owner.

OCPP 2.x does not differentiate between configuration and telemetry
variables. This provides a lot of flexibility, but it also adds some overhead
to the definition of configuration variables (e.g. for configuration variables
only the ``actual`` attribute is actually relevant, but ``target``, ``minSet``,
and ``maxSet`` attribute types are never used and not needed for simple
configuration variables).

Device Model definition and configuration structure
---------------------------------------------------

In libocpp, the device model is defined and configured using JSON files.
These files serve two main purposes:

* **Definition**: the device model (including its components and variables)
* **Configuration**: the value of variable attributes

There is one JSON file for each Component.
Each Component contains the definition of its Variables.
Each Variable contains the definition of its VariableCharacteristics,
VariableAttributes and VariableMonitoring.
The actual value of a Variable can be configured as part of the
VariableAttribute(s).

This is how a definition and configuration for the ``LocalAuthListCtrlr``
component could look like:

.. code-block:: json

  {
    "description": "Schema for LocalAuthListCtrlr",
    "name": "LocalAuthListCtrlr",
    "type": "object",
    "properties": {
      "LocalAuthListCtrlrAvailable": {
        "variable_name": "Available",
        "characteristics": {
          "supportsMonitoring": true,
          "dataType": "boolean"
        },
        "attributes": [
          {
            "type": "Actual",
            "mutability": "ReadOnly",
            "value": true
          }
        ],
        "description": "Local Authorization List is available.",
        "default": true,
        "type": "boolean"
      },
      "BytesPerMessageSendLocalList": {
        "variable_name": "BytesPerMessage",
        "characteristics": {
          "supportsMonitoring": true,
          "dataType": "integer"
        },
        "attributes": [
          {
            "type": "Actual",
            "mutability": "ReadOnly",
            "value": 4096
          }
        ],
        "description": "Maximum number of bytes in a SendLocalList message.",
        "type": "integer"
      },
      "LocalAuthListCtrlrEnabled": {
        "variable_name": "Enabled",
        "characteristics": {
          "supportsMonitoring": true,
          "dataType": "boolean"
        },
        "attributes": [
          {
            "type": "Actual",
            "mutability": "ReadWrite",
            "value": true
          }
        ],
        "description": "If this variable exists and reports a value of true, Local Authorization List is enabled.",
        "default": true,
        "type": "boolean"
      },
      "LocalAuthListCtrlrEntries": {
        "variable_name": "Entries",
        "characteristics": {
          "supportsMonitoring": true,
          "dataType": "integer"
        },
        "attributes": [
          {
            "type": "Actual",
            "mutability": "ReadOnly"
          }
        ],
        "description": "Amount of IdTokens currently in the Local Authorization List",
        "type": "integer"
      },
      "ItemsPerMessageSendLocalList": {
        "variable_name": "ItemsPerMessage",
        "characteristics": {
          "supportsMonitoring": true,
          "dataType": "integer"
        },
        "attributes": [
          {
            "type": "Actual",
            "mutability": "ReadOnly",
            "value": 250
          }
        ],
        "description": "Maximum number of records in SendLocalList",
        "type": "integer"
      },
      "LocalAuthListCtrlrStorage": {
        "variable_name": "Storage",
        "characteristics": {
          "unit": "B",
          "supportsMonitoring": true,
          "dataType": "integer"
        },
        "attributes": [
          {
            "type": "Actual",
            "mutability": "ReadOnly"
          }
        ],
        "description": "Indicates the number of bytes currently used by the Local Authorization List. MaxLimit indicates the maximum number of bytes that can be used by the Local Authorization List.",
        "type": "integer"
      },
      "LocalAuthListCtrlrDisablePostAuthorize": {
        "variable_name": "DisablePostAuthorize",
        "characteristics": {
          "supportsMonitoring": true,
          "dataType": "boolean"
        },
        "attributes": [
          {
            "type": "Actual",
            "mutability": "ReadWrite"
          }
        ],
        "description": "When set to true this variable disables the behavior to request authorization for an idToken that is stored in the local authorization list with a status other than Accepted, as stated in C14.FR.03.",
        "type": "boolean"
      }
    },
    "required": [
      "BytesPerMessageSendLocalList",
      "ItemsPerMessageSendLocalList",
      "LocalAuthListCtrlrEntries"
    ]
  }

You can change the components according to your needs, but note that the
definitions for the ``variable_name`` and ``characteristics`` are usually defined
by the OCPP 2.x specifications.
To configure a variable attribute value, specify the ``value`` for the attribute
type that you would like to configure.
In the example above, the actual value of the VariableAttribute of the Variable
``Enabled`` is set to ``true``. Note that not all variables have specified variable
attributes with a ``value``, e.g. ``LocalAuthListCtrlrEntries`` does not specify a
value. ``LocalAuthListCtrlrEntries`` is rather a telemetry than configuration,
so libocpp will set the value for this at runtime and therefore it is not
required to configure a value for it.
It's an example for a variable that is only defined, but not configured.

.. _tutorial-ocpp2-device-model-init:

Device Model initialization
---------------------------

The config files are parsed at startup and used to initialize an SQLite
database. Please see
`the documentation about the device model initialization <https://github.com/EVerest/EVerest/blob/main/lib/everest/ocpp/doc/v2/ocpp_201_device_model_initialization.md>`_
for detailed information about this process.

You should specify the path to the directory of your device model definitions
using the configuration parameter ``DeviceModelConfigPath``
of the OCPPmulti module within EVerest.
It shall point to the directory where the component files are located in these
two subdirectories:

* standardized
* custom

By default, the default value for ``DeviceModelConfigPath`` is pointing to the
installation directory of the component files.
You can modify the component according to your specific needs and the design of
your charging station.

Libocpp provides a device model configuration as a starting point
-----------------------------------------------------------------

You can define custom components and variables according to the requirements
and setup of your charging station. There are a lot of
standardized components and variables in OCPP 2.x that are required and used
in functional requirements of the specification. Please have
a look at the OCPP 2.x specifications for more information about each of the
standardized components and variables.
For this reason, it is recommended to use the
`device model definitions of libocpp <https://github.com/EVerest/EVerest/tree/main/lib/everest/ocpp/config/common/component_config>`_
as a starting point. This is an exemplary device model configuration for two
EVSEs.

The split between the two directories only has semantic reasons.
The **standardized** directory usually does not need to be modified since it
contains standardized components and variables that the specification refers
to in its functional requirements.
The **custom** directory is meant to be used for components that are custom
for your specific charging station.

The following sections explain important component and variables in order to
connect to a different CSMS or to enable certain features.

.. _tutorial-ocpp2-network-configuration:

Network Configuration
---------------------

OCPP 2.x uses **NetworkConfiguration** components in the device model to define
how the charging station connects to a CSMS. Each connection profile is stored
as a separate component instance (called a **slot**), and a priority list
determines the order in which slots are tried during connection and failover.

.. _tutorial-ocpp2-different-csms:

Connect to a different CSMS
^^^^^^^^^^^^^^^^^^^^^^^^^^^

Each connection profile is defined in its own JSON file under the device model
configuration directory. The number of slots is defined by your component
configuration - one JSON file per slot, as many as you need (see
:ref:`tutorial-ocpp2-adding-slots`). The shipped configuration provides two
slots as an example:

- ``component_config/standardized/NetworkConfiguration_1.json`` (slot 1)
- ``component_config/standardized/NetworkConfiguration_2.json`` (slot 2)

To connect to a different CSMS, modify the following variables in the
appropriate slot's JSON file:

- ``OcppCsmsUrl``: The WebSocket endpoint of the CSMS, **without** the
  charging-station identifier path segment (e.g. ``ws://csms.example.com:9000``
  or ``wss://csms.example.com:443``). The identifier from ``Identity`` is
  appended at connect time.
- ``SecurityProfile``: Defines the transport layer security level:

  - ``0``: No authentication, over ``ws://`` or over ``wss://`` with TLS and server certificate
    (OCPP 1.6 compatibility, disabled by default)
  - ``1``: Basic authentication over ``ws://``
  - ``2``: TLS with server certificate over ``wss://``
  - ``3``: TLS with mutual authentication (client + server certificates) over ``wss://``

- ``OcppInterface``: The network interface to use (``Wired0``--``Wired3``, ``Wireless0``--``Wireless3``, or ``Any``)
- ``OcppTransport``: The transport protocol (``JSON`` or ``SOAP``)
- ``MessageTimeout``: Message timeout in seconds (minimum 1)

Each slot can optionally override the charging station's identity and
authentication credentials:

- ``Identity``: Per-slot identity override. If empty, falls back to ``SecurityCtrlr.Identity``.
- ``BasicAuthPassword``: Per-slot password override. If empty, falls back to ``SecurityCtrlr.BasicAuthPassword``.

The global fallback values are configured in the ``SecurityCtrlr`` component:

- ``Identity`` in ``SecurityCtrlr``: The default identity of the charging station
- ``BasicAuthPassword`` in ``SecurityCtrlr``: The default password for HTTP Basic Authentication (SecurityProfile 1 or 2)

The **connection priority** is controlled by the ``NetworkConfigurationPriority``
variable in ``OCPPCommCtrlr``. This is a comma-separated list of slot numbers
that determines the order in which profiles are tried. For example, ``"1,2"``
means slot 1 is tried first; if it fails, slot 2 is tried, then back to slot 1
(round-robin failover). Only slots listed in the priority are used: the shipped
configuration lists only slot 1 (value ``"1"``) and deliberately keeps slot 2 as
an unlisted spare, because a slot listed in the priority (or currently active)
is write-protected at runtime; the runtime reconfiguration workflow relies on
populating a spare slot first (see the
:ref:`OCPPmulti module documentation <everest_modules_OCPPmulti>`).

.. note::

  For TLS (SecurityProfile 2 or 3), you must prepare the required certificates
  and private keys. Please see the documentation of the
  :ref:`EvseSecurity module <everest_modules_EvseSecurity>` for more information
  on how to set up the TLS connection for OCPP.

.. _tutorial-ocpp2-adding-slots:

Adding more network configuration slots
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

The component configuration defines which slots exist; the shipped
configuration contains two as an example. To add more:

1. **Create the JSON file.** Copy an existing slot file (e.g. ``NetworkConfiguration_1.json``)
   to a new file named ``NetworkConfiguration_N.json`` where ``N`` is your slot number.

2. **Update the instance number.** In the new file, change the ``"instance"`` field
   at the top level to match your slot number:

   .. code-block:: text

     {
       "name": "NetworkConfiguration",
       "instance": "3",
       ...
     }

3. **Configure the slot's variables.** ``OcppCsmsUrl``, ``SecurityProfile``,
   ``OcppInterface``, ``OcppTransport`` and ``MessageTimeout`` are all mandatory
   for a usable profile; a slot missing any of them is silently skipped by the
   failover. Note that ``NetworkConfiguration_2.json`` carries no defaults for
   these fields, so when copying it every one must be set explicitly;
   ``NetworkConfiguration_1.json`` carries defaults for everything except the URL.

4. **Add the slot to the priority list.** In ``OCPPCommCtrlr.json``, append the new
   slot number to the ``NetworkConfigurationPriority`` value (for example, change
   ``"1"`` to ``"1,3"``) - or leave it out to keep the slot as a runtime-writable
   spare. Also append it to the variable's characteristics
   ``valuesList``; runtime writes of the priority are validated against it, so a
   slot missing there cannot be added to the priority at runtime.

5. **Rebuild and restart.** The device model database is updated with the
   new slot on next startup. Values that were already changed at runtime (by the
   CSMS or via the consumer API) are protected from being overwritten by
   component-config values; editing an already-changed value in the JSON has no
   effect on a deployed station (see :ref:`howto-ocpp-storage-migration`).

.. _tutorial-ocpp2-migration:

Migration from legacy NetworkConnectionProfiles
^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^^

Older versions of libocpp stored all connection profiles as a single JSON array
blob in the ``InternalCtrlr.NetworkConnectionProfiles`` variable. The current
implementation stores each profile as individual device model variables in
per-slot ``NetworkConfiguration`` components.

**Automatic migration:** On startup, libocpp automatically detects and migrates
the legacy format. No manual action is required for existing deployments.
The migration works as follows:

1. If the ``NetworkConnectionProfiles`` blob is empty, no migration is needed.
2. If any existing ``NetworkConfiguration`` slot already has a configured
   ``OcppCsmsUrl``, migration is skipped (the new format is already in use).
3. Otherwise, each profile in the JSON array is written to its corresponding
   slot using the ``configurationSlot`` field from the blob as the slot number.
4. If a profile in the blob does not contain a ``basicAuthPassword``, the
   global ``SecurityCtrlr.BasicAuthPassword`` is used as a fallback.
5. After successful import, the blob is cleared to prevent re-running the
   migration on subsequent startups.

If you are setting up a new deployment, you do not need the legacy blob format.
Configure your connection profiles directly using the per-slot
``NetworkConfiguration_N.json`` files as described above. Make sure the
``InternalCtrlr.NetworkConnectionProfiles`` blob remains empty (its default)
so the migration step is skipped on first boot.

.. _tutorial-ocpp2-enable-pnc:

Enable Plug&Charge
------------------

In order to enable Plug&Charge, adjust your component files according to the
:doc:`Plug&Charge configuration documentation </how-to-guides/configure-pnc>`.

.. _tutorial-configure-ocpp2-everest:

Configuring the OCPPmulti module within EVerest
===============================================

To be able to follow the further explanations, you should be familiar with the configuration of EVerest modules.
Take a look into :doc:`EVerest Module Concept </explanation/detail-module-concept>` for that.

To configure the OCPPmulti module of EVerest, find the available configuration parameters
and carefully read the further explanations in the
:ref:`OCPPmulti module documentation <everest_modules_OCPPmulti>`
in order to configure it according to your needs.

In order to enable OCPP2.x in EVerest, you need to load the module in the EVerest configuration file and set up the module connections. The interfaces
provided and required by the OCPP module and its purposes are described in the :ref:`OCPPmulti module documentation <everest_modules_OCPPmulti>`.

The EVerest configuration file `config-sil-ocpp201.yaml <https://github.com/EVerest/EVerest/blob/main/config/config-sil-ocpp201.yaml>`_
which was used previously serves as a good example
for how the connections of the module could be set up.

Here is a quick list of things you should remember when adding OCPPmulti to your EVerest configuration file:

1. Load the OCPPmulti module by including it in the configuration file, and set its
   ``Mode`` config key to ``Only2``.

2. Make sure to add and connect the module requirements:

   - evse_manager (interface: energy_manager, 1 to 128 connections):
     OCPPmulti requires this connection in order to integrate with the charge control
     logic of EVerest.
     One connection represents one EVSE.
     In order to manage multiple EVSEs via one OCPP connection, multiple
     connections need to be configured in the EVerest config file.
     Module implementation typically used to fullfill this requirement:
     :ref:`EvseManager <everest_modules_EvseManager>`, implementation_id: evse
   - evse_energy_sink (interface: external_energy_limits, 0 to 128):
     OCPP optionally requires this connection to communicate smart charging
     limits received from the CSMS within EVerest.
     Typically EnergyNode modules are used to fullfill this requirement.
     Configure one EnergyNode module per EVSE and one extra for *evse id* zero.
     The EnergyNode for *evse id* zero represents the energy sink for the
     complete charging station.
     Module typically used to fullfill this requirement:
     :ref:`EnergyNode <everest_modules_EnergyNode>`, implementation_id: external_limits
     More information about the energy management setup can be found in the
     :ref:`EnergyManager module documentation <everest_modules_EnergyManager>`.
   - auth (interface: auth, 1): This connection is used to set the standardized
     ``ConnectionTimeout`` configuration key if configured and/or changed by the
     CSMS.
     Module typically used to fullfill this requirement:
     :ref:`Auth <everest_modules_Auth>`, implementation_id: main
   - reservation (interface: reservation, 1):
     This connection is used to apply reservation requests from the CSMS.
     Module typically used to fullfill this requirement:
     :ref:`Auth <everest_modules_Auth>`, implementation_id: reservation
   - system (interface: system, 1):
     This connection is used to execute and control system-wide operations that
     can be triggered by the CSMS, like log uploads, firmware updates, and
     resets.
     The :ref:`Linux_Systemd_Rauc module <everest_modules_Linux_Systemd_Rauc>` (implementation_id: main)
     can be used to fullfill this requirement.
     For simulation purposes, the :ref:`System module <everest_modules_System>` (implementation_id: main)
     can be used. Note that the latter is not meant to be used in production systems!
   - security (interface: evse_security, 1):
     This connection is used to execute security-related operations and to
     manage certificates and private keys.
     Module typically used to fullfill this requirement:
     :ref:`EvseSecurity <everest_modules_EvseSecurity>`, implementation_id: main
   - data_transfer (interface: ocpp_data_transfer, 0 to 1):
     This connection  is used to handle **DataTransfer.req** messages from the
     CSMS.
     A module implementing this interface can contain custom logic to handle the
     requests from the CSMS.
     A custom implementation for this interface is required to add custom
     handling.
   - display_message (interface: display_message, 0 to 1):
     This connection is used to allow the CSMS to display pricing or other
     information on the display of the charging station.
     In order to fulfill the requirements of the California Pricing whitepaper,
     it is required to connect a module implementing this interface.
     EVerest currently does not provide a display module that implements this
     interface.

3. Make sure to configure the OCPPmulti module as part of the token_provider (implementation_id: auth_provider) and token_validator (implementation_id: auth_validator)
   connections of the Auth module (if you use it). Please see the documentation of the auth module for more information.

4. In case you want to use the Plug&Charge feature, you must also add the EvseManager (implementation_id: token_provider) module to the connections of the
   Auth module.

You can also use the existing config examples as a guide.



----

**Authors**: Piet Gömpel
