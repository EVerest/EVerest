.. _everest_modules_handwritten_ocpp_consumer_API:

.. *******************************************
.. ocpp_consumer_API
.. *******************************************

The complete API specification can be found in the

``docs/source/reference/EVerest_API/ocpp_consumer_API.yaml``

file in the source repository, or in the `AsyncAPI HTML documentation <../../../../api/ocpp_consumer_API/index.html>`_ automatically generated from it.

Remote start validation
=======================

The topics ``e2m/remote_start_validation_request``, ``m2e/remote_start_verdict`` and ``e2m/remote_start_result``
let an application accept or reject a remote start of the CSMS. They are experimental. The module only forwards
them; the behavior is described in the :ref:`OCPPmulti documentation <handwritten_ocppmulti_remote-start-validation>`.

Variable addressing
===================

``get_variables`` / ``set_variables`` / ``monitor_variables`` /
``monitor_and_get_variables`` use canonical component/variable addressing
(e.g. component ``OCPPCommCtrlr``, variable ``HeartbeatInterval``), identical
for OCPP 1.6 and 2.x. The OCPP 1.6 key-only
form (empty ``component.name``, ``variable.name`` = :term:`configuration key`) is
deprecated: it is only accepted while OCPP 1.6 is active and will be removed
per the deprecation policy. See the "Configuration access" and "Migration from
OCPP 1.6 key addressing" sections in the OCPPmulti module documentation
(:ref:`everest_modules_OCPPmulti`) for examples and the migration
guide.

Registered variables
====================

Variables that an external application registers through the
:ref:`ocpp_device_model_API <everest_modules_handwritten_ocpp_device_model_API>` are read and watched like any other
variable. A ``set_variables`` to a ``ReadWrite`` registered variable is passed to its owner like a write of the CSMS;
one to a ``ReadOnly`` registered variable is rejected. See :ref:`howto-ocpp-device-model`.
