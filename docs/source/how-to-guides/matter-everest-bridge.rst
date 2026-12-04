.. _htg_matter_everest_bridge:

#####################
Matter-EVerest Bridge
#####################

.. warning::

   The Matter-EVerest Bridge is **alpha** software. Interfaces, command line
   options and behaviour may change between releases. It is not currently part 
   of the EVerest project due to the fact that most of the code is based on the
   very large open source Matter SDK (See project-chip/connectedhomeip 
   <https://github.com/project-chip/connectedhomeip>).
   
   It is currently maintained by Adectio Ltd. and the Matter-Everest bridge source code
   is hosted on GitHub under the `adectio <https://github.com/adectio/>`_ organisation.

The Matter-EVerest Bridge exposes an EVerest charger as a
`Matter <https://csa-iot.org/all-solutions/matter/>`_ Energy EVSE device.
Matter controllers (for example a home energy management system or a smart
home app) can then read the charger state and control charging, without
needing to know anything about EVerest or OCPP.

This page describes release **v1.2.1** (1 December 2026).

.. contents:: On this page
   :local:
   :depth: 2

********
Overview
********

Matter background
=================

Matter is an application layer protocol that runs over IPv6. It works across
Ethernet, Wi-Fi and Thread networks. Bluetooth LE is used during
commissioning to give a new device its Wi-Fi or Thread network credentials.
Commissioning also joins the device into a security domain called a
*Fabric*.

Matter devices, such as an EVSE, act as *servers*. Matter controllers act as
*clients* that read device status and send commands to the device.

.. image:: images/matter-everest-bridge/matter-devices-and-controllers.png
   :align: center
   :width: 500px

How the bridge connects to EVerest
==================================

EVerest provides stable APIs over MQTT for inter-module communication. The
bridge is a separate binary, ``chip-evse-app``, that runs on the same
charger as the EVerest stack. The bridge is a Matter device on the network
side, and an MQTT client of the EVerest API modules on the local side.

.. image:: images/matter-everest-bridge/matter-everest-integration.png
   :align: center

The bridge is built from a fork of the
`project-chip/connectedhomeip <https://github.com/project-chip/connectedhomeip>`_
Matter SDK:
`adectio/connectedhomeip-everest <https://github.com/adectio/connectedhomeip-everest>`_
(branch ``everest_matter``).

What is new in v1.2.1
=====================

v1.2.1 adds a build container to the fork in
``examples/evse-app/linux/docker/``. It provides ``libmosquitto`` for the
host and the ``aarch64`` sysroot and keeps the Matter environment between
runs, see :ref:`htg_matter_everest_bridge_build`. It also adds an example
``systemd`` unit file in ``examples/evse-app/linux/service/`` to start the
bridge at boot, see :ref:`htg_matter_everest_bridge_service`.

v1.2.0 built on the earlier releases, which added the basic EVerest
integration. It added:

-  Bug fixes from upstream ``project-chip/connectedhomeip``.
-  Matter Commodity Price and Electrical Grid Conditions client support, so
   the EVSE can receive tariff and grid carbon forecasts from a Matter price
   server.
-  Plugin support. The *EVSE Pro* plugin adds a price-aware scheduling
   algorithm. The plugin is available separately from Adectio as a git
   submodule. Contact Adectio Ltd. at `info@adectio.com <mailto:info@adectio.com>`_.

Release downloads:

-  Bridge:
   `v1.2.1-everest-2026.02.1 <https://github.com/adectio/connectedhomeip-everest/releases/tag/v1.2.1-everest-2026.02.1>`_
-  Compatible price server and demo UI:
   `matterjs-evse-demoui 1.2.0 <https://github.com/adectio/matterjs-evse-demoui/releases/tag/1.2.0>`_

*****************
EVerest API usage
*****************

The bridge is tested against EVerest release **2026.02.1**. It uses the
following EVerest API topics. ``{evse_manager_module_id}``,
``{error_history_module_id}`` and ``{external_energy_limits_module_id}`` are
the module IDs of the corresponding API modules in your EVerest
configuration.

EvseManager API (EVerest to Matter):

.. code-block:: text

   everest_api/1/evse_manager_consumer/{evse_manager_module_id}/e2m/hw_capabilities
   everest_api/1/evse_manager_consumer/{evse_manager_module_id}/e2m/ev_info
   everest_api/1/evse_manager_consumer/{evse_manager_module_id}/e2m/powermeter
   everest_api/1/evse_manager_consumer/{evse_manager_module_id}/e2m/enforced_limits
   everest_api/1/evse_manager_consumer/{evse_manager_module_id}/e2m/ac_pp_ampacity
   everest_api/1/evse_manager_consumer/{evse_manager_module_id}/e2m/session_event
   everest_api/1/evse_manager_consumer/{evse_manager_module_id}/e2m/session_info

EvseManager API (Matter to EVerest):

.. code-block:: text

   everest_api/1/evse_manager_consumer/{evse_manager_module_id}/m2e/pause_charging
   everest_api/1/evse_manager_consumer/{evse_manager_module_id}/m2e/resume_charging

ErrorHistory API, used to map EVerest errors to Matter EVSE faults:

.. code-block:: text

   everest_api/1/error_history_consumer/{error_history_module_id}/e2m/error_raised
   everest_api/1/error_history_consumer/{error_history_module_id}/e2m/error_cleared

ExternalEnergyLimits API, used for circuit capacity and external limits:

.. code-block:: text

   everest_api/1/external_energy_limits_consumer/{external_energy_limits_module_id}/m2e/set_external_limits

The bridge uses these defaults, which can be changed with command line
options:

.. list-table::
   :header-rows: 1
   :widths: 35 25 40

   * - Setting
     - Default
     - Command line option
   * - MQTT broker
     - ``127.0.0.1:1883``
     - (none)
   * - EvseManager API module ID
     - ``evse_manager_api``
     - (none)
   * - ErrorHistory API module ID
     - ``error_history_1``
     - ``--everest-error-history-module-id``
   * - Error origin module ID
     - ``bsp_1``
     - ``--everest-error-origin-module-id``
   * - ExternalEnergyLimits API module ID
     - (not set)
     - ``--everest-external-energy-limits-module-id``

******************
Build and install
******************

Assumptions
===========

-  The target hardware already runs an EVerest EVSE stack.
-  The target is a Linux ``aarch64`` system.
-  The bridge has been tested on an NXP i.MX93 EVK (EVSE side) with an NXP
   RT1064 EVK (EV side). The i.MX93 image was built with Yocto and flashed
   to an SD card.

.. note::

   Building the bridge is optional. A prebuilt ``arm64`` binary is attached to
   the `GitHub release <https://github.com/adectio/connectedhomeip-everest/releases/tag/v1.2.1-everest-2026.02.1>`_.
   If you use the prebuilt binary, go to :ref:`htg_matter_everest_bridge_copy`.

Get the source
==============

Clone the Adectio fork of the Matter SDK and switch to the ``everest_matter``
branch:

.. code-block:: bash

   git clone https://github.com/adectio/connectedhomeip-everest.git -b everest_matter
   cd connectedhomeip-everest

.. _htg_matter_everest_bridge_build:

Build the arm64 binary
======================

The fork includes a build container in ``examples/evse-app/linux/docker/``.
It extends the Matter SDK build image, which already contains an ``aarch64``
sysroot, with ``libmosquitto`` for both the host and the sysroot. The bridge
uses ``libmosquitto`` to talk to the EVerest MQTT broker. The container's
`README <https://github.com/adectio/connectedhomeip-everest/blob/everest_matter/examples/evse-app/linux/docker/README.md>`_
describes all options.

From the repository root, build the binary:

.. code-block:: bash

   examples/evse-app/linux/docker/run.sh \
     ./scripts/build/build_examples.py --target linux-arm64-evse-clang build

``run.sh`` starts a fresh container for each command and removes it
afterwards. The build output stays in your checkout, and the Pigweed
environment is kept in a Docker volume, so only the first run is slow.

.. note::

   The first run downloads the Matter SDK build image (about 80 GB), builds
   the container image, and bootstraps the Matter environment. This can take
   tens of minutes. Later runs start building straight away.

The binary ``out/linux-arm64-evse-clang/chip-evse-app`` is about 70 MB
because it contains debug symbols. Strip it to reduce it to about 5 MB:

.. code-block:: bash

   examples/evse-app/linux/docker/run.sh llvm-strip out/linux-arm64-evse-clang/chip-evse-app

To work inside the container instead, run ``run.sh`` without arguments to
open a shell in the repository, then ``source scripts/activate.sh`` before
you build.

The container runs as root, so the files it creates under ``out/`` are owned
by root on the host.

.. _htg_matter_everest_bridge_copy:

Copy the binary to the target
=============================

Copy the binary to the target with ``scp``. Replace the IP address with the
address of your target:

.. code-block:: bash

   scp out/linux-arm64-evse-clang/chip-evse-app root@172.24.0.110:/home/root/

Run the bridge
==============

Make sure the EVerest stack is running and connected to its MQTT broker.
Then start the bridge on the target, either over SSH directly:

.. code-block:: bash

   ssh root@172.24.0.110 -C /home/root/chip-evse-app

or from a shell on the target:

.. code-block:: bash

   /home/root/chip-evse-app

Press ``Ctrl+C`` to stop the bridge. To start the bridge at boot instead,
see :ref:`htg_matter_everest_bridge_service`.

.. image:: images/matter-everest-bridge/chip-evse-app-startup.png
   :align: center

When the bridge connects to EVerest, it logs the MQTT connection and each
EVerest API topic it subscribes to:

.. image:: images/matter-everest-bridge/chip-evse-app-mqtt-subscriptions.png
   :align: center

.. note::

   By default the bridge stores its Matter commissioning data in
   ``/tmp/chip_kvs``. This file does not survive a reboot, so after a reboot
   the EVSE must be commissioned again.

   To factory reset the EVSE, delete ``/tmp/chip_kvs`` before you start
   ``chip-evse-app``. To keep the commissioning data across reboots, use the
   ``--KVS <path>`` option to store the file in a persistent location.

.. _htg_matter_everest_bridge_service:

Start the bridge automatically at boot
======================================

To start the bridge when the target boots, and restart it if it fails, run it
as a ``systemd`` service. The fork includes an example unit file,
``examples/evse-app/linux/service/chip-evse-app.service``. The
`service README <https://github.com/adectio/connectedhomeip-everest/blob/everest_matter/examples/evse-app/linux/service/README.md>`_
describes the installation steps.

The example unit file:

-  starts the bridge after the ``mosquitto`` and ``everest`` services and
   the network are up,
-  runs ``/home/root/chip-evse-app`` with the default commissioning values,
-  stores the commissioning data in ``/home/root/evse.bin``, so the EVSE stays
   commissioned after a reboot,
-  restarts the bridge 5 seconds after a failure, and stops trying if it
   fails more than 10 times in 5 minutes,
-  reads optional environment variables from ``/etc/default/chip-evse-app``.

To change the command line options, edit the ``ExecStart`` line in the unit
file before you copy it to the target.

Copy the binary and the unit file to the target:

.. code-block:: bash

   scp out/linux-arm64-evse-clang/chip-evse-app root@172.24.0.110:/home/root/
   scp examples/evse-app/linux/service/chip-evse-app.service root@172.24.0.110:/etc/systemd/system/

On the target, enable and start the service, then check its status:

.. code-block:: bash

   systemctl daemon-reload
   systemctl enable chip-evse-app
   systemctl start chip-evse-app
   systemctl status chip-evse-app

Use ``systemctl stop chip-evse-app`` to stop the bridge, and
``systemctl disable chip-evse-app`` to stop it starting at boot. Stop the
service before you run ``chip-evse-app`` by hand, because only one instance
can use the Matter port.

To factory reset the EVSE when it runs as a service, stop the service,
delete ``/home/root/evse.bin`` and start the service again.

View the bridge logs
--------------------

When the bridge runs as a service, its log output goes to the ``systemd``
journal. Use ``journalctl`` on the target to read it:

.. list-table::
   :header-rows: 1
   :widths: 55 45

   * - Command
     - Shows
   * - ``journalctl -u chip-evse-app -n 50``
     - The last 50 lines
   * - ``journalctl -u chip-evse-app -f``
     - New lines as they are logged, like ``tail -f``
   * - ``journalctl -u chip-evse-app --since '1 hour ago' -o short-full``
     - The last hour, with full timestamps
   * - ``journalctl -u chip-evse-app --no-pager``
     - All logs, without a pager

*****************************
Matter-JS EVSE demo UI
*****************************

The `matterjs-evse-demoui <https://github.com/adectio/matterjs-evse-demoui/releases/tag/1.2.0>`_
project is a browser-based Matter commissioner and controller, built on
`matter.js <https://github.com/project-chip/matter.js>`_. Use it to
commission and control the bridge.

Version 1.2.0 also contains a Matter price server. The price server
publishes time-varying electricity prices and grid carbon intensity to other
Matter devices so they can choose when to run.

.. image:: images/matter-everest-bridge/matter-demo-architecture.png
   :align: center

The commissioner joins the price server and the EVSE into the same Fabric.
Matter binding links the EVSE to the price server, so the EVSE receives price
and greenhouse gas (GHG) forecast updates. The controller can then:

-  enable and disable charging,
-  set charging targets (departure time and energy or SoC),
-  write ``UserMaximumChargeCurrent``,
-  read the Device Energy Management (DEM) power forecast,
-  read power, voltage and current.

Install and start the demo UI
=============================

The demo UI runs on Linux or WSL. It has also been tested on a Raspberry Pi
running balenaOS.

.. code-block:: bash

   git clone https://github.com/adectio/matterjs-evse-demoui.git
   cd matterjs-evse-demoui
   npm install
   npm run dev

Wait until the log shows that the demo is available at
``http://127.0.0.1:3000``.

Step 1: Configure the price source
==================================

Open ``http://localhost:3000/`` in a browser. On the **Configuration** page,
select the tariff that the price server publishes to Matter devices.

.. image:: images/matter-everest-bridge/demoui-configuration.png
   :align: center

Step 2: Check the price and grid forecast
=========================================

Open **Price & Grid Forecast** and check that the price and grid carbon
forecasts are shown.

.. image:: images/matter-everest-bridge/demoui-price-forecast.png
   :align: center

Step 3: Commission the price server
===================================

On the **Admin** page, click **Commission price server** to add the price
server to the Fabric.

.. image:: images/matter-everest-bridge/demoui-commission-price-server.png
   :align: center

Step 4: Commission the EVSE
===========================

Make sure the bridge is ready for commissioning. If the EVSE was already
commissioned, factory reset it first (see `Run the bridge`_).

On the **Admin** page, enter the default commissioning values and click
**Commission device**:

-  Setup PIN: ``20202021``
-  Long discriminator: ``3840``

.. image:: images/matter-everest-bridge/demoui-commission-evse.png
   :align: center

.. warning::

   The default setup PIN and discriminator are test values. Do not use them
   in a product.

Step 5: Link the EVSE to the price server
=========================================

After Matter-EVerest bridge version v1.2.0 onwards, the EVSE is automatically bound to the price server.
If it is not, click **Link to price server** next to the EVSE in the
commissioned devices list.

.. image:: images/matter-everest-bridge/demoui-link-price-server.png
   :align: center

*****************
Using the bridge
*****************

Enable and disable charging
===========================

The **EVSE** page shows the charger status, the power meter values, the
charging preferences and the user charge limit.

-  **Enable charging** starts charging.
-  **Disable charging** pauses charging. **Enable charging** resumes it.

.. image:: images/matter-everest-bridge/demoui-evse-status.png
   :align: center

Charging preferences
====================

On the **Charging preferences** page, select the days of the week and add
one or more departure targets per day, for example:

-  07:00, 50 % SoC or 80 miles
-  19:00, 70 % SoC or 80 miles

.. note::

   The bridge does not report the vehicle SoC yet. The bridge uses the
   fallback added range together with the vehicle efficiency to calculate
   the energy required.

.. image:: images/matter-everest-bridge/demoui-charging-preferences.png
   :align: center

Price-aware charging schedule
=============================

When the EVSE knows the price forecast, the GHG forecast, the maximum charge
current and the charging targets, it calculates a charging schedule. The EVSE
publishes the schedule as a Device Energy Management forecast, which the demo
UI shows on the **EVSE** page.

The schedule is calculated on the charger, inside the bridge, not in the
Matter controller. The charging targets are persisted on the charger itself, so in the 
event of a power outage, the charging targets are retained and the schedule can be automatically
recalculated once power is restored.

.. image:: images/matter-everest-bridge/demoui-evse-optimiser.png
   :align: center

Change the **Maximum current** and click **Apply limit** to see the effect on
the schedule. For example, at 16 A the schedule has less freedom to use the
cheapest slots: in this example the planned cost increases from £8.18 to
£8.39 and the planned CO₂ increases from 4.42 kg to 4.54 kg.

.. image:: images/matter-everest-bridge/demoui-evse-optimiser-16a.png
   :align: center

********************
Support and contact
********************

The Matter-EVerest Bridge is an alpha release. Report problems in the issue
tracker of the
`adectio/connectedhomeip-everest <https://github.com/adectio/connectedhomeip-everest/issues>`_
repository. For other questions, contact Adectio Ltd. at
`info@adectio.com <mailto:info@adectio.com>`_.

Copyright © 2026 Adectio Ltd.

Matter is a trademark of the Connectivity Standards Alliance.
