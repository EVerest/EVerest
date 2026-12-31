// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#ifdef LIBEVSE_CRYPTO_SUPPLIER_OPENSSL

#include <evse_security/crypto/interface/crypto_supplier.hpp>

namespace evse_security {

class OpenSSLSupplier : public AbstractCryptoSupplier {
public:
    static const char* get_supplier_name();

    static bool supports_tpm();
    static bool supports_tpm_key_creation();
    static bool supports_custom_key_creation();

    static bool generate_key(const KeyGenerationInfo& key_info, KeyHandle_ptr& out_key);

    static std::vector<X509Handle_ptr> load_certificates(const std::string& data, const EncodingFormat encoding);

    static std::string x509_to_string(X509Handle* handle);
    static std::string x509_get_organization(X509Handle* handle);
    static std::string x509_get_organizational_unit(X509Handle* handle);
    static std::string x509_get_responder_url(X509Handle* handle);
    static std::string x509_get_key_hash(X509Handle* handle);
    static std::string x509_get_public_key_algorithm(X509Handle* handle);
    static std::string x509_get_serial_number(X509Handle* handle);
    static std::string x509_get_issuer_name_hash(X509Handle* handle);
    static std::string x509_get_country(X509Handle* handle);
    static std::string x509_get_state(X509Handle* handle);
    static std::string x509_get_locality(X509Handle* handle);
    static std::string x509_get_domain_component(X509Handle* handle);
    static std::string x509_get_issuer_common_name(X509Handle* handle);
    static std::string x509_get_issuer_organization(X509Handle* handle);
    static std::string x509_get_issuer_organizational_unit(X509Handle* handle);
    static std::string x509_get_issuer_country(X509Handle* handle);
    static std::string x509_get_issuer_state(X509Handle* handle);
    static std::string x509_get_issuer_locality(X509Handle* handle);
    static std::string x509_get_issuer_domain_component(X509Handle* handle);
    static std::string x509_get_common_name(X509Handle* handle);
    static KeyUsage x509_get_key_usage(X509Handle* handle);
    static std::optional<EllipticCurve> x509_get_curve(X509Handle* handle);
    static std::string x509_get_subject_key_identifier(X509Handle* handle);
    static std::string x509_get_authority_key_identifier(X509Handle* handle);
    static std::string x509_get_crl_distribution_points(X509Handle* handle);
    static bool x509_has_extension(X509Handle* handle, const std::string& name);
    static bool x509_is_extension_critical(X509Handle* handle, const std::string& name);
    static std::string x509_get_not_before(X509Handle* handle);
    static std::string x509_get_not_after(X509Handle* handle);
    static std::string x509_get_public_key_bits(X509Handle* handle);
    static std::string x509_get_extended_key_usage(X509Handle* handle);
    static std::string x509_get_certificate_policies(X509Handle* handle);
    static std::string x509_get_authority_info_access(X509Handle* handle);
    static BasicConstraints x509_get_basic_constraints(X509Handle* handle);
    static bool x509_get_validity(X509Handle* handle, std::int64_t& out_valid_in, std::int64_t& out_valid_to);
    static bool x509_is_selfsigned(X509Handle* handle);
    static bool x509_is_ca(X509Handle* handle);
    static bool x509_is_child(X509Handle* child, X509Handle* parent);
    static bool x509_is_equal(X509Handle* a, X509Handle* b);
    static X509Handle_ptr x509_duplicate_unique(X509Handle* handle);
    static CertificateValidationResult
    x509_verify_certificate_chain(X509Handle* target, const std::vector<X509Handle*>& parents,
                                  const std::vector<X509Handle*>& untrusted_subcas, bool allow_future_certificates,
                                  const std::optional<fs::path> dir_path, const std::optional<fs::path> file_path);
    static KeyValidationResult x509_check_private_key(X509Handle* handle, std::string private_key,
                                                      std::optional<std::string> password);
    static bool x509_verify_signature(X509Handle* handle, const std::vector<std::uint8_t>& signature,
                                      const std::vector<std::uint8_t>& data);

    static CertificateSignRequestResult x509_generate_csr(const CertificateSigningRequestInfo& csr_info,
                                                          std::string& out_csr);

    static bool digest_file_sha256(const fs::path& path, std::vector<std::uint8_t>& out_digest);

    /// Tolerates the whitespace '\t', '\n', '\r' and ' ' anywhere in the input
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

#endif