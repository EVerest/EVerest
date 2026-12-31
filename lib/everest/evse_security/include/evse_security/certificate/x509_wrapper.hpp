// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <evse_security/crypto/interface/crypto_types.hpp>
#include <evse_security/evse_types.hpp>
#include <evse_security/utils/evse_filesystem_types.hpp>
#include <memory>
#include <stdexcept>
#include <string>

namespace evse_security {

enum class X509CertificateSource {
    // Built from a certificate file
    FILE,
    // Built from a directory of certificates
    DIRECTORY,
    // Build from a raw string
    STRING
};

/// @brief Convenience wrapper around openssl X509 certificate
class X509Wrapper {
public:
    X509Wrapper(const fs::path& file, const EncodingFormat encoding);
    X509Wrapper(const std::string& data, const EncodingFormat encoding);

    explicit X509Wrapper(X509Handle_ptr&& x509);
    X509Wrapper(X509Handle_ptr&& x509, const fs::path& file);

    X509Wrapper(const X509Wrapper& other);
    X509Wrapper(X509Wrapper&& other) = default;

    ~X509Wrapper() = default;

    /// @brief Returns true if this certificate is the child of the provided parent
    bool is_child(const X509Wrapper& parent) const;

    /// @brief Returns true if this certificate is self-signed
    bool is_selfsigned() const;

    /// @brief Returns true if this certificate may be used to issue other certificates
    bool is_ca() const;

    /// @brief Gets x509 raw handle
    inline X509Handle* get() const {
        return x509.get();
    }
    /// @brief Gets valid_in
    /// @return seconds until certificate is valid; if > 0 cert is not yet valid
    int64_t get_valid_in() const;

    /// @brief Gets valid_in
    /// @return seconds until certificate is expired; if < 0 cert has expired
    int64_t get_valid_to() const;

    /// @brief Gets optional file of certificate
    /// @result
    std::optional<fs::path> get_file() const;

    void set_file(fs::path& path);

    /// @brief Gets the source of this certificate, if it is from a file it's 'FILE'
    /// but it can also be constructed from a string, or another certificate
    X509CertificateSource get_source() const;

    /// @brief Gets CN of certificate
    /// @result
    std::string get_common_name() const;

    /// @brief Get the Organization (O) from the certificate
    std::string get_organization() const;

    /// @brief Get the Organizational Unit (OU) from the certificate
    std::string get_organizational_unit() const;

    /// @brief Get the Country (C) from the certificate
    std::string get_country() const;

    /// @brief Get the State/Province (ST) from the certificate
    std::string get_state() const;

    /// @brief Get the Locality (L) from the certificate
    std::string get_locality() const;

    /// @brief Get the Domain Component (DC) from the certificate
    std::string get_domain_component() const;

    /// @brief Gets the issuer Common Name (CN) embedded in this certificate
    std::string get_issuer_common_name() const;

    /// @brief Gets the issuer Organization (O) embedded in this certificate
    std::string get_issuer_organization() const;

    /// @brief Gets the issuer Organizational Unit (OU) embedded in this certificate
    std::string get_issuer_organizational_unit() const;

    /// @brief Gets the issuer Country (C) embedded in this certificate
    std::string get_issuer_country() const;

    /// @brief Gets the issuer State/Province (ST) embedded in this certificate
    std::string get_issuer_state() const;

    /// @brief Gets the issuer Locality (L) embedded in this certificate
    std::string get_issuer_locality() const;

    /// @brief Gets the issuer Domain Component (DC) embedded in this certificate
    std::string get_issuer_domain_component() const;

    /// @brief Gets issuer name hash of certificate
    /// @result
    std::string get_issuer_name_hash() const;

    /// @brief Gets issuer key hash of certificate. As per the specification
    /// this is not the hash of our public key, but the hash of the pubkey of
    /// the parent certificate. If it is a self-signed root, then the key hash
    /// and the issuer key hash are the same
    /// @result
    std::string get_issuer_key_hash() const;

    /// @brief Get the Key Usage extension from the certificate
    /// @return The typed key usage value; 'present' is false if the extension is absent
    KeyUsage get_key_usage() const;

    /// @brief Get the Basic Constraints extension from the certificate
    /// @return The typed basic constraints value; 'present' is false if the extension is absent
    BasicConstraints get_basic_constraints() const;

    /// @brief Get the elliptic curve of the certificate's public key, if it is an EC key
    /// @return The curve, EllipticCurve::Unknown for an EC key on an unrecognised curve,
    /// or std::nullopt for a non-EC key
    std::optional<EllipticCurve> get_curve() const;

    bool has_extension(const std::string& name) const;
    bool is_extension_critical(const std::string& name) const;

    /// @brief Get the Subject Key Identifier extension from the certificate
    /// @return Subject Key Identifier string, or empty if not present
    std::string get_subject_key_identifier() const;

    /// @brief Get the Authority Key Identifier extension from the certificate
    /// @return Authority Key Identifier string, or empty if not present
    std::string get_authority_key_identifier() const;

    /// @brief Get the CRL Distribution Points extension from the certificate
    /// @return Comma-separated list of CRL distribution point URIs, or empty if not present
    std::string get_crl_distribution_points() const;

    /// @brief Get the notBefore validity field as ISO 8601 UTC (e.g. "2026-09-29T08:20:03Z"), or empty if not present
    std::string get_not_before() const;

    /// @brief Get the notAfter validity field as ISO 8601 UTC, or empty if not present
    std::string get_not_after() const;

    /// @brief Get the Subject Public Key algorithm short name (e.g. "rsaEncryption", "id-ecPublicKey"), or empty
    std::string get_public_key_algorithm() const;

    /// @brief Get the Subject Public Key size in bits as a decimal string, or empty
    std::string get_public_key_bits() const;

    /// @brief Get the Extended Key Usage extension as a comma-separated OID list, or empty if not present
    std::string get_extended_key_usage() const;

    /// @brief Get the Certificate Policies extension as a comma-separated OID list, or empty if not present
    std::string get_certificate_policies() const;

    /// @brief Get the Authority Information Access extension as a comma-separated URI list, or empty if not present
    std::string get_authority_info_access() const;

    /// @brief Gets key hash of this certificate
    /// @result
    std::string get_key_hash() const;

    /// @brief Gets serial number of certificate
    /// @result
    std::string get_serial_number() const;

    /// @brief Gets certificate hash data of a self-signed certificate
    /// @return
    CertificateHashData get_certificate_hash_data() const;

    /// @brief Gets certificate hash data of certificate with an issuer
    /// @return
    CertificateHashData get_certificate_hash_data(const X509Wrapper& issuer) const;

    /// @brief Gets OCSP responder URL of certificate if present, else returns an empty string
    /// @return
    std::string get_responder_url() const;

    /// @brief Gets the export string representation for this certificate
    /// @return
    std::string get_export_string() const;

    /// @brief If the certificate is within the validity date. Can return false in 2 cases,
    /// if it is expired (current date > valid_to) or if (current data < valid_in), that is
    /// we are not in force yet
    bool is_valid() const;

    /// @brief  If the certificate will be valid in the future, that is (current date > valid_in)
    /// and (current data > valid_to)
    bool is_valid_in_future() const;

    /// @brief If the certificate has expired
    bool is_expired() const;

    X509Wrapper& operator=(X509Wrapper&& other) = default;

    /// @return true if the two certificates are the same
    bool operator==(const X509Wrapper& other) const;

    bool operator==(const CertificateHashData& other) const {
        return get_issuer_name_hash() == other.issuer_name_hash && get_issuer_key_hash() == other.issuer_key_hash &&
               get_serial_number() == other.serial_number;
    }

private:
    void update_validity();

    X509Handle_ptr x509;   // X509 wrapper object
    std::int64_t valid_in; // seconds; if > 0 cert is not yet valid, negative value means past, positive is in future
    std::int64_t valid_to; // seconds; if < 0 cert has expired, negative value means past, positive is in future

    // Relevant file in which this certificate resides
    std::optional<fs::path> file;

    std::string debug_common_name;
};

} // namespace evse_security