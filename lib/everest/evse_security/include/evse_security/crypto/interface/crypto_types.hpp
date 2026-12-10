// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <evse_security/utils/evse_filesystem_types.hpp>

#include <bitset>
#include <chrono>
#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

namespace evse_security {

// NOLINTNEXTLINE(cert-int09-c, readability-enum-initial-value): prefer implicit initialization for readability
enum class CryptoKeyType {
    EC_prime256v1, // Default EC. P-256, ~equiv to rsa 3072
    EC_secp384r1,  // P-384, ~equiv to rsa 7680
    EC_secp521r1,  // P-521, mandated by ISO 15118-20 for the SECC TLS leaf
    RSA_2048,
    RSA_TPM20 = RSA_2048, // Default TPM RSA, only option allowed for TPM (universal support), 2048 bits
    RSA_3072,             // Default RSA. Protection lifetime: ~2030
    RSA_7680,             // Protection lifetime: >2031. Very long generation time 8-40s on 16 core PC
};

enum class KeyValidationResult {
    Valid,
    KeyLoadFailure, // The key could not be loaded, might be an password or invalid string
    Invalid,        // The key is not linked to the specified certificate
    Unknown,        // Unknown error, not related to provider validation
};

enum class CertificateSignRequestResult {
    Valid,
    KeyGenerationError, // Error when generating the key, maybe invalid key type
    VersioningError,    // The version could not be set
    PubkeyError,        // The public key could not be attached
    ExtensionsError,    // The extensions could not be appended
    SigningError,       // The CSR could not be signed, maybe key or signing algo invalid
    Unknown,            // Any other error
};

struct KeyGenerationInfo {
    CryptoKeyType key_type;

    /// @brief If the key should be generated using the custom provider. The custom
    /// provider can be the TPM if it was so configured. Should check before if
    /// the provider supports the operation, or the operation will fail by default
    bool generate_on_custom;

    /// @brief If we should export the public key to a file
    std::optional<fs::path> public_key_file;

    /// @brief If we should export the private key to a file
    std::optional<fs::path> private_key_file;
    /// @brief If we should have a pass for the private key file
    std::optional<std::string> private_key_pass;
};

struct CertificateSigningRequestInfo {
    // Minimal mandatory
    int n_version;
    std::string country;
    std::string organization;
    std::string commonName;

    /// @brief subject domainComponent (DC), omitted when unset
    std::optional<std::string> domain_component;

    /// @brief request keyUsage keyAgreement in addition to digitalSignature
    bool key_agreement = false;

    /// @brief incude a subjectAlternativeName DNSName
    std::optional<std::string> dns_name;
    /// @brief incude a subjectAlternativeName IPAddress
    std::optional<std::string> ip_address;

    KeyGenerationInfo key_info;
};
class CertificateLoadException : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct CryptoHandle {
    virtual ~CryptoHandle() = default;
};

/// @brief Handle abstraction to crypto lib X509 certificate
struct X509Handle : public CryptoHandle {};

/// @brief Handle abstraction to crypto lib key
struct KeyHandle : public CryptoHandle {};

using X509Handle_ptr = std::unique_ptr<X509Handle>;
using KeyHandle_ptr = std::unique_ptr<KeyHandle>;

/// @brief Bit positions of the X.509 Key Usage extension (RFC 5280 §4.2.1.3).
/// Values are explicit because they map to the ASN.1 encoding:
/// DigitalSignature is bit 0, DecipherOnly is bit 8.
enum class KeyUsageBit : std::uint8_t {
    DigitalSignature = 0,
    NonRepudiation,
    KeyEncipherment,
    DataEncipherment,
    KeyAgreement,
    KeyCertSign,
    CRLSign,
    EncipherOnly,
    DecipherOnly,
};

/// @brief Typed value of the X.509 Key Usage extension.
/// Parsed once in the crypto supplier; consumers never re-parse a string.
/// No OpenSSL types appear here on purpose.
struct KeyUsage {
    /// @brief True if the extension is present on the certificate
    bool present = false;
    /// @brief One bit per KeyUsageBit; only the low 9 bits are meaningful
    std::bitset<9> bits;

    bool has(KeyUsageBit bit) const {
        return bits.test(static_cast<std::size_t>(bit));
    }

    bool has(int bit) const {
        return bit >= 0 && bit <= 8 && bits.test(static_cast<std::size_t>(bit));
    }

    /// @brief Canonical comma-separated list of set bits (e.g. "digitalSignature, keyAgreement"),
    /// empty when the extension is absent. Produced from the typed value; never parsed back.
    std::string to_string() const {
        if (!present) {
            return {};
        }
        std::string result;
        for (int bit = 0; bit < 9; ++bit) {
            if (bits.test(static_cast<std::size_t>(bit))) {
                if (!result.empty()) {
                    result += ", ";
                }
                result += name(bit);
            }
        }
        return result;
    }

    static std::string_view name(KeyUsageBit bit) {
        switch (bit) {
        case KeyUsageBit::DigitalSignature: return "digitalSignature";
        case KeyUsageBit::NonRepudiation:   return "nonRepudiation";
        case KeyUsageBit::KeyEncipherment:  return "keyEncipherment";
        case KeyUsageBit::DataEncipherment: return "dataEncipherment";
        case KeyUsageBit::KeyAgreement:     return "keyAgreement";
        case KeyUsageBit::KeyCertSign:      return "keyCertSign";
        case KeyUsageBit::CRLSign:          return "cRLSign";
        case KeyUsageBit::EncipherOnly:     return "encipherOnly";
        case KeyUsageBit::DecipherOnly:     return "decipherOnly";
        }
        return {};
    }

    static std::string_view name(int bit) {
        const auto b = from_index(bit);
        return b.has_value() ? name(*b) : std::string_view{};
    }

    static std::optional<KeyUsageBit> from_index(int bit) {
        if (bit < 0 || bit > 8) {
            return std::nullopt;
        }
        return static_cast<KeyUsageBit>(bit);
    }
};

/// @brief Typed value of the X.509 Basic Constraints extension (RFC 5280 §4.2.1.9).
/// 'path_length' is absent when the extension carries no path length, which is
/// distinct from a path length of 0.
struct BasicConstraints {
    /// @brief True if the extension is present on the certificate
    bool present = false;
    /// @brief The 'CA' boolean of the extension
    bool ca = false;
    /// @brief The optional 'pathLenConstraint', if present
    std::optional<int> path_length;

    /// @brief "CA:TRUE" or "CA:FALSE", with ", pathlen:N" appended when present.
    /// Same wire form as the legacy string getter, produced from the typed value.
    std::string to_string() const {
        if (!present) {
            return {};
        }
        std::string result = ca ? "CA:TRUE" : "CA:FALSE";
        if (path_length.has_value()) {
            result += ", pathlen:";
            result += std::to_string(*path_length);
        }
        return result;
    }
};

/// @brief The elliptic curve of an EC public key. Deliberately broader than CryptoKeyType,
/// which only lists curves the supplier can generate. A received certificate may use a
/// curve we cannot generate and we still want to recognise it. 'Unknown' covers EC keys
/// on a curve not listed here; non-EC keys do not have a curve at all.
enum class EllipticCurve : std::uint8_t {
    Unknown = 0,
    Prime256v1,
    Secp384r1,
    Secp521r1,
    BrainpoolP256r1,
    BrainpoolP384r1,
    BrainpoolP512r1,
};

inline std::string_view to_string(EllipticCurve curve) {
    switch (curve) {
    case EllipticCurve::Prime256v1:      return "prime256v1";
    case EllipticCurve::Secp384r1:       return "secp384r1";
    case EllipticCurve::Secp521r1:       return "secp521r1";
    case EllipticCurve::BrainpoolP256r1: return "brainpoolP256r1";
    case EllipticCurve::BrainpoolP384r1: return "brainpoolP384r1";
    case EllipticCurve::BrainpoolP512r1: return "brainpoolP512r1";
    case EllipticCurve::Unknown:         break;
    }
    return "unknown";
}

inline std::optional<EllipticCurve> curve_from_name(std::string_view name) {
    if (name == "prime256v1" || name == "P-256") return EllipticCurve::Prime256v1;
    if (name == "secp384r1"  || name == "P-384") return EllipticCurve::Secp384r1;
    if (name == "secp521r1"  || name == "P-521") return EllipticCurve::Secp521r1;
    if (name == "brainpoolP256r1")                return EllipticCurve::BrainpoolP256r1;
    if (name == "brainpoolP384r1")                return EllipticCurve::BrainpoolP384r1;
    if (name == "brainpoolP512r1")                return EllipticCurve::BrainpoolP512r1;
    return std::nullopt;
}

// Transforms a duration of days into seconds
using days_to_seconds = std::chrono::duration<std::int64_t, std::ratio<86400>>;

namespace conversions {
std::string get_certificate_sign_request_result_to_string(CertificateSignRequestResult e);
}

} // namespace evse_security