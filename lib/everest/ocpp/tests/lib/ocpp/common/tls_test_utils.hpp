// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <cstdint>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include <openssl/evp.h>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>

/// \brief Certificates and TLS handshakes in memory, for tests
namespace ocpp::tls::testing {

struct Deleter {
    void operator()(EVP_PKEY* p) const {
        EVP_PKEY_free(p);
    }
    void operator()(X509* p) const {
        X509_free(p);
    }
    void operator()(SSL_CTX* p) const {
        SSL_CTX_free(p);
    }
    void operator()(SSL* p) const {
        SSL_free(p);
    }
};
template <typename T> using Ptr = std::unique_ptr<T, Deleter>;

struct Certificate {
    Ptr<EVP_PKEY> key;
    Ptr<X509> x509;
};

enum class Role {
    Ca,
    Server,
    Client,
    WithoutExtendedKeyUsage
};

inline void require(bool condition, const char* what) {
    if (!condition) {
        throw std::runtime_error(what);
    }
}

/// \param key_type "RSA", "ED25519", "ML-DSA-65", "ML-DSA-87" or the name of an EC group
inline Ptr<EVP_PKEY> make_key(const std::string& key_type) {
    EVP_PKEY* key = nullptr;
    if (key_type == "RSA") {
        key = EVP_PKEY_Q_keygen(nullptr, nullptr, "RSA", static_cast<std::size_t>(2048));
    } else if (key_type.rfind("P-", 0) == 0) {
        key = EVP_PKEY_Q_keygen(nullptr, nullptr, "EC", key_type.c_str());
    } else {
        key = EVP_PKEY_Q_keygen(nullptr, nullptr, key_type.c_str());
    }
    require(key != nullptr, "key generation failed");
    return Ptr<EVP_PKEY>(key);
}

/// \param issuer nullptr for a self-signed certificate
inline Certificate make_certificate(const std::string& name, const std::string& key_type, Role role,
                                    const Certificate* issuer) {
    static std::int64_t serial = 1;

    Certificate result{make_key(key_type), Ptr<X509>(X509_new())};
    auto* x509 = result.x509.get();
    X509_set_version(x509, X509_VERSION_3);
    ASN1_INTEGER_set_int64(X509_get_serialNumber(x509), serial++);
    X509_gmtime_adj(X509_getm_notBefore(x509), -3600);
    X509_gmtime_adj(X509_getm_notAfter(x509), 3600);
    X509_set_pubkey(x509, result.key.get());
    X509_NAME_add_entry_by_txt(X509_get_subject_name(x509), "CN", MBSTRING_ASC,
                               reinterpret_cast<const unsigned char*>(name.c_str()), -1, -1, 0);

    const auto& signer = (issuer != nullptr) ? *issuer : result;
    X509_set_issuer_name(x509, X509_get_subject_name(signer.x509.get()));

    const auto add_extension = [x509](int nid, const std::string& value) {
        auto* extension = X509V3_EXT_conf_nid(nullptr, nullptr, nid, value.c_str());
        require(extension != nullptr, "invalid extension");
        X509_add_ext(x509, extension, -1);
        X509_EXTENSION_free(extension);
    };
    add_extension(NID_basic_constraints, role == Role::Ca ? "critical,CA:TRUE" : "critical,CA:FALSE");
    if (role == Role::Server) {
        add_extension(NID_ext_key_usage, "serverAuth");
    } else if (role == Role::Client) {
        add_extension(NID_ext_key_usage, "clientAuth");
    }
    if (role != Role::Ca) {
        add_extension(NID_subject_alt_name, "DNS:" + name);
    }

    // Ed25519 and ML-DSA sign the message without a separate digest
    const bool uses_digest = EVP_PKEY_is_a(signer.key.get(), "RSA") == 1 or EVP_PKEY_is_a(signer.key.get(), "EC") == 1;
    require(X509_sign(x509, signer.key.get(), uses_digest ? EVP_sha384() : nullptr) != 0, "signing failed");
    return result;
}

/// \brief Certificate chain from the leaf to the root, with one key type per certificate
struct Chain {
    std::vector<Certificate> certificates;

    Chain(const std::string& name, Role role, const std::vector<std::string>& key_types) {
        for (auto it = key_types.rbegin(); it != key_types.rend(); ++it) {
            const bool leaf = std::next(it) == key_types.rend();
            const auto* issuer = certificates.empty() ? nullptr : &certificates.front();
            auto certificate = make_certificate(leaf ? name : name + " CA " + std::to_string(certificates.size()), *it,
                                                leaf ? role : Role::Ca, issuer);
            certificates.insert(certificates.begin(), std::move(certificate));
        }
    }

    const Certificate& root() const {
        return certificates.back();
    }

    /// \brief Presents the leaf and the intermediate certificates in handshakes of \p ctx
    void use_in(SSL_CTX& ctx) const {
        require(SSL_CTX_use_certificate(&ctx, certificates.front().x509.get()) == 1, "certificate rejected");
        require(SSL_CTX_use_PrivateKey(&ctx, certificates.front().key.get()) == 1, "key rejected");
        for (std::size_t i = 1; i + 1 < certificates.size(); i++) {
            SSL_CTX_add1_chain_cert(&ctx, certificates[i].x509.get());
        }
    }

    void trust_in(SSL_CTX& ctx) const {
        X509_STORE_add_cert(SSL_CTX_get_cert_store(&ctx), root().x509.get());
        SSL_CTX_set_verify(&ctx, SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT, nullptr);
    }
};

inline Ptr<SSL_CTX> make_client_ctx(const Chain& csms) {
    Ptr<SSL_CTX> ctx(SSL_CTX_new(TLS_client_method()));
    csms.trust_in(*ctx);
    return ctx;
}

inline Ptr<SSL_CTX> make_server_ctx(const Chain& csms) {
    Ptr<SSL_CTX> ctx(SSL_CTX_new(TLS_server_method()));
    csms.use_in(*ctx);
    return ctx;
}

/// \brief Client and server connected through memory
struct Connection {
    Ptr<SSL> client;
    Ptr<SSL> server;
    bool established{false};

    /// \brief Delivers what follows the handshake, such as the session tickets of TLS 1.3
    void process_post_handshake_messages() {
        char byte{};
        SSL_read(client.get(), &byte, 1);
    }

    Connection(SSL_CTX& client_ctx, SSL_CTX& server_ctx) : client(SSL_new(&client_ctx)), server(SSL_new(&server_ctx)) {
        BIO* client_bio = nullptr;
        BIO* server_bio = nullptr;
        BIO_new_bio_pair(&client_bio, 0, &server_bio, 0);
        SSL_set_bio(client.get(), client_bio, client_bio);
        SSL_set_bio(server.get(), server_bio, server_bio);
        SSL_set_connect_state(client.get());
        SSL_set_accept_state(server.get());
    }

    bool handshake() {
        for (int i = 0; i < 100 and !established; i++) {
            const bool client_done = SSL_do_handshake(client.get()) == 1;
            const bool server_done = SSL_do_handshake(server.get()) == 1;
            established = client_done and server_done;
        }
        return established;
    }
};

} // namespace ocpp::tls::testing
