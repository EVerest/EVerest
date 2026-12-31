// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <optional>
#include <stdexcept>
#include <vector>

#include <evse_security/crypto/interface/crypto_types.hpp>
#include <evse_security/evse_types.hpp>
#include <evse_security/utils/evse_filesystem_types.hpp>

namespace evse_security {

/// @brief All cryptography suppliers must conform to this class. Do not
/// use this class directly, just include the evse_crypto.hpp
class AbstractCryptoSupplier {
public:
    /// @brief Name of supplier, char is not required to be released
    static const char* get_supplier_name();

    /// @brief Get the Organization (O) from a certificate
    /// @param handle Certificate handle
    /// @return Organization string or empty if not present
    static std::string x509_get_organization(X509Handle* handle);

    /// @brief Get the Organizational Unit (OU) from a certificate
    /// @param handle Certificate handle
    /// @return Organizational Unit string or empty if not present
    static std::string x509_get_organizational_unit(X509Handle* handle);

    /// @brief Get the Country (C) from a certificate
    /// @param handle Certificate handle
    /// @return Country string or empty if not present
    static std::string x509_get_country(X509Handle* handle);

    /// @brief Get the State/Province (ST) from a certificate
    /// @param handle Certificate handle
    /// @return State string or empty if not present
    static std::string x509_get_state(X509Handle* handle);

    /// @brief Get the Locality (L) from a certificate
    /// @param handle Certificate handle
    /// @return Locality string or empty if not present
    static std::string x509_get_locality(X509Handle* handle);

    /// @brief Get the Domain Component (DC) from a certificate
    /// @param handle Certificate handle
    /// @return Domain Component string or empty if not present
    static std::string x509_get_domain_component(X509Handle* handle);

    /// @brief Get the Key Usage extension from a certificate
    /// @param handle Certificate handle
    /// @return The typed key usage value; 'present' is false if the extension is absent
    static KeyUsage x509_get_key_usage(X509Handle* handle);

    /// @brief Get the Basic Constraints extension from a certificate
    /// @param handle Certificate handle
    /// @return The typed basic constraints value; 'present' is false if the extension is absent
    static BasicConstraints x509_get_basic_constraints(X509Handle* handle);

    /// @brief Get the elliptic curve of the certificate's public key, if it is an EC key
    /// @param handle Certificate handle
    /// @return The curve, EllipticCurve::Unknown for an EC key on an unrecognised curve,
    /// or std::nullopt for a non-EC key
    static std::optional<EllipticCurve> x509_get_curve(X509Handle* handle);

    /// @brief Get the Subject Key Identifier extension from a certificate
    /// @param handle Certificate handle
    /// @return Subject Key Identifier string, or empty if not present
    static std::string x509_get_subject_key_identifier(X509Handle* handle);

    /// @brief Get the Authority Key Identifier extension from a certificate
    /// @param handle Certificate handle
    /// @return Authority Key Identifier string, or empty if not present
    static std::string x509_get_authority_key_identifier(X509Handle* handle);

    /// @brief Get the CRL Distribution Points extension from a certificate
    /// @param handle Certificate handle
    /// @return Comma-separated list of CRL distribution point URIs, or empty if not present
    static std::string x509_get_crl_distribution_points(X509Handle* handle);

    /// @brief Get the notBefore validity field as ISO 8601 UTC (e.g. "2026-09-29T08:20:03Z"), or empty if not present
    static std::string x509_get_not_before(X509Handle* handle);

    /// @brief Get the notAfter validity field as ISO 8601 UTC, or empty if not present
    static std::string x509_get_not_after(X509Handle* handle);

    /// @brief Get the Subject Public Key size in bits as a decimal string, or empty
    static std::string x509_get_public_key_bits(X509Handle* handle);

    /// @brief Get the Extended Key Usage extension as a comma-separated OID list, or empty if not present
    static std::string x509_get_extended_key_usage(X509Handle* handle);

    /// @brief Get the Certificate Policies extension as a comma-separated OID list, or empty if not present
    static std::string x509_get_certificate_policies(X509Handle* handle);

    /// @brief Get the Authority Information Access extension as a comma-separated URI list, or empty if not present
    static std::string x509_get_authority_info_access(X509Handle* handle);

    /// @brief If any TPM operations are supported
    static bool supports_tpm();
    static bool supports_tpm_key_creation();
    /// @brief  If creation from a custom provider is supported
    static bool supports_custom_key_creation();

    // Key utilities
    static bool generate_key(const KeyGenerationInfo& generation_info, KeyHandle_ptr& out_key);

    /// @brief Loads all certificates from the string data that can contain multiple cetifs
    static std::vector<X509Handle_ptr> load_certificates(const std::string& data, const EncodingFormat encoding);

    // X509 certificate utilities
    static std::string x509_to_string(X509Handle* handle);
    static std::string x509_get_responder_url(X509Handle* handle);
    static std::string x509_get_key_hash(X509Handle* handle);
    /// @brief Name of the public key algorithm: the EC curve name for EC keys (e.g. "prime256v1",
    /// "secp521r1"), otherwise the key type name (e.g. "ED448", "RSA"). Empty on error.
    static std::string x509_get_public_key_algorithm(X509Handle* handle);
    static std::string x509_get_serial_number(X509Handle* handle);
    static std::string x509_get_issuer_name_hash(X509Handle* handle);
    static std::string x509_get_common_name(X509Handle* handle);
    static std::string x509_get_issuer_common_name(X509Handle* handle);
    static std::string x509_get_issuer_organization(X509Handle* handle);
    static std::string x509_get_issuer_organizational_unit(X509Handle* handle);
    static std::string x509_get_issuer_country(X509Handle* handle);
    static std::string x509_get_issuer_state(X509Handle* handle);
    static std::string x509_get_issuer_locality(X509Handle* handle);
    static std::string x509_get_issuer_domain_component(X509Handle* handle);
    static bool x509_has_extension(X509Handle* handle, const std::string& name);
    static bool x509_is_extension_critical(X509Handle* handle, const std::string& name);

    /// @brief Returns the time validity for a certificate
    /// @param out_valid_in Valid in amount of seconds. A negative value is in the past, a positive one is in the future
    /// (not yet valid)
    /// @param out_valid_to Valid amount of seconds. A negative value is in the past (expired), a positive one is in the
    /// future
    static bool x509_get_validity(X509Handle* handle, std::int64_t& out_valid_in, std::int64_t& out_valid_to);

    static bool x509_is_selfsigned(X509Handle* handle);
    static bool x509_is_ca(X509Handle* handle);
    static bool x509_is_child(X509Handle* child, X509Handle* parent);
    static bool x509_is_equal(X509Handle* a, X509Handle* b);

    static X509Handle_ptr x509_duplicate_unique(X509Handle* handle);

    /// @brief Verifies the provided target against the certificate chain
    /// @param target       Target to verify
    /// @param parents      Parents chain, until the root
    /// @param untrusted_subcas Intermediate certificates that may be used to build the chain
    /// @param allow_future_certificates If the target is not yet valid, verify the whole chain at the target's
    /// notBefore instead of the current time
    /// @param dir_path     Optional directory path that can be used for certificate store lookup
    /// @param file_path    Optional certificate file path that can be used for certificate store lookup
    /// @return
    static CertificateValidationResult
    x509_verify_certificate_chain(X509Handle* target, const std::vector<X509Handle*>& parents,
                                  const std::vector<X509Handle*>& untrusted_subcas, bool allow_future_certificates,
                                  const std::optional<fs::path> dir_path, const std::optional<fs::path> file_path);

    /// @brief Checks if the private key is consistent with the provided handle
    static KeyValidationResult x509_check_private_key(X509Handle* handle, std::string private_key,
                                                      std::optional<std::string> password);

    /// @brief Verifies the signature with the certificate handle public key against the data
    static bool x509_verify_signature(X509Handle* handle, const std::vector<std::uint8_t>& signature,
                                      const std::vector<std::uint8_t>& data);

    /// @brief Generates a certificate signing request with the provided parameters
    static CertificateSignRequestResult x509_generate_csr(const CertificateSigningRequestInfo& generation_info,
                                                          std::string& out_csr);

    // Digesting/decoding utils
    static bool digest_file_sha256(const fs::path& path, std::vector<std::uint8_t>& out_digest);

    static bool base64_decode_to_bytes(const std::string& base64_string, std::vector<std::uint8_t>& out_decoded);
    static bool base64_decode_to_bytes(const char* base64, std::size_t length, std::vector<std::uint8_t>& out_decoded);
    static bool base64_decode_to_string(const std::string& base64_string, std::string& out_decoded);

    static bool base64_encode_from_bytes(const std::vector<std::uint8_t>& bytes, std::string& out_encoded,
                                         Base64LineBreaks line_breaks = Base64LineBreaks::Every64Characters);
    static bool base64_encode_from_bytes(const std::uint8_t* bytes, std::size_t length, std::string& out_encoded,
                                         Base64LineBreaks line_breaks = Base64LineBreaks::Every64Characters);
    static bool base64_encode_from_string(const std::string& string, std::string& out_encoded,
                                          Base64LineBreaks line_breaks = Base64LineBreaks::Every64Characters);
};

} // namespace evse_security