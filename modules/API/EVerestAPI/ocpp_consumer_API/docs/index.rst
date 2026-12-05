.. _everest_modules_handwritten_ocpp_consumer_API:

.. *******************************************
.. ocpp_consumer_API
.. *******************************************

The complete API specification can be found in the

``docs/source/reference/EVerest_API/ocpp_consumer_API.yaml``

file in the source repository, or in the `AsyncAPI HTML documentation <../../../../api/ocpp_consumer_API/index.html>`_ automatically generated from it.

Remote start validation
=======================

The module provides ``remote_start_validator``. When OCPPmulti is connected to it and its
``RemoteStartValidationTimeoutMs`` is above ``0``, the application decides whether a remote start of the CSMS is
accepted (see :ref:`handwritten_ocppmulti_requires-remote_start_validator`):

#. EVerest publishes the request on ``e2m/validate_remote_start``. Its ``timeout_ms`` is the time the reply may
   take; it is the value configured in OCPPmulti, this module has no timeout of its own for it.
#. The application replies ``Accepted`` or ``Rejected`` on the ``replyTo`` topic of the request.
#. EVerest publishes ``e2m/remote_start_validation_outcome`` with the ``request_id`` of the request, the result this
   module returned to EVerest and its ``source``.
#. EVerest publishes ``e2m/remote_start_result`` with the ``request_id`` and what the CSMS was told.

``config/config-sil-ocpp-API.yaml`` connects the two modules and leaves the validation switched off.

OCPP communication is blocked until the reply arrives. The application therefore has to answer from state it
already has and must not send a command of this API, such as ``data_transfer_outgoing``, and wait for its reply
before answering: that reply cannot arrive while the remote start is being validated.

A command of the application that waits for the CSMS, such as ``data_transfer_outgoing``, holds back the
delivery of the application's messages until it has returned, the reply to a validation request included. A remote
start that has to be validated meanwhile is rejected with the ``source`` ``Timeout``.

Without a usable reply the remote start is rejected. The ``source`` of the outcome tells why:

* ``Application``: the reply of the application was used.
* ``Timeout``: no reply arrived within ``timeout_ms``. A reply that arrives later is ignored.
* ``InvalidReply``: the reply did not match its schema.
* ``CommunicationCheckFailed``: the communication check had failed, so the application was not asked.

To detect a reply that came too late, watch the outcome for the ``request_id``: if its ``source`` is not
``Application``, the reply was not used.

The outcome is what this module returned, not yet what the CSMS was told: OCPPmulti rejects the remote start if the
outcome does not reach it within 500 ms after the timeout or, in OCPP 2.x, if the charging profile of the request
cannot be stored. ``e2m/remote_start_result`` carries the status of the response sent to the CSMS and, on
``Rejected``, the reason the charging station gave. Use it to know whether the remote start goes ahead.

The communication check is not required for the validation. While it is failing, requests are rejected at once
instead of after the timeout. With the check disabled, an application that is not running is noticed only by the
timeout of each request.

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
