#############
How To Guides
#############

How-to guides are practical guides to solve dedicated problems.
If you already have some experience with EVerest, those guides might be for
you.

Find a fast way into a topic without going through all the basic details.

Have a look at this categorized list of all guides:

.. grid:: 1 2 2 3
   :gutter: 2

   .. grid-item-card:: Documenting EVerest
      :link: documenting-everest/index
      :link-type: doc

      How to write documentation for EVerest.

   .. grid-item-card:: Getting started with EVerest
      :link: getting-started/index
      :link-type: doc

      Hands-on getting started with or without hardware.

   .. grid-item-card:: Use the Error Framework
      :link: error-framework-howto
      :link-type: doc

      How to use the error framework to raise/clear errors and listen to these events.

   .. grid-item-card:: Configure Plug&Charge
      :link: configure-pnc
      :link-type: doc

      How to enable Plug&Charge in a EVerest configuration.

   .. grid-item-card:: Debug ISO 15118
      :link: debug-iso15118
      :link-type: doc

      How to debug ISO15118 communication of EVerest using Wireshark.

   .. grid-item-card:: Debug Modules
      :link: debug-modules
      :link-type: doc

      How to debug a single EVerest module.

   .. grid-item-card:: Cross-compile of EVerest
      :link: yocto-cross-compilation
      :link-type: doc

      How to cross-compile EVerest for your Yocto image using a Yocto SDK.

   .. grid-item-card:: Comply with Eichrecht
      :link: eichrecht
      :link-type: doc

      How to be compliant with German Eichrecht.

   .. grid-item-card:: Comply with UK Smart Charging Regulations
      :link: uk-smart-charging-regulations
      :link-type: doc

      How to be compliant with UK Smart Charging Regulations.

   .. grid-item-card:: Use Renesas MPU
      :link: renesas-mpu/index
      :link-type: doc

      How to use EVerest on Renesas RZ/G2L-MPU microprocessors.

   .. grid-item-card:: Apply Security Best Practices
      :link: security-best-practices
      :link-type: doc

      How to apply security best practices when deploying EVerest in a production environment.

   .. grid-item-card:: Bring up a Charger Setup
      :link: bringup/index
      :link-type: doc

      How to bring up all hard and software components of a charger in isolated test cases.

   .. grid-item-card:: Use the EVerest Development Container
      :link: devcontainer-usage/index
      :link-type: doc

      How to use a development container for EVerest development and sil testing.

   .. grid-item-card:: Choosing EVerest Version and Upgrading
      :link: choosing-version-and-upgrading
      :link-type: doc

      How to choose the right EVerest version and plan upgrades.

   .. grid-item-card:: Pionix Belay Box
      :link: pionix-belay-box
      :link-type: doc

      How to get started with the Pionix Belay Box, an AC charging station dev kit based on EVerest.

   .. grid-item-card:: Integrate Tariff and Cost
      :link: integrate-tariff-and-cost
      :link-type: doc

      How to subscribe to tariff and session cost updates from the consumer APIs, including OCPP-specific configuration.

   .. grid-item-card:: C++ Coding Guidelines
      :link: c++-coding-guidelines
      :link-type: doc

      How to contribute code to EVerest.
   .. grid-item-card:: Migrate OCPP 1.6 Storage to the Device Model
      :link: ocpp-storage-migration
      :link-type: doc

      How to migrate an existing OCPP 1.6 JSON configuration into the unified device model storage.

   .. grid-item-card:: Customize OCPP Error Reporting
      :link: ocpp-custom-error-mapping
      :link-type: doc

      How to change the codes, texts and device model components OCPP reports for EVerest errors.

   .. grid-item-card:: Add Components to the OCPP Device Model from an External Application
      :link: ocpp-device-model-external-owners
      :link-type: doc

      How an application outside EVerest adds its own components and variables to the OCPP device model and handles
      the writes to them.

   .. grid-item-card:: Matter-EVerest Bridge
      :link: matter-everest-bridge
      :link-type: doc

      How to build, install and run a bridge that exposes an EVerest charger as a Matter EVSE device
      (alpha, maintained by Adectio).

   .. grid-item-card:: Migrate from EvseV2G and IsoMux to Evse15118D20
      :link: iso15118-stack-migration
      :link-type: doc

      How to move a deployment from the removed EvseV2G and IsoMux modules to Evse15118D20.

   .. grid-item-card:: Control Connector Availability During a Firmware Update
      :link: firmware-update-connector-availability
      :link-type: doc

      How an update mechanism using the System API keeps connectors available for an update, decides after
      inspecting the package, and installs while the station is offline.

.. toctree::
    :maxdepth: 1
    :hidden:

    documenting-everest/index
    getting-started/index
    error-framework-howto
    configure-pnc
    debug-iso15118
    debug-modules
    yocto-cross-compilation
    eichrecht
    uk-smart-charging-regulations
    renesas-mpu/index
    security-best-practices
    bringup/index
    choosing-version-and-upgrading
    compatibility-testing
    pionix-belay-box
    integrate-tariff-and-cost
    devcontainer-usage/index
    c++-coding-guidelines
    ocpp-storage-migration
    ocpp-custom-error-mapping
    ocpp-device-model-external-owners
    matter-everest-bridge
    iso15118-stack-migration
    firmware-update-connector-availability
