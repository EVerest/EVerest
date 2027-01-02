.. _everest_modules_handwritten_EvseSecurity:

.. ============
.. EvseSecurity
.. ============

This module implements the
:ref:`evse_security interface <everest_interfaces_evse_security>`.
It wraps the functionality of the
`libevse-security <https://github.com/EVerest/libevse-security>`_
to provide access to security-related operations to other Everest modules such
as OCPP and ISO15118. These modules require similar security-related
operations and shared access to certificates and keys, which this module
facilitates.

For detailed information about the provided functionality, please refer to the
README within the
`libevse-security <https://github.com/EVerest/libevse-security>`_.

CA Certificate Domains
======================

The combination of ISO 15118 and OCPP defines several CA certificate domains
for charging stations, addressed and covered by this module:

* V2G root: Trust anchor for ISO 15118 TLS communication between the charging
  station and the electric vehicle.
* CSMS root: Trust anchor for TLS communication between the charging station
  and OCPP CSMS.
* MF root: Trust anchor of the manufacturer to verify firmware updates.
* MO root: Trust anchor of the Mobility Operator domain to verify contract
  certificates.

Module Configuration
====================

The following instructions describe how to configure the module parameters
mainly for two domains: OCPP communication and ISO 15118 communication.

A lot of configuration parameters specify directory or file paths from which
certificates and private keys are loaded or new certificates and keys are
written to. Please make sure that these paths are writeable for EVerest.

The ``csms_leaf_key_directory`` and ``secc_leaf_key_directory`` are restricted
to the user EVerest runs as (mode ``0700``) on startup, and generated private
keys are written with mode ``0600``. If a key directory is shared with the
corresponding certificate directory, the certificates in it are restricted as
well. Keys installed by other means keep the permissions they were installed
with. Modules receive the paths of keys and read the files themselves, so they
must run as the same user as this module, including modules started
standalone.

Configuration for OCPP
----------------------

In OCPP and OCPP security profiles, the security level of the connection is
specified as follows:

* SecurityProfile 0: Transport without basic authentication, unsecured for a
  ``ws://`` URL and TLS for a ``wss://`` URL
* SecurityProfile 1: Unsecured transport with basic authentication
* SecurityProfile 2: TLS with basic authentication
* SecurityProfile 3: TLS with client-side certificates

Only when TLS is used, that is with security profiles 2 or 3 or with security
profile 0 and a ``wss://`` URL, the configuration of this module is relevant
for the OCPP communication. In this case, the charging station acts as a TLS
client.

The ``csms_ca_bundle`` config parameter specifies a path to a file containing
trusted CSMS root certificates. The server certificate presented by the CSMS
server during the TLS handshake must be signed by one of the trusted root
certificates specified in this file. 

If new root certificates are installed using the ``install_ca_certificate``
command with the CSMS domain specified, the new CA certificate is installed
into the specified bundle and used for further validations.

Note: The OCPP modules in EVerest can be configured to also trust the
operating system's default verify paths. The parameter controlling this
behavior is ``UseSslDefaultVerifyPaths``. If configured to ``true``, the
``csms_ca_bundle`` need not necessarily be configured.

If security profile 3 is used, a mutual TLS (mTLS) connection shall be
established, so the CSMS server also verifies the client certificate. The
``csms_leaf_cert_directory`` and ``csms_leaf_key_directory`` need to be
configured for this. These parameters specify the directory of the client
certificate and key for the mTLS connection.

New CSMS client certificates can be installed using the
``update_leaf_certificate`` command with the CSMS domain specified. In OCPP,
new client certificates are installed by using the ``CertificateSigned.req``
message.

Elliptic curves for OCPP
^^^^^^^^^^^^^^^^^^^^^^^^

The Open Charge Alliance recommends phasing out P-256 and other curves with a
comparable strength, such as X25519, in the security advisory
`OCA-SecAdv-2026-001 <https://openchargealliance.org/oca-security-advisory-phase-out-of-p-256-in-ocpp-implementations/>`_.
The ``csms_prefer_p256`` config parameter selects what EVerest prefers:

.. list-table::
   :header-rows: 1

   * -
     - ``false`` (default)
     - ``true``
   * - New keys for the CSMS client certificate
     - P-384, CSR signed with SHA-384
     - P-256, CSR signed with SHA-256
   * - TLS connection to the CSMS
     - Hybrid post-quantum key exchange if OpenSSL supports it (3.5 or newer),
       then P-384. Signatures with SHA-384 first
     - Preferences of OpenSSL

The parameter does not disable anything: P-256 is accepted in both cases. An
installed client certificate stays in use until the next CSR. To migrate a
charging station, make sure that the CSMS and its CA support P-384, then let
the CSMS trigger a CSR with a ``TriggerMessage.req`` for
``SignChargingStationCertificate``. If a P-384 key cannot be generated on the
TPM, a P-256 key is generated instead.

A warning that refers to the advisory is logged when one of these curves is
used:

* by the connection to the CSMS: for the key exchange, the client certificate
  or any certificate in the chain of the CSMS including its root. It is logged
  again only if other curves are used.
* for a new key of the CSMS client certificate, once.
* by a firmware signing certificate, once per certificate.

Each of these is logged again after a restart. RSA keys are not reported.
Firmware signatures are accepted with SHA-256 and with SHA-384.

The parameter does not affect ISO 15118. ISO 15118-2 requires P-256 for its
certificates, so CSRs for V2G certificates use P-256 and no warning is logged
for them.

Configuration for ISO 15118
---------------------------

For ISO 15118 communication, the charging station provides a server endpoint
to which the electric vehicle connects. The communication may be secured using
TLS. TLS is mandatory for Plug&Charge. If TLS is used, the correct
configuration of the ``secc_leaf_cert_directory`` and
``secc_leaf_key_directory`` is required. These directories are used to locate
the server certificate and key for the ISO 15118 TLS server provided by the
charging station.

New V2G client certificates can be installed using the
``update_leaf_certificate`` command with the V2G domain specified. In OCPP,
new client certificates are installed by using the ``CertificateSigned.req``
message.

Private Key Password
--------------------

If private keys are generated in the process of generating a certificate
signing request (CSR), the private keys are not encrypted with a password.
Therefore, no password needs to be configured if all certificates are
installed using the ``generate_certificate_signing_request`` and
``update_leaf_certificate`` commands.

If existing certificates and private keys are to be installed, the
``private_key_password`` parameter specifies the password for encrypted
private keys. Please note that only one value can be configured for possibly
multiple encrypted private keys.

More about CSMS, V2G, MO and MF Bundles
---------------------------------------

* The ``v2g_ca_bundle`` is used to verify the installation of SECC leaf
  certificates using the ``update_leaf_certificate`` command.
* The ``csms_ca_bundle`` is used to verify the installation of CSMS leaf
  certificates using the ``update_leaf_certificate`` command.
* The ``mo_ca_bundle`` is used to verify contract certificates provided by the
  electric vehicle as part of the ISO 15118 Plug & Charge process.
* The ``mf_ca_bundle`` is used to verify firmware update files.

New root certificates can be installed in the specified domain using the
``install_ca_certificate`` command. A sub-CA certificate is accepted only if
its issuer is already in the bundle of that domain, so that it can be listed
and deleted by its hash data. Certificates that are not CA certificates are
rejected with ``InvalidCertificateChain``, sub-CA certificates without their
issuer with ``NoRootCertificateInstalled``.

Storage Limits and Garbage Collection
-------------------------------------

Every ``garbage_collect_time_s`` seconds, the module checks whether the
certificates and keys in the configured bundles and directories exceed
``max_fs_certificate_store_entries`` files or ``max_fs_usage_bytes`` bytes.
Only if one of the limits is exceeded, it deletes:

* expired leaf certificates and their keys, always keeping the newest ten
  certificate chains per leaf directory,
* keys without a matching certificate,
* keys of CSRs that did not receive a signed certificate within
  ``csr_expiry_s`` seconds.

``max_fs_certificate_store_entries`` also limits the installation of CA
certificates: ``install_ca_certificate`` with the V2G or MO domain is rejected
with ``CertificateStoreMaxLengthExceeded`` if the V2G and MO bundles together
already hold more certificates than this value.
