// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include <evse_security/crypto/openssl/openssl_crypto_supplier.hpp>

#include <everest/logging.hpp>

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstring>
#include <ctime>
<<<<<<< HEAD
#include <iomanip>
=======
>>>>>>> ded831e6b (made profile verification more robust as well as updating some profiles)
#include <iterator>
#include <limits>
#include <numeric>
#include <sstream>
#include <string>
#include <vector>

#include <openssl/bio.h>
#include <openssl/err.h>
#include <openssl/evp.h>
#include <openssl/opensslv.h>
#include <openssl/pem.h>
#include <openssl/sha.h>
#include <openssl/x509v3.h>

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include <evse_security/crypto/openssl/openssl_iso20.hpp>
#include <evse_security/crypto/openssl/openssl_provider.hpp>
#include <evse_security/crypto/openssl/openssl_types.hpp>
#include <evse_security/utils/evse_filesystem.hpp>

namespace evse_security {

namespace {
X509* get(X509Handle* handle) {
    if (auto* ssl_handle = dynamic_cast<X509HandleOpenSSL*>(handle)) {
        return ssl_handle->get();
    }

    return nullptr;
}

EVP_PKEY* get(KeyHandle* handle) {
    if (auto* ssl_handle = dynamic_cast<KeyHandleOpenSSL*>(handle)) {
        return ssl_handle->get();
    }

    return nullptr;
}

std::string asn1_time_to_iso8601(const ASN1_TIME* time) {
    if (time == nullptr) {
        return {};
    }

    std::tm tm_value = {};
    if (ASN1_TIME_to_tm(time, &tm_value) != 1) {
        return {};
    }

    char buffer[32] = {};
    if (std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%SZ", &tm_value) == 0) {
        return {};
    }

    return std::string(buffer);
}

int extension_name_to_nid(const std::string& name) {
    if (name == "basicConstraints")           return NID_basic_constraints;
    if (name == "keyUsage")                   return NID_key_usage;
    if (name == "extendedKeyUsage")           return NID_ext_key_usage;
    if (name == "subjectKeyIdentifier")       return NID_subject_key_identifier;
    if (name == "authorityKeyIdentifier")     return NID_authority_key_identifier;
    if (name == "crlDistributionPointName" ||
        name == "crlDistributionPoints")      return NID_crl_distribution_points;
    if (name == "certificatePolicies")        return NID_certificate_policies;
    if (name == "authorityInfoAccessMethod")  return NID_info_access;
    return NID_undef;
}

CertificateValidationResult to_certificate_error(const int ec) {
    switch (ec) {
    case X509_V_ERR_CERT_HAS_EXPIRED:
        return CertificateValidationResult::Expired;
    case X509_V_ERR_CERT_SIGNATURE_FAILURE:
        return CertificateValidationResult::InvalidSignature;
    case X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT:
    case X509_V_ERR_UNABLE_TO_GET_ISSUER_CERT_LOCALLY:
        return CertificateValidationResult::IssuerNotFound;
    case X509_V_ERR_UNABLE_TO_VERIFY_LEAF_SIGNATURE:
        return CertificateValidationResult::InvalidLeafSignature;
    case X509_V_ERR_CERT_CHAIN_TOO_LONG:
    case X509_V_ERR_CERT_UNTRUSTED:
        return CertificateValidationResult::InvalidChain;
    default:
        EVLOG_warning << X509_verify_cert_error_string(ec);
        return CertificateValidationResult::Unknown;
    }
}

// A leaf that is not yet valid is verified at its notBefore, so every other certificate in the chain still has to be
// valid at that time
bool set_future_leaf_verification_time(X509_STORE_CTX* ctx, const X509* leaf) {
    const ASN1_TIME* not_before = X509_get0_notBefore(leaf);
    const int not_before_vs_now = X509_cmp_current_time(not_before);
    if (not_before_vs_now == 0) {
        return false;
    }
    if (not_before_vs_now < 0) {
        return true;
    }

    std::tm not_before_tm{};
    if (ASN1_TIME_to_tm(not_before, &not_before_tm) != 1) {
        return false;
    }
    // -1 if not representable, e.g. dates after 2038 with a 32-bit time_t
    const std::time_t verification_time = timegm(&not_before_tm);
    if (verification_time == -1) {
        return false;
    }

    X509_STORE_CTX_set_time(ctx, 0, verification_time);
    return true;
}
} // namespace

const char* OpenSSLSupplier::get_supplier_name() {
    return OPENSSL_VERSION_TEXT;
}

bool OpenSSLSupplier::supports_tpm_key_creation() {
    const OpenSSLProvider provider;
    return provider.supports_provider_tpm();
}

namespace {
// Created with owner-only permissions right away, so the key is never readable by others, not even briefly
BIO_ptr open_private_key_file(const fs::path& path) {
    constexpr mode_t owner_read_write = S_IRUSR | S_IWUSR;
    const int fd = ::open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, owner_read_write);
    if (fd < 0) {
        return nullptr;
    }
    // O_CREAT keeps the mode of a file that already exists
    if (::fchmod(fd, owner_read_write) != 0) {
        ::close(fd);
        return nullptr;
    }
    BIO_ptr bio(BIO_new_fd(fd, BIO_CLOSE));
    if (!bio) {
        ::close(fd);
    }
    return bio;
}

bool export_key_internal(const KeyGenerationInfo& key_info, const EVP_PKEY_ptr& evp_key) {
    // write private key to file
    if (key_info.private_key_file.has_value()) {
        const BIO_ptr key_bio = open_private_key_file(key_info.private_key_file.value());

        if (!key_bio) {
            EVLOG_error << "Failed to create private key file!";
            return false;
        }

        int success = 0;
        if (key_info.private_key_pass.has_value()) {
            success = PEM_write_bio_PrivateKey(key_bio.get(), evp_key.get(), EVP_aes_128_cbc(), nullptr, 0, nullptr,
                                               (void*)key_info.private_key_pass.value().c_str());
        } else {
            success = PEM_write_bio_PrivateKey(key_bio.get(), evp_key.get(), nullptr, nullptr, 0, nullptr, nullptr);
        }

        if (0 == success) {
            EVLOG_error << "Failed to write private key!";
            return false;
        }
    }

    if (key_info.public_key_file.has_value()) {
        const BIO_ptr key_bio(BIO_new_file(key_info.public_key_file.value().c_str(), "w"));

        if (!key_bio) {
            EVLOG_error << "Failed to create private key file!";
            return false;
        }

        if (0 == PEM_write_bio_PUBKEY(key_bio.get(), evp_key.get())) {
            EVLOG_error << "Failed to write pubkey!";
            return false;
        }
    }

    return true;
}
} // namespace

constexpr const char* kt_rsa = "RSA";
constexpr const char* kt_ec = "EC";

namespace {
bool s_generate_key(const KeyGenerationInfo& key_info, KeyHandle_ptr& out_key, EVP_PKEY_CTX_ptr& ctx) {
    unsigned int bits = 0;
    std::string group_256 = "P-256";
    std::string group_384 = "P-384";
    std::string group_521 = "P-521";
    char* group = nullptr;
    std::size_t group_sz = 0;
    int nid = NID_undef;

    bool bResult = true;
    bool bEC = true;

    OpenSSLProvider provider;
    if (key_info.generate_on_custom) {
        provider.set_global_mode(OpenSSLProvider::mode_t::custom_provider);
    } else {
        provider.set_global_mode(OpenSSLProvider::mode_t::default_provider);
    }

    // note when using tpm2 some key_types may not be supported.

    EVLOG_info << "Key parameters";
    switch (key_info.key_type) {
    case CryptoKeyType::RSA_TPM20:
        bits = 2048;
        bEC = false;
        break;
    case CryptoKeyType::RSA_3072:
        bits = 3072;
        bEC = false;
        break;
    case CryptoKeyType::RSA_7680:
        bits = 7680;
        bEC = false;
        break;
    case CryptoKeyType::EC_prime256v1:
        group = group_256.data();
        group_sz = group_256.length();
        nid = NID_X9_62_prime256v1;
        break;
    case CryptoKeyType::EC_secp521r1:
        group = group_521.data();
        group_sz = group_521.length();
        nid = NID_secp521r1;
        break;
    case CryptoKeyType::EC_secp384r1:
    default:
        group = group_384.data();
        group_sz = group_384.length();
        nid = NID_secp384r1;
        break;
    }

    std::array<OSSL_PARAM, 2> params = {};

    if (bEC) {
        params[0] = OSSL_PARAM_construct_utf8_string("group", group, group_sz);
        EVLOG_info << "Key parameters: EC";
        ctx = EVP_PKEY_CTX_ptr(EVP_PKEY_CTX_new_from_name(nullptr, kt_ec, nullptr));
    } else {
        params[0] = OSSL_PARAM_construct_uint("bits", &bits);
        EVLOG_info << "Key parameters: RSA";
        ctx = EVP_PKEY_CTX_ptr(EVP_PKEY_CTX_new_from_name(nullptr, kt_rsa, nullptr));
    }

    params[1] = OSSL_PARAM_construct_end();

    if (bResult) {
        EVLOG_info << "Key parameters done";
        if (nullptr == ctx.get()) {
            EVLOG_error << "create key context failed!";
            ERR_print_errors_fp(stderr);
            bResult = false;
        }
    }

    if (bResult) {
        EVLOG_info << "Keygen init";
        if (EVP_PKEY_keygen_init(ctx.get()) <= 0 || EVP_PKEY_CTX_set_params(ctx.get(), params.data()) <= 0) {
            EVLOG_error << "Keygen init failed";
            ERR_print_errors_fp(stderr);
            bResult = false;
        }
    }

    EVP_PKEY* pkey = nullptr;

    if (bResult) {
        EVLOG_info << "Key generate";
        if (EVP_PKEY_generate(ctx.get(), &pkey) <= 0) {
            EVLOG_error << "Failed to generate tpm2 key!";
            ERR_print_errors_fp(stderr);
            bResult = false;
        }
    }

    auto evp_key = EVP_PKEY_ptr(pkey);

    if (bResult) {
        EVLOG_info << "Key export";
        // Export keys too
        bResult = export_key_internal(key_info, evp_key);
        // NOLINTNEXTLINE(misc-const-correctness): would be problematic in the following make_unique statement
        EVP_PKEY* raw_key_handle = evp_key.release();
        out_key = std::make_unique<KeyHandleOpenSSL>(raw_key_handle);
    }

    return bResult;
}
} // namespace

bool OpenSSLSupplier::generate_key(const KeyGenerationInfo& key_info, KeyHandle_ptr& /*out_key*/) {
    KeyHandle_ptr gen_key;
    EVP_PKEY_CTX_ptr ctx;
    bool bResult = true;

    bResult = s_generate_key(key_info, gen_key, ctx);
    if (!bResult) {
        EVLOG_error << "Failed to generate csr pub/priv key!";
    }

    return bResult;
}

std::vector<X509Handle_ptr> OpenSSLSupplier::load_certificates(const std::string& data, const EncodingFormat encoding) {
    std::vector<X509Handle_ptr> certificates;

    const BIO_ptr bio(BIO_new_mem_buf(data.data(), static_cast<int>(data.size())));

    if (!bio) {
        throw CertificateLoadException("Failed to create BIO from data");
    }

    if (encoding == EncodingFormat::PEM) {
        STACK_OF(X509_INFO)* allcerts = PEM_X509_INFO_read_bio(bio.get(), nullptr, nullptr, nullptr);

        if (allcerts != nullptr) {
            for (int i = 0; i < sk_X509_INFO_num(allcerts); i++) {
                X509_INFO* xi = sk_X509_INFO_value(allcerts, i);

                if ((xi != nullptr) && (xi->x509 != nullptr)) {
                    // Transfer ownership, safely, push_back since emplace_back can cause a memory leak
                    certificates.push_back(std::make_unique<X509HandleOpenSSL>(xi->x509));
                    xi->x509 = nullptr;
                }
            }

            sk_X509_INFO_pop_free(allcerts, X509_INFO_free);
        } else {
            throw CertificateLoadException("Certificate (PEM) parsing error");
        }
    } else if (encoding == EncodingFormat::DER) {
        // NOLINTNEXTLINE(misc-const-correctness): would be problematic in the following make_unique statement
        X509* x509 = d2i_X509_bio(bio.get(), nullptr);

        if (x509 != nullptr) {
            certificates.push_back(std::make_unique<X509HandleOpenSSL>(x509));
        } else {
            throw CertificateLoadException("Certificate (DER) parsing error");
        }
    } else {
        throw CertificateLoadException("Unsupported encoding format");
    }

    return certificates;
}

std::string OpenSSLSupplier::x509_to_string(X509Handle* handle) {
    // NOLINTNEXTLINE(misc-const-correctness): would be problematic in the following PEM_write_bio_X509 statement
    if (X509* x509 = get(handle)) {
        const BIO_ptr bio_write(BIO_new(BIO_s_mem()));

        const int rc = PEM_write_bio_X509(bio_write.get(), x509);

        if (rc == 1) {
            const BUF_MEM* mem = nullptr;
            BIO_get_mem_ptr(bio_write.get(), &mem);

            return std::string(mem->data, mem->length);
        }
    }

    return {};
}

std::string OpenSSLSupplier::x509_get_common_name(X509Handle* handle) {
    const X509* x509 = get(handle);

    if (x509 == nullptr) {
        return {};
    }

    const X509_NAME* subject = X509_get_subject_name(x509);
    const int nid = OBJ_txt2nid("CN");
    const int index = X509_NAME_get_index_by_NID(subject, nid, -1);

    if (index == -1) {
        return {};
    }

    const X509_NAME_ENTRY* entry = X509_NAME_get_entry(subject, index);
    const ASN1_STRING* ca_asn1 = X509_NAME_ENTRY_get_data(entry);

    if (ca_asn1 == nullptr) {
        return {};
    }

    const unsigned char* cn_str = ASN1_STRING_get0_data(ca_asn1);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): needed because of OpenSSL API
    std::string common_name(reinterpret_cast<const char*>(cn_str), ASN1_STRING_length(ca_asn1));
    return common_name;
}

std::string OpenSSLSupplier::x509_get_organization(X509Handle* handle) {
    const X509* x509 = get(handle);
    if (x509 == nullptr) {
        return {};
    }

    const X509_NAME* subject = X509_get_subject_name(x509);
    const int nid = OBJ_txt2nid("O");
    const int index = X509_NAME_get_index_by_NID(subject, nid, -1);

    if (index == -1) {
        return {};
    }

    const X509_NAME_ENTRY* entry = X509_NAME_get_entry(subject, index);
    const ASN1_STRING* data = X509_NAME_ENTRY_get_data(entry);

    if (data == nullptr) {
        return {};
    }

    const unsigned char* str = ASN1_STRING_get0_data(data);
    return std::string(reinterpret_cast<const char*>(str), ASN1_STRING_length(data));
}

std::string OpenSSLSupplier::x509_get_organizational_unit(X509Handle* handle) {
    const X509* x509 = get(handle);
    if (x509 == nullptr) {
        return {};
    }

    const X509_NAME* subject = X509_get_subject_name(x509);
    const int nid = OBJ_txt2nid("OU");
    const int index = X509_NAME_get_index_by_NID(subject, nid, -1);

    if (index == -1) {
        return {};
    }

    const X509_NAME_ENTRY* entry = X509_NAME_get_entry(subject, index);
    const ASN1_STRING* data = X509_NAME_ENTRY_get_data(entry);

    if (data == nullptr) {
        return {};
    }

    const unsigned char* str = ASN1_STRING_get0_data(data);
    return std::string(reinterpret_cast<const char*>(str), ASN1_STRING_length(data));
}

std::string OpenSSLSupplier::x509_get_country(X509Handle* handle) {
    const X509* x509 = get(handle);
    if (x509 == nullptr) {
        return {};
    }

    const X509_NAME* subject = X509_get_subject_name(x509);
    const int nid = OBJ_txt2nid("C");
    const int index = X509_NAME_get_index_by_NID(subject, nid, -1);

    if (index == -1) {
        return {};
    }

    const X509_NAME_ENTRY* entry = X509_NAME_get_entry(subject, index);
    const ASN1_STRING* data = X509_NAME_ENTRY_get_data(entry);

    if (data == nullptr) {
        return {};
    }

    const unsigned char* str = ASN1_STRING_get0_data(data);
    return std::string(reinterpret_cast<const char*>(str), ASN1_STRING_length(data));
}

std::string OpenSSLSupplier::x509_get_state(X509Handle* handle) {
    const X509* x509 = get(handle);
    if (x509 == nullptr) {
        return {};
    }

    const X509_NAME* subject = X509_get_subject_name(x509);
    const int nid = OBJ_txt2nid("ST");
    const int index = X509_NAME_get_index_by_NID(subject, nid, -1);

    if (index == -1) {
        return {};
    }

    const X509_NAME_ENTRY* entry = X509_NAME_get_entry(subject, index);
    const ASN1_STRING* data = X509_NAME_ENTRY_get_data(entry);

    if (data == nullptr) {
        return {};
    }

    const unsigned char* str = ASN1_STRING_get0_data(data);
    return std::string(reinterpret_cast<const char*>(str), ASN1_STRING_length(data));
}

std::string OpenSSLSupplier::x509_get_locality(X509Handle* handle) {
    const X509* x509 = get(handle);
    if (x509 == nullptr) {
        return {};
    }

    const X509_NAME* subject = X509_get_subject_name(x509);
    const int nid = OBJ_txt2nid("L");
    const int index = X509_NAME_get_index_by_NID(subject, nid, -1);

    if (index == -1) {
        return {};
    }

    const X509_NAME_ENTRY* entry = X509_NAME_get_entry(subject, index);
    const ASN1_STRING* data = X509_NAME_ENTRY_get_data(entry);

    if (data == nullptr) {
        return {};
    }

    const unsigned char* str = ASN1_STRING_get0_data(data);
    return std::string(reinterpret_cast<const char*>(str), ASN1_STRING_length(data));
}

std::string OpenSSLSupplier::x509_get_domain_component(X509Handle* handle) {
    const X509* x509 = get(handle);
    if (x509 == nullptr) {
        return {};
    }

    const X509_NAME* subject = X509_get_subject_name(x509);
    const int nid = OBJ_txt2nid("DC");
    const int index = X509_NAME_get_index_by_NID(subject, nid, -1);

    if (index == -1) {
        return {};
    }

    const X509_NAME_ENTRY* entry = X509_NAME_get_entry(subject, index);
    const ASN1_STRING* data = X509_NAME_ENTRY_get_data(entry);

    if (data == nullptr) {
        return {};
    }

    const unsigned char* str = ASN1_STRING_get0_data(data);
    return std::string(reinterpret_cast<const char*>(str), ASN1_STRING_length(data));
}

std::string OpenSSLSupplier::x509_get_issuer_common_name(X509Handle* handle) {
    const X509* x509 = get(handle);

    if (x509 == nullptr) {
        return {};
    }

    const X509_NAME* issuer = X509_get_issuer_name(x509);
    const int nid = OBJ_txt2nid("CN");
    const int index = X509_NAME_get_index_by_NID(issuer, nid, -1);

    if (index == -1) {
        return {};
    }

    const X509_NAME_ENTRY* entry = X509_NAME_get_entry(issuer, index);
    const ASN1_STRING* ca_asn1 = X509_NAME_ENTRY_get_data(entry);

    if (ca_asn1 == nullptr) {
        return {};
    }

    const unsigned char* cn_str = ASN1_STRING_get0_data(ca_asn1);
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): needed because of OpenSSL API
    std::string common_name(reinterpret_cast<const char*>(cn_str), ASN1_STRING_length(ca_asn1));
    return common_name;
}

std::string OpenSSLSupplier::x509_get_issuer_organization(X509Handle* handle) {
    const X509* x509 = get(handle);
    if (x509 == nullptr) {
        return {};
    }

    const X509_NAME* issuer = X509_get_issuer_name(x509);
    const int nid = OBJ_txt2nid("O");
    const int index = X509_NAME_get_index_by_NID(issuer, nid, -1);

    if (index == -1) {
        return {};
    }

    const X509_NAME_ENTRY* entry = X509_NAME_get_entry(issuer, index);
    const ASN1_STRING* data = X509_NAME_ENTRY_get_data(entry);

    if (data == nullptr) {
        return {};
    }

    const unsigned char* str = ASN1_STRING_get0_data(data);
    return std::string(reinterpret_cast<const char*>(str), ASN1_STRING_length(data));
}

std::string OpenSSLSupplier::x509_get_issuer_organizational_unit(X509Handle* handle) {
    const X509* x509 = get(handle);
    if (x509 == nullptr) {
        return {};
    }

    const X509_NAME* issuer = X509_get_issuer_name(x509);
    const int nid = OBJ_txt2nid("OU");
    const int index = X509_NAME_get_index_by_NID(issuer, nid, -1);

    if (index == -1) {
        return {};
    }

    const X509_NAME_ENTRY* entry = X509_NAME_get_entry(issuer, index);
    const ASN1_STRING* data = X509_NAME_ENTRY_get_data(entry);

    if (data == nullptr) {
        return {};
    }

    const unsigned char* str = ASN1_STRING_get0_data(data);
    return std::string(reinterpret_cast<const char*>(str), ASN1_STRING_length(data));
}

std::string OpenSSLSupplier::x509_get_issuer_country(X509Handle* handle) {
    const X509* x509 = get(handle);
    if (x509 == nullptr) {
        return {};
    }

    const X509_NAME* issuer = X509_get_issuer_name(x509);
    const int nid = OBJ_txt2nid("C");
    const int index = X509_NAME_get_index_by_NID(issuer, nid, -1);

    if (index == -1) {
        return {};
    }

    const X509_NAME_ENTRY* entry = X509_NAME_get_entry(issuer, index);
    const ASN1_STRING* data = X509_NAME_ENTRY_get_data(entry);

    if (data == nullptr) {
        return {};
    }

    const unsigned char* str = ASN1_STRING_get0_data(data);
    return std::string(reinterpret_cast<const char*>(str), ASN1_STRING_length(data));
}

std::string OpenSSLSupplier::x509_get_issuer_state(X509Handle* handle) {
    const X509* x509 = get(handle);
    if (x509 == nullptr) {
        return {};
    }

    const X509_NAME* issuer = X509_get_issuer_name(x509);
    const int nid = OBJ_txt2nid("ST");
    const int index = X509_NAME_get_index_by_NID(issuer, nid, -1);

    if (index == -1) {
        return {};
    }

    const X509_NAME_ENTRY* entry = X509_NAME_get_entry(issuer, index);
    const ASN1_STRING* data = X509_NAME_ENTRY_get_data(entry);

    if (data == nullptr) {
        return {};
    }

    const unsigned char* str = ASN1_STRING_get0_data(data);
    return std::string(reinterpret_cast<const char*>(str), ASN1_STRING_length(data));
}

std::string OpenSSLSupplier::x509_get_issuer_locality(X509Handle* handle) {
    const X509* x509 = get(handle);
    if (x509 == nullptr) {
        return {};
    }

    const X509_NAME* issuer = X509_get_issuer_name(x509);
    const int nid = OBJ_txt2nid("L");
    const int index = X509_NAME_get_index_by_NID(issuer, nid, -1);

    if (index == -1) {
        return {};
    }

    const X509_NAME_ENTRY* entry = X509_NAME_get_entry(issuer, index);
    const ASN1_STRING* data = X509_NAME_ENTRY_get_data(entry);

    if (data == nullptr) {
        return {};
    }

    const unsigned char* str = ASN1_STRING_get0_data(data);
    return std::string(reinterpret_cast<const char*>(str), ASN1_STRING_length(data));
}

std::string OpenSSLSupplier::x509_get_issuer_domain_component(X509Handle* handle) {
    const X509* x509 = get(handle);
    if (x509 == nullptr) {
        return {};
    }

    const X509_NAME* issuer = X509_get_issuer_name(x509);
    const int nid = OBJ_txt2nid("DC");
    const int index = X509_NAME_get_index_by_NID(issuer, nid, -1);

    if (index == -1) {
        return {};
    }

    const X509_NAME_ENTRY* entry = X509_NAME_get_entry(issuer, index);
    const ASN1_STRING* data = X509_NAME_ENTRY_get_data(entry);

    if (data == nullptr) {
        return {};
    }

    const unsigned char* str = ASN1_STRING_get0_data(data);
    return std::string(reinterpret_cast<const char*>(str), ASN1_STRING_length(data));
}

std::string OpenSSLSupplier::x509_get_issuer_name_hash(X509Handle* handle) {
    const X509* x509 = get(handle);

    if (x509 == nullptr) {
        return {};
    }

    std::array<unsigned char, SHA256_DIGEST_LENGTH> md;
    const X509_NAME* name = X509_get_issuer_name(x509);
    X509_NAME_digest(name, EVP_sha256(), md.data(), nullptr);

    std::stringstream ss;
    for (int i = 0; i < SHA256_DIGEST_LENGTH; i++) {
        ss << std::setw(2) << std::setfill('0') << std::hex << (int)md.at(i);
    }
    return ss.str();
}

std::string OpenSSLSupplier::x509_get_serial_number(X509Handle* handle) {
    X509* x509 = get(handle);

    if (x509 == nullptr) {
        return {};
    }

    const ASN1_INTEGER* serial_asn1 = X509_get_serialNumber(x509);
    if (serial_asn1 == nullptr) {
        ERR_print_errors_fp(stderr);
        return {};
    }

    BIGNUM* bn_serial = ASN1_INTEGER_to_BN(serial_asn1, nullptr);

    if (bn_serial == nullptr) {
        ERR_print_errors_fp(stderr);
        return {};
    }

    char* hex_serial = BN_bn2hex(bn_serial);

    if (hex_serial == nullptr) {
        BN_free(bn_serial);
        ERR_print_errors_fp(stderr);
        return {};
    }

    std::string serial(hex_serial);
    for (char& i : serial) {
        i = static_cast<char>(std::tolower(static_cast<unsigned char>(i)));
    }

    BN_free(bn_serial);
    OPENSSL_free(hex_serial);

    serial.erase(0, std::min(serial.find_first_not_of('0'), serial.size() - 1));
    return serial;
}

std::string OpenSSLSupplier::x509_get_key_usage(X509Handle* handle) {
    const X509* x509 = get(handle);
    if (x509 == nullptr) {
        return {};
    }

    const ASN1_BIT_STRING* usage =
        static_cast<const ASN1_BIT_STRING*>(X509_get_ext_d2i(x509, NID_key_usage, nullptr, nullptr));
    if (usage == nullptr) {
        return {};
    }

    std::vector<std::string> usages;
    auto add_usage = [&usages](int bit, const char* name) {
        if (bit) {
            usages.emplace_back(name);
        }
    };

    add_usage(ASN1_BIT_STRING_get_bit(usage, 0), "digitalSignature");
    add_usage(ASN1_BIT_STRING_get_bit(usage, 1), "nonRepudiation");
    add_usage(ASN1_BIT_STRING_get_bit(usage, 2), "keyEncipherment");
    add_usage(ASN1_BIT_STRING_get_bit(usage, 3), "dataEncipherment");
    add_usage(ASN1_BIT_STRING_get_bit(usage, 4), "keyAgreement");
    add_usage(ASN1_BIT_STRING_get_bit(usage, 5), "keyCertSign");
    add_usage(ASN1_BIT_STRING_get_bit(usage, 6), "cRLSign");
    add_usage(ASN1_BIT_STRING_get_bit(usage, 7), "encipherOnly");
    add_usage(ASN1_BIT_STRING_get_bit(usage, 8), "decipherOnly");

    ASN1_BIT_STRING_free(const_cast<ASN1_BIT_STRING*>(usage));

    if (usages.empty()) {
        return {};
    }

    std::ostringstream oss;
    for (size_t i = 0; i < usages.size(); ++i) {
        if (i > 0) {
            oss << ", ";
        }
        oss << usages[i];
    }
    return oss.str();
}

std::string OpenSSLSupplier::x509_get_basic_constraints(X509Handle* handle) {
    const X509* x509 = get(handle);
    if (x509 == nullptr) {
        return {};
    }

    BASIC_CONSTRAINTS* bc =
        static_cast<BASIC_CONSTRAINTS*>(X509_get_ext_d2i(x509, NID_basic_constraints, nullptr, nullptr));
    if (bc == nullptr) {
        return {};
    }

    std::string result;
    if (bc->ca) {
        result = "CA:TRUE";
    } else {
        result = "CA:FALSE";
    }

    if (bc->pathlen != nullptr) {
        result += ", pathlen:";
        char* pathlen_str = i2s_ASN1_INTEGER(nullptr, bc->pathlen);
        if (pathlen_str != nullptr) {
            result += pathlen_str;
            OPENSSL_free(pathlen_str);
        }
    }

    BASIC_CONSTRAINTS_free(bc);
    return result;
}

std::string OpenSSLSupplier::x509_get_subject_key_identifier(X509Handle* handle) {
    const X509* x509 = get(handle);
    if (x509 == nullptr) {
        return {};
    }

    ASN1_OCTET_STRING* ski =
        static_cast<ASN1_OCTET_STRING*>(X509_get_ext_d2i(x509, NID_subject_key_identifier, nullptr, nullptr));
    if (ski == nullptr) {
        return {};
    }

    std::stringstream ss;
    for (int i = 0; i < ski->length; i++) {
        ss << std::setw(2) << std::setfill('0') << std::hex << static_cast<int>(ski->data[i]);
    }

    ASN1_OCTET_STRING_free(ski);
    return ss.str();
}

std::string OpenSSLSupplier::x509_get_authority_key_identifier(X509Handle* handle) {
    const X509* x509 = get(handle);
    if (x509 == nullptr) {
        return {};
    }

    AUTHORITY_KEYID* aki =
        static_cast<AUTHORITY_KEYID*>(X509_get_ext_d2i(x509, NID_authority_key_identifier, nullptr, nullptr));
    if (aki == nullptr) {
        return {};
    }

    std::stringstream ss;
    if (aki->keyid != nullptr) {
        for (int i = 0; i < aki->keyid->length; i++) {
            ss << std::setw(2) << std::setfill('0') << std::hex << static_cast<int>(aki->keyid->data[i]);
        }
    }

    AUTHORITY_KEYID_free(aki);
    return ss.str();
}

std::string OpenSSLSupplier::x509_get_public_key_algorithm(X509Handle* handle) {
    X509* x509 = get(handle);

    if (x509 == nullptr) {
        return {};
    }

    // Borrowed reference, must not be freed
    EVP_PKEY* pkey = X509_get0_pubkey(x509);
    if (pkey == nullptr) {
        return {};
    }

    // EC keys are told apart by their curve: that is what ISO 15118-2 (prime256v1) and
    // ISO 15118-20 (secp521r1) prescribe for the SECC leaf.
    std::array<char, 64> group{};
    std::size_t group_len = 0;
    if (EVP_PKEY_get_group_name(pkey, group.data(), group.size(), &group_len) == 1 && group_len > 0) {
        return std::string(group.data(), group_len);
    }

    const char* type_name = EVP_PKEY_get0_type_name(pkey);
    return (type_name != nullptr) ? std::string(type_name) : std::string{};
}

std::string OpenSSLSupplier::x509_get_crl_distribution_points(X509Handle* handle) {
    const X509* x509 = get(handle);
    if (x509 == nullptr) {
        return {};
    }

    CRL_DIST_POINTS* crl_dp =
        static_cast<CRL_DIST_POINTS*>(X509_get_ext_d2i(x509, NID_crl_distribution_points, nullptr, nullptr));
    if (crl_dp == nullptr) {
        return {};
    }

    std::vector<std::string> uris;

    for (int i = 0; i < sk_DIST_POINT_num(crl_dp); i++) {
        const DIST_POINT* dp = sk_DIST_POINT_value(crl_dp, i);
        if (dp == nullptr || dp->distpoint == nullptr) {
            continue;
        }

        // type 0 == fullName
        if (dp->distpoint->type != 0) {
            continue;
        }

        const GENERAL_NAMES* names = dp->distpoint->name.fullname;
        for (int j = 0; j < sk_GENERAL_NAME_num(names); j++) {
            const GENERAL_NAME* gen = sk_GENERAL_NAME_value(names, j);
            if (gen == nullptr || gen->type != GEN_URI) {
                continue;
            }

            const ASN1_IA5STRING* uri = gen->d.uniformResourceIdentifier;
            if (uri == nullptr) {
                continue;
            }

            // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): needed because of OpenSSL API
            uris.emplace_back(reinterpret_cast<const char*>(ASN1_STRING_get0_data(uri)),
                              ASN1_STRING_length(uri));
        }
    }

    CRL_DIST_POINTS_free(crl_dp);

    std::ostringstream oss;
    for (std::size_t i = 0; i < uris.size(); ++i) {
        if (i > 0) {
            oss << ", ";
        }
        oss << uris[i];
    }
    return oss.str();
}

std::string OpenSSLSupplier::x509_get_not_before(X509Handle* handle) {
    const X509* x509 = get(handle);
    if (x509 == nullptr) {
        return {};
    }

    return asn1_time_to_iso8601(X509_get0_notBefore(x509));
}

std::string OpenSSLSupplier::x509_get_not_after(X509Handle* handle) {
    const X509* x509 = get(handle);
    if (x509 == nullptr) {
        return {};
    }

    return asn1_time_to_iso8601(X509_get0_notAfter(x509));
}

std::string OpenSSLSupplier::x509_get_public_key_algorithm(X509Handle* handle) {
    X509* x509 = get(handle);
    if (x509 == nullptr) {
        return {};
    }

    EVP_PKEY* pkey = X509_get_pubkey(x509);
    if (pkey == nullptr) {
        return {};
    }

    const int nid = EVP_PKEY_base_id(pkey);
    const char* short_name = OBJ_nid2sn(nid);
    std::string result = (short_name != nullptr) ? short_name : "";

    EVP_PKEY_free(pkey);
    return result;
}

std::string OpenSSLSupplier::x509_get_public_key_bits(X509Handle* handle) {
    X509* x509 = get(handle);
    if (x509 == nullptr) {
        return {};
    }

    EVP_PKEY* pkey = X509_get_pubkey(x509);
    if (pkey == nullptr) {
        return {};
    }

    const int bits = EVP_PKEY_bits(pkey);
    EVP_PKEY_free(pkey);

    if (bits <= 0) {
        return {};
    }

    return std::to_string(bits);
}

std::string OpenSSLSupplier::x509_get_extended_key_usage(X509Handle* handle) {
    const X509* x509 = get(handle);
    if (x509 == nullptr) {
        return {};
    }

    EXTENDED_KEY_USAGE* eku = static_cast<EXTENDED_KEY_USAGE*>(
        X509_get_ext_d2i(x509, NID_ext_key_usage, nullptr, nullptr));
    if (eku == nullptr) {
        return {};
    }

    std::vector<std::string> oids;
    for (int i = 0; i < sk_ASN1_OBJECT_num(eku); i++) {
        const ASN1_OBJECT* obj = sk_ASN1_OBJECT_value(eku, i);
        if (obj == nullptr) {
            continue;
        }

        char oid_buffer[128] = {};
        OBJ_obj2txt(oid_buffer, sizeof(oid_buffer), obj, 1);
        oids.emplace_back(oid_buffer);
    }

    EXTENDED_KEY_USAGE_free(eku);

    std::ostringstream oss;
    for (std::size_t i = 0; i < oids.size(); ++i) {
        if (i > 0) {
            oss << ", ";
        }
        oss << oids[i];
    }
    return oss.str();
}

std::string OpenSSLSupplier::x509_get_certificate_policies(X509Handle* handle) {
    const X509* x509 = get(handle);
    if (x509 == nullptr) {
        return {};
    }

    CERTIFICATEPOLICIES* policies = static_cast<CERTIFICATEPOLICIES*>(
        X509_get_ext_d2i(x509, NID_certificate_policies, nullptr, nullptr));
    if (policies == nullptr) {
        return {};
    }

    std::vector<std::string> oids;
    for (int i = 0; i < sk_POLICYINFO_num(policies); i++) {
        const POLICYINFO* policy = sk_POLICYINFO_value(policies, i);
        if (policy == nullptr || policy->policyid == nullptr) {
            continue;
        }

        char oid_buffer[128] = {};
        OBJ_obj2txt(oid_buffer, sizeof(oid_buffer), policy->policyid, 1);
        oids.emplace_back(oid_buffer);
    }

    CERTIFICATEPOLICIES_free(policies);

    std::ostringstream oss;
    for (std::size_t i = 0; i < oids.size(); ++i) {
        if (i > 0) {
            oss << ", ";
        }
        oss << oids[i];
    }
    return oss.str();
}

std::string OpenSSLSupplier::x509_get_authority_info_access(X509Handle* handle) {
    const X509* x509 = get(handle);
    if (x509 == nullptr) {
        return {};
    }

    AUTHORITY_INFO_ACCESS* aia = static_cast<AUTHORITY_INFO_ACCESS*>(
        X509_get_ext_d2i(x509, NID_info_access, nullptr, nullptr));
    if (aia == nullptr) {
        return {};
    }

    std::vector<std::string> uris;
    for (int i = 0; i < sk_ACCESS_DESCRIPTION_num(aia); i++) {
        const ACCESS_DESCRIPTION* ad = sk_ACCESS_DESCRIPTION_value(aia, i);
        if (ad == nullptr || ad->location == nullptr) {
            continue;
        }

        if (ad->location->type != GEN_URI) {
            continue;
        }

        const ASN1_IA5STRING* uri = ad->location->d.uniformResourceIdentifier;
        if (uri == nullptr) {
            continue;
        }

        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): needed because of OpenSSL API
        uris.emplace_back(reinterpret_cast<const char*>(ASN1_STRING_get0_data(uri)),
                          ASN1_STRING_length(uri));
    }

    AUTHORITY_INFO_ACCESS_free(aia);

    std::ostringstream oss;
    for (std::size_t i = 0; i < uris.size(); ++i) {
        if (i > 0) {
            oss << ", ";
        }
        oss << uris[i];
    }
    return oss.str();
}

std::string OpenSSLSupplier::x509_get_key_hash(X509Handle* handle) {
    const X509* x509 = get(handle);

    if (x509 == nullptr) {
        return {};
    }

    std::array<unsigned char, SHA256_DIGEST_LENGTH> tmphash;
    X509_pubkey_digest(x509, EVP_sha256(), tmphash.data(), nullptr);
    std::stringstream ss;
    for (int i = 0; i < SHA256_DIGEST_LENGTH; i++) {
        ss << std::setw(2) << std::setfill('0') << std::hex << (int)tmphash.at(i);
    }

    return ss.str();
}

std::string OpenSSLSupplier::x509_get_responder_url(X509Handle* handle) {
    X509* x509 = get(handle);

    if (x509 == nullptr) {
        return {};
    }

    const auto ocsp = X509_get1_ocsp(x509);
    std::string responder_url;

    if (ocsp != nullptr) {
        for (int i = 0; i < sk_OPENSSL_STRING_num(ocsp); i++) {
            const char* url = sk_OPENSSL_STRING_value(ocsp, i);
            if (url != nullptr) {
                responder_url.append(url);
            }
        }

        X509_email_free(ocsp);
    }

    if (responder_url.empty()) {
        EVLOG_warning << "Could not retrieve OCSP Responder URL from certificate";
    }

    return responder_url;
}

bool OpenSSLSupplier::x509_has_extension(X509Handle* handle, const std::string& name) {
    const X509* x509 = get(handle);
    if (x509 == nullptr) {
        return false;
    }

    const int nid = extension_name_to_nid(name);
    if (nid == NID_undef) {
        return false;
    }

    return X509_get_ext_by_NID(x509, nid, -1) >= 0;
}

bool OpenSSLSupplier::x509_is_extension_critical(X509Handle* handle, const std::string& name) {
    const X509* x509 = get(handle);
    if (x509 == nullptr) {
        return false;
    }

    const int nid = extension_name_to_nid(name);
    if (nid == NID_undef) {
        return false;
    }

    const int index = X509_get_ext_by_NID(x509, nid, -1);
    if (index < 0) {
        return false;
    }

    const X509_EXTENSION* ext = X509_get_ext(x509, index);
    return ext != nullptr && X509_EXTENSION_get_critical(ext) == 1;
}

bool OpenSSLSupplier::x509_get_validity(X509Handle* handle, std::int64_t& out_valid_in, std::int64_t& out_valid_to) {
    const X509* x509 = get(handle);

    if (x509 == nullptr) {
        return false;
    }

    // For valid_in and valid_to
    const ASN1_TIME* notBefore = X509_get_notBefore(x509);
    const ASN1_TIME* notAfter = X509_get_notAfter(x509);

    int day = 0;
    int sec = 0;
    ASN1_TIME_diff(&day, &sec, nullptr, notBefore);
    out_valid_in =
        std::chrono::duration_cast<std::chrono::seconds>(days_to_seconds(day)).count() + sec; // Convert days to seconds
    ASN1_TIME_diff(&day, &sec, nullptr, notAfter);
    out_valid_to =
        std::chrono::duration_cast<std::chrono::seconds>(days_to_seconds(day)).count() + sec; // Convert days to seconds

    return true;
}

bool OpenSSLSupplier::x509_is_child(X509Handle* child, X509Handle* parent) {
    // A certif can't be it's own parent, use is_selfsigned if that is intended
    if (child == parent) {
        return false;
    }

    X509* x509_parent = get(parent);
    X509* x509_child = get(child);

    if (x509_parent == nullptr || x509_child == nullptr) {
        return false;
    }

    const X509_STORE_ptr store(X509_STORE_new());
    X509_STORE_add_cert(store.get(), x509_parent);

    const X509_STORE_CTX_ptr ctx(X509_STORE_CTX_new());
    X509_STORE_CTX_init(ctx.get(), store.get(), x509_child, nullptr);

    // If the parent is not a self-signed certificate, assume we have a partial chain
    if (x509_is_selfsigned(parent) == false) {
        // TODO(ioan): see if this strict flag is required, caused many problems
        // X509_STORE_CTX_set_flags(ctx.get(), X509_V_FLAG_X509_STRICT);

        X509_STORE_CTX_set_flags(ctx.get(), X509_V_FLAG_PARTIAL_CHAIN);
    }

    if (iso20::key_type(X509_get0_pubkey(x509_child)) != iso20::KeyType::None) {
        X509_STORE_CTX_set_verify_cb(ctx.get(), iso20::verify_annex_b_extensions);
    }

    if (X509_verify_cert(ctx.get()) != 1) {
        const int ec = X509_STORE_CTX_get_error(ctx.get());
        const char* error = X509_verify_cert_error_string(ec);

        EVLOG_debug << "Certificate issued by error: " << ((error != nullptr) ? error : "UNKNOWN");
        return false;
    }

    return true;
}

bool OpenSSLSupplier::x509_is_selfsigned(X509Handle* handle) {
    X509* x509 = get(handle);

    if (x509 == nullptr) {
        return false;
    }

    return (X509_self_signed(x509, 0) == 1);
}

bool OpenSSLSupplier::x509_is_ca(X509Handle* handle) {
    X509* x509 = get(handle);

    if (x509 == nullptr) {
        return false;
    }

    return (X509_check_ca(x509) != 0);
}

bool OpenSSLSupplier::x509_is_equal(X509Handle* a, X509Handle* b) {
    return (X509_cmp(get(a), get(b)) == 0);
}

X509Handle_ptr OpenSSLSupplier::x509_duplicate_unique(X509Handle* handle) {
    return std::make_unique<X509HandleOpenSSL>(X509_dup(get(handle)));
}

CertificateValidationResult OpenSSLSupplier::x509_verify_certificate_chain(
    X509Handle* target, const std::vector<X509Handle*>& parents, const std::vector<X509Handle*>& untrusted_subcas,
    bool allow_future_certificates, const std::optional<fs::path> dir_path, const std::optional<fs::path> file_path) {

    const X509_STORE_ptr store_ptr(X509_STORE_new());
    const X509_STORE_CTX_ptr store_ctx_ptr(X509_STORE_CTX_new());

    for (auto parent : parents) {
        X509_STORE_add_cert(store_ptr.get(), get(parent));
    }

    if (dir_path.has_value() || file_path.has_value()) {
        const char* c_dir_path = dir_path.has_value() ? dir_path.value().c_str() : nullptr;
        const char* c_file_path = file_path.has_value() ? file_path.value().c_str() : nullptr;

        if (1 != X509_STORE_load_locations(store_ptr.get(), c_file_path, c_dir_path)) {
            EVLOG_warning << "X509 could not load store locations!";
            return CertificateValidationResult::Unknown;
        }

        if (dir_path.has_value()) {
            if (X509_STORE_add_lookup(store_ptr.get(), X509_LOOKUP_file()) == nullptr) {
                EVLOG_warning << "X509 could not add store lookup!";
                return CertificateValidationResult::Unknown;
            }
        }
    }

    X509_STACK_UNSAFE_ptr untrusted = nullptr;

    // Build potentially untrusted intermediary (subca) certificates
    if (false == untrusted_subcas.empty()) {
        untrusted = X509_STACK_UNSAFE_ptr(sk_X509_new_null());
        const int flags = X509_ADD_FLAG_NO_DUP | X509_ADD_FLAG_NO_SS;

        for (auto& untrusted_cert : untrusted_subcas) {
            if (1 != X509_add_cert(untrusted.get(), get(untrusted_cert), flags)) {
                EVLOG_error << "X509 could not create untrusted store stack!";
                return CertificateValidationResult::Unknown;
            }
        }
    }

    if (1 != X509_STORE_CTX_init(store_ctx_ptr.get(), store_ptr.get(), get(target), untrusted.get())) {
        EVLOG_error << "X509 could not init x509 store ctx!";
        return CertificateValidationResult::Unknown;
    }

    if (iso20::key_type(X509_get0_pubkey(get(target))) != iso20::KeyType::None) {
        X509_STORE_CTX_set_verify_cb(store_ctx_ptr.get(), iso20::verify_annex_b_extensions);
    }

    if (allow_future_certificates && !set_future_leaf_verification_time(store_ctx_ptr.get(), get(target))) {
        EVLOG_warning << "X509 could not determine the verification time from the leaf's notBefore!";
        return CertificateValidationResult::Unknown;
    }

    // verifies the certificate chain based on ctx, including the validity period of every certificate in it
    if (X509_verify_cert(store_ctx_ptr.get()) != 1) {
        const int ec = X509_STORE_CTX_get_error(store_ctx_ptr.get());
        return to_certificate_error(ec);
    }

    return CertificateValidationResult::Valid;
}

KeyValidationResult OpenSSLSupplier::x509_check_private_key(X509Handle* handle, std::string private_key,
                                                            std::optional<std::string> password) {
    const X509* x509 = get(handle);

    if (x509 == nullptr) {
        return KeyValidationResult::Unknown;
    }

    {
        const OpenSSLProvider provider; // ensure providers are loaded
                                        // minimise holding the mutex
    }

    const BIO_ptr bio(BIO_new_mem_buf(private_key.c_str(), -1));
    // Passing password string since if NULL is provided, the password CB will be called
    const EVP_PKEY_ptr evp_pkey(
        PEM_read_bio_PrivateKey(bio.get(), nullptr, nullptr, (void*)password.value_or("").c_str()));

    const bool bResult = true;
    if (!evp_pkey) {
        EVLOG_warning << "Invalid evp_pkey error: " << ERR_error_string(ERR_get_error(), nullptr)
                      << " Password configured correctly?";
        ERR_print_errors_fp(stderr);

        return KeyValidationResult::KeyLoadFailure;
    }

    KeyValidationResult result = KeyValidationResult::Unknown;

    if (X509_check_private_key(x509, evp_pkey.get()) == 1) {
        result = KeyValidationResult::Valid;
    } else {
        result = KeyValidationResult::Invalid;
    }

    return result;
}

bool OpenSSLSupplier::x509_verify_signature(X509Handle* handle, const std::vector<std::uint8_t>& signature,
                                            const std::vector<std::uint8_t>& data) {
    {
        const OpenSSLProvider provider; // ensure providers are loaded
                                        // minimise holding the mutex
    }

    // extract public key
    X509* x509 = get(handle);

    if (x509 == nullptr) {
        return false;
    }

    const EVP_PKEY_ptr public_key_ptr(X509_get_pubkey(x509));

    if (public_key_ptr.get() == nullptr) {
        EVLOG_error << "Error during X509_get_pubkey";
        return false;
    }

    // verify file signature
    const EVP_PKEY_CTX_ptr public_key_context_ptr(EVP_PKEY_CTX_new(public_key_ptr.get(), nullptr));

    if (public_key_context_ptr.get() == nullptr) {
        EVLOG_error << "Error setting up public key context";
        return false;
    }

    if (EVP_PKEY_verify_init(public_key_context_ptr.get()) <= 0) {
        EVLOG_error << "Error during EVP_PKEY_verify_init";
        return false;
    }

    if (EVP_PKEY_CTX_set_signature_md(public_key_context_ptr.get(), EVP_sha256()) <= 0) {
        EVLOG_error << "Error during EVP_PKEY_CTX_set_signature_md";
        return false;
    };

    const int result =
        EVP_PKEY_verify(public_key_context_ptr.get(),
                        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): needed because of OpenSSL API
                        reinterpret_cast<const unsigned char*>(signature.data()), signature.size(),
                        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): needed because of OpenSSL API
                        reinterpret_cast<const unsigned char*>(data.data()), data.size());

    EVP_cleanup();

    if (result != 1) {
        EVLOG_error << "Failure to verify: " << result;
        return false;
    }
    EVLOG_debug << "Successful verification";
    return true;
}

CertificateSignRequestResult OpenSSLSupplier::x509_generate_csr(const CertificateSigningRequestInfo& csr_info,
                                                                std::string& out_csr) {

    KeyHandle_ptr gen_key;
    EVP_PKEY_CTX_ptr ctx;

    if (false == s_generate_key(csr_info.key_info, gen_key, ctx)) {
        return CertificateSignRequestResult::KeyGenerationError;
    }

    EVP_PKEY* key = get(gen_key.get());

    // X509 CSR request
    const X509_REQ_ptr x509_req_ptr(X509_REQ_new());

    if (nullptr == x509_req_ptr.get()) {
        EVLOG_error << "Failed to create CSR request!";
        ERR_print_errors_fp(stderr);

        return CertificateSignRequestResult::Unknown;
    }

    // set version of x509 req
    const int n_version = csr_info.n_version;

    if (0 == X509_REQ_set_version(x509_req_ptr.get(), n_version)) {
        EVLOG_error << "Failed to set csr version!";
        ERR_print_errors_fp(stderr);

        return CertificateSignRequestResult::VersioningError;
    }

    // set public key of x509 req
    if (0 == X509_REQ_set_pubkey(x509_req_ptr.get(), key)) {
        EVLOG_error << "Failed to set csr pubkey!";
        ERR_print_errors_fp(stderr);

        return CertificateSignRequestResult::PubkeyError;
    }

    X509_NAME* x509Name = X509_REQ_get_subject_name(x509_req_ptr.get());

    // set subject of x509 req
    X509_NAME_add_entry_by_txt(
        x509Name, "C", MBSTRING_ASC,
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): needed because of OpenSSL API
        reinterpret_cast<const unsigned char*>(csr_info.country.c_str()), -1, -1, 0);
    X509_NAME_add_entry_by_txt(
        x509Name, "O", MBSTRING_ASC,
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): needed because of OpenSSL API
        reinterpret_cast<const unsigned char*>(csr_info.organization.c_str()), -1, -1, 0);
    X509_NAME_add_entry_by_txt(
        x509Name, "CN", MBSTRING_ASC,
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): needed because of OpenSSL API
        reinterpret_cast<const unsigned char*>(csr_info.commonName.c_str()), -1, -1, 0);
    if (csr_info.domain_component.has_value()) {
        X509_NAME_add_entry_by_txt(
            x509Name, "DC", MBSTRING_ASC,
            // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): needed because of OpenSSL API
            reinterpret_cast<const unsigned char*>(csr_info.domain_component->c_str()), -1, -1, 0);
    }

    STACK_OF(X509_EXTENSION)* extensions = sk_X509_EXTENSION_new_null();
    std::string key_usage = "critical, digitalSignature";
    if (csr_info.key_agreement) {
        key_usage += ", keyAgreement";
    }
    X509_EXTENSION* ext_key_usage = X509V3_EXT_conf_nid(nullptr, nullptr, NID_key_usage, key_usage.c_str());
    X509_EXTENSION* ext_basic_constraints =
        X509V3_EXT_conf_nid(nullptr, nullptr, NID_basic_constraints, "critical,CA:false");
    sk_X509_EXTENSION_push(extensions, ext_key_usage);
    sk_X509_EXTENSION_push(extensions, ext_basic_constraints);

    std::vector<std::string> names;
    if (csr_info.dns_name.has_value()) {
        names.push_back({std::string("DNS:") + csr_info.dns_name.value()});
    }
    if (csr_info.ip_address.has_value()) {
        names.push_back({std::string("IP:") + csr_info.ip_address.value()});
    }

    X509_EXTENSION* ext_san = nullptr;
    if (!names.empty()) {
        auto comma_fold = [](std::string a, const std::string& b) { return std::move(a) + ',' + b; };
        const std::string value =
            std::accumulate(std::next(names.begin()), names.end(), std::string(names[0]), comma_fold);
        ext_san = X509V3_EXT_conf_nid(nullptr, nullptr, NID_subject_alt_name, value.c_str());
        sk_X509_EXTENSION_push(extensions, ext_san);
    }

    const bool result = X509_REQ_add_extensions(x509_req_ptr.get(), extensions) != 0;
    X509_EXTENSION_free(ext_key_usage);
    X509_EXTENSION_free(ext_basic_constraints);
    X509_EXTENSION_free(ext_san);
    sk_X509_EXTENSION_free(extensions);

    if (!result) {
        EVLOG_error << "Failed to add csr extensions!";
        ERR_print_errors_fp(stderr);

        return CertificateSignRequestResult::ExtensionsError;
    }

    // sign the certificate with the private key. ISO 15118-20 pairs secp521r1 with SHA-512
    // (ecdsa-with-SHA512); everything else keeps SHA-256
    const EVP_MD* digest = (csr_info.key_info.key_type == CryptoKeyType::EC_secp521r1) ? EVP_sha512() : EVP_sha256();
    const bool x509_signed = X509_REQ_sign(x509_req_ptr.get(), key, digest) != 0;

    if (x509_signed == false) {
        EVLOG_error << "Failed to sign csr with error!";
        ERR_print_errors_fp(stderr);

        return CertificateSignRequestResult::SigningError;
    }

    // write csr
    const BIO_ptr bio(BIO_new(BIO_s_mem()));
    PEM_write_bio_X509_REQ(bio.get(), x509_req_ptr.get());

    const BUF_MEM* mem_csr = nullptr;
    BIO_get_mem_ptr(bio.get(), &mem_csr);

    out_csr = std::string(mem_csr->data, mem_csr->length);

    return CertificateSignRequestResult::Valid;
}

bool OpenSSLSupplier::digest_file_sha256(const fs::path& path, std::vector<std::uint8_t>& out_digest) {
    EVP_MD_CTX_ptr md_context_ptr(EVP_MD_CTX_create());
    if (md_context_ptr.get() == nullptr) {
        EVLOG_error << "Could not create EVP_MD_CTX";
        return false;
    }

    const EVP_MD* md = EVP_get_digestbyname("SHA256");
    if (EVP_DigestInit_ex(md_context_ptr.get(), md, nullptr) == 0) {
        EVLOG_error << "Error during EVP_DigestInit_ex";
        return false;
    }

    bool digest_error = false;

    unsigned int sha256_out_length = 0;
    std::array<std::uint8_t, EVP_MAX_MD_SIZE> sha256_out;

    // calculate sha256 of file
    const bool processed_file = filesystem_utils::process_file(
        path, BUFSIZ, [&](const std::uint8_t* bytes, std::size_t read, bool last_chunk) -> bool {
            if (read > 0) {
                if (EVP_DigestUpdate(md_context_ptr.get(), bytes, read) == 0) {
                    EVLOG_error << "Error during EVP_DigestUpdate";
                    digest_error = true;
                    return true;
                }
            }

            if (last_chunk) {
                // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): needed because of OpenSSL API
                if (EVP_DigestFinal_ex(md_context_ptr.get(), reinterpret_cast<unsigned char*>(sha256_out.data()),
                                       &sha256_out_length) == 0) {
                    EVLOG_error << "Error during EVP_DigestFinal_ex";
                    digest_error = true;
                    return true;
                }
            }

            return false;
        });

    if ((processed_file == false) || (digest_error == true)) {
        EVLOG_error << "Could not digest file at: " << path.string();
        return false;
    }

    out_digest.clear();
    std::copy_n(sha256_out.begin(), sha256_out_length, std::back_inserter((out_digest)));

    return true;
}

namespace {
template <typename T> bool base64_decode(const std::string& base64_string, T& out_decoded) {
    // EVP_DecodeUpdate takes the input length and returns the output length as int
    if (base64_string.size() > static_cast<std::size_t>(std::numeric_limits<int>::max() / 2)) {
        EVLOG_error << "Input of " << base64_string.size() << " bytes is too large for base64 decoding";
        return false;
    }

    const EVP_ENCODE_CTX_ptr base64_decode_context_ptr(EVP_ENCODE_CTX_new());
    if (!base64_decode_context_ptr.get()) {
        EVLOG_error << "Error during EVP_ENCODE_CTX_new";
        return false;
    }

    EVP_DecodeInit(base64_decode_context_ptr.get());
    if (!base64_decode_context_ptr.get()) {
        EVLOG_error << "Error during EVP_DecodeInit";
        return false;
    }

    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): needed because of OpenSSL API
    const auto* encoded_str = reinterpret_cast<const unsigned char*>(base64_string.data());
    const int base64_length = static_cast<int>(base64_string.size());

    std::vector<std::uint8_t> decoded_out(EVP_DECODE_LENGTH(base64_string.size()));

    int decoded_out_length = 0;
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): needed because of OpenSSL API
    if (EVP_DecodeUpdate(base64_decode_context_ptr.get(), reinterpret_cast<unsigned char*>(decoded_out.data()),
                         &decoded_out_length, encoded_str, base64_length) < 0) {
        EVLOG_error << "Error during DecodeUpdate";
        return false;
    }

    int decode_final_out = 0;
    if (EVP_DecodeFinal(base64_decode_context_ptr.get(),
                        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): needed because of OpenSSL API
                        std::next(reinterpret_cast<unsigned char*>(decoded_out.data()), decoded_out_length),
                        &decode_final_out) < 0) {
        EVLOG_error << "Error during EVP_DecodeFinal";
        return false;
    }

    out_decoded.clear();
    std::copy_n(decoded_out.begin(), decoded_out_length + decode_final_out, std::back_inserter((out_decoded)));

    return true;
}

bool base64_encode(const unsigned char* bytes_str, std::size_t bytes_size, std::string& out_encoded) {
    // EVP_EncodeUpdate takes the input length and returns the output length as int
    if (bytes_size > static_cast<std::size_t>(std::numeric_limits<int>::max() / 2)) {
        EVLOG_error << "Input of " << bytes_size << " bytes is too large for base64 encoding";
        return false;
    }

    const EVP_ENCODE_CTX_ptr base64_encode_context_ptr(EVP_ENCODE_CTX_new());
    if (base64_encode_context_ptr.get() == nullptr) {
        EVLOG_error << "Error during EVP_ENCODE_CTX_new";
        return false;
    }

    EVP_EncodeInit(base64_encode_context_ptr.get());
    // evp_encode_ctx_set_flags(base64_encode_context_ptr.get(), EVP_ENCODE_CTX_NO_NEWLINES); // Of course it's not
    // public

    if (base64_encode_context_ptr.get() == nullptr) {
        EVLOG_error << "Error during EVP_EncodeInit";
        return false;
    }

    // EVP_ENCODE_LENGTH includes the newline EVP_EncodeUpdate inserts after every 64 characters and the final block
    std::vector<char> base64_out(EVP_ENCODE_LENGTH(bytes_size));
    int full_len = 0;

    int base64_out_length = 0;
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): needed because of OpenSSL API
    if (EVP_EncodeUpdate(base64_encode_context_ptr.get(), reinterpret_cast<unsigned char*>(base64_out.data()),
                         &base64_out_length, bytes_str, static_cast<int>(bytes_size)) < 0) {
        EVLOG_error << "Error during EVP_EncodeUpdate";
        return false;
    }
    full_len += base64_out_length;

    EVP_EncodeFinal(base64_encode_context_ptr.get(),
                    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): needed because of OpenSSL API
                    std::next(reinterpret_cast<unsigned char*>(base64_out.data()), base64_out_length),
                    &base64_out_length);
    full_len += base64_out_length;

    out_encoded.assign(base64_out.data(), full_len);

    return true;
}
} // namespace

bool OpenSSLSupplier::base64_decode_to_bytes(const std::string& base64_string, std::vector<std::uint8_t>& out_decoded) {
    return base64_decode<std::vector<std::uint8_t>>(base64_string, out_decoded);
}

bool OpenSSLSupplier::base64_decode_to_string(const std::string& base64_string, std::string& out_decoded) {
    return base64_decode<std::string>(base64_string, out_decoded);
}

bool OpenSSLSupplier::base64_encode_from_bytes(const std::vector<std::uint8_t>& bytes, std::string& out_encoded) {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): needed for API usage
    return base64_encode(reinterpret_cast<const unsigned char*>(bytes.data()), bytes.size(), out_encoded);
}

bool OpenSSLSupplier::base64_encode_from_string(const std::string& string, std::string& out_encoded) {
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): needed for API usage
    return base64_encode(reinterpret_cast<const unsigned char*>(string.data()), string.size(), out_encoded);
}

} // namespace evse_security