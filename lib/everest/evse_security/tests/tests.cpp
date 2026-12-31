// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <array>
#include "evse_security/utils/check_certificate_profile.hpp"
#include <atomic>
#include <fstream>
#include <gtest/gtest.h>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/pem.h>
#include <openssl/x509.h>
#include <openssl/x509v3.h>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <thread>

#include <evse_security/certificate/x509_bundle.hpp>
#include <evse_security/certificate/x509_wrapper.hpp>
#include <evse_security/evse_security.hpp>
#include <evse_security/utils/evse_filesystem.hpp>

#include <evse_security/crypto/evse_crypto.hpp>

#include <openssl/opensslv.h>

#ifdef USING_TPM2

// updates so that existing tests run with the OpenSSLProvider
#include <evse_security/crypto/openssl/openssl_provider.hpp>
#include <openssl/provider.h>

namespace evse_security {
const char* PROVIDER_TPM = "tpm2";
const char* PROVIDER_DEFAULT = "default";
typedef OpenSSLProvider TPMScopedProvider;

} // namespace evse_security
#endif // USING_TPM2

std::string read_file_to_string(const fs::path filepath) {
    fsstd::ifstream t(filepath.string());
    std::stringstream buffer;
    buffer << t.rdbuf();
    return buffer.str();
}

bool equal_certificate_strings(const std::string& cert1, const std::string& cert2) {
    for (int i = 0; i < cert1.length(); ++i) {
        if (i < cert1.length() && i < cert2.length()) {
            if (isalnum(cert1[i]) && isalnum(cert2[i]) && cert1[i] != cert2[i])
                return false;
        }
    }

    return true;
}

namespace {

template <typename Findings>
bool has_cert_violation(const Findings& findings) {
    for (const auto& f : findings) {
        switch (f.code) {
        case FindingCode::rule_critical_extension_missing:
        case FindingCode::rule_critical_flag_mismatch:
        case FindingCode::rule_required_field_missing:
        case FindingCode::rule_required_value_mismatch:
        case FindingCode::rule_forbidden_field_present:
        case FindingCode::key_usage_required_bit_missing:
        case FindingCode::key_usage_forbidden_bit_present:
        case FindingCode::basic_constraints_ca_mismatch:
        case FindingCode::basic_constraints_path_length_missing:
        case FindingCode::basic_constraints_path_length_mismatch:
        case FindingCode::basic_constraints_path_length_unexpected:
            return true;
        default:
            break;
        }
    }
    return false;
}

template <typename Findings>
std::string dump_findings(const Findings& findings) {
    if (findings.empty())
        return " (no findings)";
    std::string s = "\n";
    for (const auto& f : findings)
        s += "  - " + f.message + "\n";
    return s;
}

} // namespace


namespace evse_security {

class EvseSecurityTests : public ::testing::Test {
protected:
    std::unique_ptr<EvseSecurity> evse_security;

    virtual CertificateCheckMode certificate_check_mode() const {
        return CertificateCheckMode::Off;
    }

    virtual std::string cert_profiles_dir() const {
        return {};
    }

    void SetUp() override {
        fs::remove_all("certs");
        fs::remove_all("csr");

        install_certs();

        if (!fs::exists("key"))
            fs::create_directory("key");

        FilePaths file_paths;
        file_paths.csms_ca_bundle = fs::path("certs/ca/v2g/V2G_CA_BUNDLE.pem");
        file_paths.mf_ca_bundle = fs::path("certs/ca/v2g/V2G_CA_BUNDLE.pem");
        file_paths.mo_ca_bundle = fs::path("certs/ca/mo/MO_CA_BUNDLE.pem");
        file_paths.v2g_ca_bundle = fs::path("certs/ca/v2g/V2G_CA_BUNDLE.pem");
        file_paths.directories.csms_leaf_cert_directory = fs::path("certs/client/csms/");
        file_paths.directories.csms_leaf_key_directory = fs::path("certs/client/csms/");
        file_paths.directories.secc_leaf_cert_directory = fs::path("certs/client/cso/");
        file_paths.directories.secc_leaf_key_directory = fs::path("certs/client/cso/");

        this->evse_security = std::make_unique<EvseSecurity>(file_paths, "123456", std::nullopt, std::nullopt,
                                                    std::nullopt, std::nullopt, certificate_check_mode());

        const std::string profiles_dir = cert_profiles_dir();
        if (!profiles_dir.empty()) {
            file_paths.cert_profiles_dir = profiles_dir;
        }
        this->evse_security = std::make_unique<EvseSecurity>(
        file_paths, "123456", std::nullopt, std::nullopt,
        std::nullopt, std::nullopt, certificate_check_mode());
    }

    void TearDown() override {
        fs::remove_all("certs");
        fs::remove_all("csr");
    }

    virtual void install_certs() {
        std::system("./generate_test_certs.sh");
    }
};

class EvseSecurityTestsMulti : public EvseSecurityTests {
protected:
    void install_certs() override {
        std::system("./generate_test_certs_root_multi.sh");
    }
};

class EvseSecurityTestsMultiLeaf : public EvseSecurityTests {
protected:
    void install_certs() override {
        std::system("./generate_test_certs_leaf_multi.sh");
    }
};

class EvseSecurityTestsDualAlgorithmLeaf : public EvseSecurityTests {
protected:
    void install_certs() override {
        std::system("./generate_test_certs_leaf_dual_algorithm.sh");
    }
};

class EvseSecurityTestsWithRules : public EvseSecurityTests {
protected:
    std::string cert_profiles_dir() const override {
        return EVSE_SECURITY_TEST_PROFILES_DIR;
    }

    CertificateCheckMode certificate_check_mode() const override {
        return CertificateCheckMode::Enforce;
    }
};

class EvseSecurityTestsExpired : public EvseSecurityTests {
protected:
    static constexpr int GEN_CERTIFICATES = 30;

    std::set<fs::path> generated_bulk_certificates;

    void SetUp() override {
        EvseSecurityTests::SetUp();
        fs::remove_all("expired_bulk");

        fs::create_directory("expired_bulk");
        std::system("touch expired_bulk/index.txt");
        std::system("echo \"1000\" > expired_bulk/serial");

        // Generate many expired certificates
        int serial = 4096; // Hex 1000

        // Generate N certificates, N-5 expired, 5 non-expired
        std::time_t t = std::time(nullptr);
        std::tm* const time_info = std::localtime(&t);
        int current_year = 1900 + time_info->tm_year;

        for (int i = 0; i < GEN_CERTIFICATES; i++) {
            std::string CN = "Pionix";
            CN += std::to_string(i);

            std::vector<char> buffer;
            buffer.resize(2048);

            bool expired = (i < (GEN_CERTIFICATES - 5));
            int start_year;
            int end_year;

            if (expired) {
                start_year = (current_year - 5 - i);
                end_year = (current_year - 1 - i);
            } else {
                start_year = current_year;
                end_year = (current_year + i);
            }

            std::sprintf(
                buffer.data(),
                "openssl req -newkey rsa:512 -keyout expired_bulk/cert.key -out expired_bulk/cert.csr -nodes -subj "
                "\"/C=DE/L=Schonborn/CN=[%s]/emailAddress=email@pionix.com\"",
                CN.c_str());
            std::system(buffer.data());

            std::sprintf(
                buffer.data(),
                "openssl ca -selfsign -config expired_runtime/conf.cnf -batch -keyfile expired_bulk/cert.key -in "
                "expired_bulk/cert.csr -out expired_bulk/cert.pem -notext -startdate %d1213000000Z -enddate "
                "%d1213000000Z",
                start_year, end_year);
            std::system(buffer.data());

            // Copy certificates/keys over
            std::string cert_filename = "expired_bulk/cert.pem";
            std::string ckey_filename = "expired_bulk/cert.key";

            std::string target_cert =
                std::string(expired ? "certs/client/cso/SECC_LEAF_EXPIRED_" : "certs/client/cso/SECC_LEAF_VALID_") +
                +"st_" + std::to_string(start_year) + "_en_" + std::to_string(end_year) + ".pem";
            std::string target_ckey =
                std::string(expired ? "certs/client/cso/SECC_LEAF_EXPIRED_" : "certs/client/cso/SECC_LEAF_VALID_") +
                +"st_" + std::to_string(start_year) + "_en_" + std::to_string(end_year) + ".key";

            fs::copy(cert_filename, target_cert);
            fs::copy(ckey_filename, target_ckey);

            generated_bulk_certificates.emplace(target_cert);
            generated_bulk_certificates.emplace(target_ckey);

            fs::remove(cert_filename);
            fs::remove(ckey_filename);
        }
    }

    void TearDown() override {
        EvseSecurityTests::TearDown();

        fs::remove_all("expired_bulk");
    }
};

class EvseSecurityTestsCSMS : public ::testing::Test {
protected:
    std::unique_ptr<EvseSecurity> evse_security;

    void SetUp() override {
        fs::remove_all("csms_certs_temp");
        fs::create_directory("csms_certs_temp");
        fs::copy("csms_certs", "csms_certs_temp", fs::copy_options::recursive);

        FilePaths file_paths;
        file_paths.v2g_ca_bundle = fs::path("csms_certs_temp/ca/V2G_ROOT_CA.pem");
        file_paths.csms_ca_bundle = fs::path("certs/ca/v2g/V2G_CA_BUNDLE.pem");
        file_paths.mf_ca_bundle = fs::path("certs/ca/v2g/V2G_CA_BUNDLE.pem");
        file_paths.mo_ca_bundle = fs::path("certs/ca/mo/MO_CA_BUNDLE.pem");

        file_paths.directories.csms_leaf_cert_directory = fs::path("certs/client/csms/");
        file_paths.directories.csms_leaf_key_directory = fs::path("certs/client/csms/");
        file_paths.directories.secc_leaf_cert_directory = fs::path("csms_certs_temp/client/");
        file_paths.directories.secc_leaf_key_directory = fs::path("csms_certs_temp/client/");

        this->evse_security = std::make_unique<EvseSecurity>(file_paths, "123456");
    }

    void TearDown() override {
        fs::remove_all("csms_certs_temp");
    }
};

TEST_F(EvseSecurityTests, verify_basics) {
    const char* bundle_path = "certs/ca/v2g/V2G_CA_BUNDLE.pem";

    fsstd::ifstream file(bundle_path, std::ios::binary);
    std::string certificate_file((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());

    std::vector<std::string> certificate_strings;

    static const std::regex cert_regex("-----BEGIN CERTIFICATE-----[\\s\\S]*?-----END CERTIFICATE-----");
    std::string::const_iterator search_start(certificate_file.begin());

    std::smatch match;
    while (std::regex_search(search_start, certificate_file.cend(), match, cert_regex)) {
        std::string cert_data = match.str();
        try {
            certificate_strings.emplace_back(cert_data);
        } catch (const CertificateLoadException& e) {
            std::cout << "Could not load single certificate while splitting CA bundle: " << e.what() << std::endl;
        }
        search_start = match.suffix().first;
    }

    ASSERT_TRUE(certificate_strings.size() == 3);

    X509CertificateBundle bundle(fs::path(bundle_path), EncodingFormat::PEM);
    ASSERT_TRUE(bundle.is_using_bundle_file());

    std::cout << "Bundle hierarchy: " << std::endl << bundle.get_certificate_hierarchy().to_debug_string();

    auto certificates = bundle.split();
    ASSERT_TRUE(certificates.size() == 3);

    for (int i = 0; i < certificate_strings.size() - 1; ++i) {
        X509Wrapper cert(certificate_strings[i], EncodingFormat::PEM);
        X509Wrapper parent(certificate_strings[i + 1], EncodingFormat::PEM);

        ASSERT_TRUE(certificates[i].get_certificate_hash_data(parent) == cert.get_certificate_hash_data(parent));
        ASSERT_TRUE(equal_certificate_strings(cert.get_export_string(), certificate_strings[i]));
    }

    auto root_cert_idx = certificate_strings.size() - 1;
    X509Wrapper root_cert(certificate_strings[root_cert_idx], EncodingFormat::PEM);
    ASSERT_TRUE(certificates[root_cert_idx].get_certificate_hash_data() == root_cert.get_certificate_hash_data());
    ASSERT_TRUE(equal_certificate_strings(root_cert.get_export_string(), certificate_strings[root_cert_idx]));
}

TEST_F(EvseSecurityTests, verify_directory_bundles) {
    const auto child_cert_str = read_file_to_string(fs::path("certs/client/csms/CSMS_LEAF.pem"));

    ASSERT_EQ(this->evse_security->verify_certificate(child_cert_str, LeafCertificateType::CSMS),
              CertificateValidationResult::Valid);

    // Verifies that directory bundles properly function when verifying a certificate
    this->evse_security->ca_bundle_path_map[CaCertificateType::CSMS] = fs::path("certs/ca/v2g/");
    this->evse_security->ca_bundle_path_map[CaCertificateType::V2G] = fs::path("certs/ca/v2g/");

    // Verify a leaf
    ASSERT_EQ(this->evse_security->verify_certificate(child_cert_str, LeafCertificateType::CSMS),
              CertificateValidationResult::Valid);
}

TEST_F(EvseSecurityTests, verify_bundle_management) {
    const char* directory_path = "certs/ca/csms/";
    X509CertificateBundle bundle(fs::path(directory_path), EncodingFormat::PEM);
    ASSERT_TRUE(bundle.split().size() == 2);

    std::cout << "Bundle hierarchy: " << std::endl << bundle.get_certificate_hierarchy().to_debug_string();

    // Lowest in hierarchy
    X509Wrapper intermediate_cert = bundle.get_certificate_hierarchy().get_hierarchy().at(0).children.at(0).certificate;

    CertificateHashData hash;
    ASSERT_TRUE(bundle.get_certificate_hierarchy().get_certificate_hash(intermediate_cert, hash));
    bundle.delete_certificate(hash, true, false);

    // Sync deleted
    bundle.sync_to_certificate_store();

    std::cout << "Deleted intermediate: " << std::endl << bundle.get_certificate_hierarchy().to_debug_string();

    int items = 0;
    for (const auto& entry : fs::recursive_directory_iterator(directory_path)) {
        if (X509CertificateBundle::is_certificate_file(entry)) {
            items++;
        }
    }
    ASSERT_TRUE(items == 1);
}

TEST_F(EvseSecurityTests, verify_certificate_counts) {
    // This contains the 'real' fs certifs, we have the leaf chain + the leaf in a seaparate folder
    ASSERT_EQ(this->evse_security->get_count_of_installed_certificates({CertificateType::V2GCertificateChain}), 4);
    // We have 3 certs in the root bundle
    ASSERT_EQ(this->evse_security->get_count_of_installed_certificates({CertificateType::V2GRootCertificate}), 3);
    // MF is using the same V2G bundle in our case
    ASSERT_EQ(this->evse_security->get_count_of_installed_certificates({CertificateType::MFRootCertificate}), 3);
    // None were defined
    ASSERT_EQ(this->evse_security->get_count_of_installed_certificates({CertificateType::MORootCertificate}), 3);
}
TEST_F(EvseSecurityTestsMulti, verify_multi_root_leaf_retrieval) {
    auto result =
        this->evse_security->get_all_valid_certificates_info(LeafCertificateType::CSMS, EncodingFormat::PEM, false);

    ASSERT_EQ(result.status, GetCertificateInfoStatus::Accepted);

    // We have 2 leafs
    ASSERT_EQ(result.info.size(), 2);

    fs::path leaf_csms = fs::path("certs/client/csms/CSMS_LEAF.pem");
    fs::path leaf_grid = fs::path("certs/client/csms/SECC_LEAF_GRIDSYNC.pem");

    // File order is not guaranteed
    ASSERT_TRUE(leaf_csms == result.info[0].certificate_single.value() ||
                leaf_grid == result.info[0].certificate_single.value());
    ASSERT_TRUE(leaf_csms == result.info[1].certificate_single.value() ||
                leaf_grid == result.info[1].certificate_single.value());

    ASSERT_TRUE(result.info[0].certificate_root.has_value());
    ASSERT_TRUE(result.info[1].certificate_root.has_value());

    std::string root_v2g = read_file_to_string("certs/ca/v2g/V2G_ROOT_CA.pem");
    std::string root_grid = read_file_to_string("certs/ca/v2g/V2G_ROOT_GRIDSYNC_CA.pem");

    ASSERT_TRUE(equal_certificate_strings(result.info[0].certificate_root.value(), root_v2g) ||
                equal_certificate_strings(result.info[0].certificate_root.value(), root_grid));
    ASSERT_TRUE(equal_certificate_strings(result.info[1].certificate_root.value(), root_v2g) ||
                equal_certificate_strings(result.info[1].certificate_root.value(), root_grid));
}

TEST_F(EvseSecurityTests, verify_leaf_public_key_algorithm) {
    const auto result =
        this->evse_security->get_leaf_certificate_info(LeafCertificateType::V2G, EncodingFormat::PEM, false);
    ASSERT_EQ(result.status, GetCertificateInfoStatus::Accepted);
    ASSERT_TRUE(result.info.has_value());
    // generate_test_certs.sh creates all keys on prime256v1
    ASSERT_EQ(result.info.value().public_key_algorithm, "prime256v1");
}

TEST_F(EvseSecurityTestsDualAlgorithmLeaf, verify_dual_algorithm_leaf_retrieval) {
    // A prime256v1 (ISO 15118-2) and a secp521r1 (ISO 15118-20) SECC leaf under the SAME V2G root are two
    // leaf types (V2G / V2G20) sharing one store: each type lists its own leaf, both report the shared root
    const std::string root_v2g = read_file_to_string("certs/ca/v2g/V2G_ROOT_CA.pem");

    for (const auto [type, algorithm] : {std::make_pair(LeafCertificateType::V2G, "prime256v1"),
                                         std::make_pair(LeafCertificateType::V2G20, "secp521r1")}) {
        const auto result = this->evse_security->get_all_valid_certificates_info(type, EncodingFormat::PEM, false);
        ASSERT_EQ(result.status, GetCertificateInfoStatus::Accepted);
        ASSERT_EQ(result.info.size(), 1);
        ASSERT_EQ(result.info[0].public_key_algorithm, algorithm);
        ASSERT_TRUE(result.info[0].certificate_root.has_value());
        ASSERT_TRUE(equal_certificate_strings(result.info[0].certificate_root.value(), root_v2g));
    }
}

TEST_F(EvseSecurityTestsDualAlgorithmLeaf, installed_certificates_carry_the_key_algorithm) {
    const auto roots = this->evse_security->get_installed_certificates({CertificateType::V2GRootCertificate});
    ASSERT_EQ(roots.status, GetInstalledCertificatesStatus::Accepted);
    ASSERT_FALSE(roots.certificate_hash_data_chain.empty());
    for (const auto& root : roots.certificate_hash_data_chain) {
        ASSERT_EQ(root.public_key_algorithm, "prime256v1");
    }

    // the leaf chains report the leaf's algorithm: one -2 and one -20 leaf share the V2G root
    const auto chains = this->evse_security->get_installed_certificates({CertificateType::V2GCertificateChain});
    ASSERT_EQ(chains.status, GetInstalledCertificatesStatus::Accepted);
    std::set<std::string> leaf_algorithms;
    for (const auto& chain : chains.certificate_hash_data_chain) {
        leaf_algorithms.insert(chain.public_key_algorithm);
    }
    ASSERT_EQ(leaf_algorithms, (std::set<std::string>{"prime256v1", "secp521r1"}));
}

TEST_F(EvseSecurityTestsDualAlgorithmLeaf, verify_v2g_and_v2g20_are_distinct_leaf_types) {
    // V2G resolves to the ISO 15118-2 profile leaf (prime256v1), V2G20 to the ISO 15118-20 profile leaf
    // (secp521r1), although both live in the same SECC directory under the same root
    const auto v2g =
        this->evse_security->get_leaf_certificate_info(LeafCertificateType::V2G, EncodingFormat::PEM, false);
    ASSERT_EQ(v2g.status, GetCertificateInfoStatus::Accepted);
    ASSERT_TRUE(v2g.info.has_value());
    ASSERT_EQ(v2g.info.value().public_key_algorithm, "prime256v1");

    const auto v2g20 =
        this->evse_security->get_leaf_certificate_info(LeafCertificateType::V2G20, EncodingFormat::PEM, false);
    ASSERT_EQ(v2g20.status, GetCertificateInfoStatus::Accepted);
    ASSERT_TRUE(v2g20.info.has_value());
    ASSERT_EQ(v2g20.info.value().public_key_algorithm, "secp521r1");

    // Per-type listings are disjoint
    const auto all_v2g =
        this->evse_security->get_all_valid_certificates_info(LeafCertificateType::V2G, EncodingFormat::PEM, false);
    ASSERT_EQ(all_v2g.status, GetCertificateInfoStatus::Accepted);
    ASSERT_EQ(all_v2g.info.size(), 1);
    ASSERT_EQ(all_v2g.info[0].public_key_algorithm, "prime256v1");
    const auto all_v2g20 =
        this->evse_security->get_all_valid_certificates_info(LeafCertificateType::V2G20, EncodingFormat::PEM, false);
    ASSERT_EQ(all_v2g20.status, GetCertificateInfoStatus::Accepted);
    ASSERT_EQ(all_v2g20.info.size(), 1);
    ASSERT_EQ(all_v2g20.info[0].public_key_algorithm, "secp521r1");

    // Expiry is tracked per type, both leafs are valid
    ASSERT_GT(this->evse_security->get_leaf_expiry_days_count(LeafCertificateType::V2G), 0);
    ASSERT_GT(this->evse_security->get_leaf_expiry_days_count(LeafCertificateType::V2G20), 0);

    // OCSP request data still covers the whole SECC store: 2 sub-CAs + 2 leafs
    const auto ocsp = this->evse_security->get_v2g_ocsp_request_data();
    ASSERT_EQ(ocsp.ocsp_request_data_list.size(), 4);
}

static std::string csr_subject_entry(X509_REQ* req, int nid) {
    X509_NAME* name = X509_REQ_get_subject_name(req);
    const int index = X509_NAME_get_index_by_NID(name, nid, -1);
    if (index < 0) {
        return {};
    }
    const ASN1_STRING* data = X509_NAME_ENTRY_get_data(X509_NAME_get_entry(name, index));
    return std::string(reinterpret_cast<const char*>(ASN1_STRING_get0_data(data)), ASN1_STRING_length(data));
}

/// Requested keyUsage of a CSR as "critical:" or "non-critical:" plus the set RFC 5280 bit names
static std::string csr_key_usage(X509_REQ* req) {
    static const char* const names[] = {"digitalSignature", "nonRepudiation", "keyEncipherment",
                                        "dataEncipherment", "keyAgreement",   "keyCertSign",
                                        "cRLSign",          "encipherOnly",   "decipherOnly"};
    STACK_OF(X509_EXTENSION)* extensions = X509_REQ_get_extensions(req);
    const int index = X509v3_get_ext_by_NID(extensions, NID_key_usage, -1);
    if (index < 0) {
        sk_X509_EXTENSION_pop_free(extensions, X509_EXTENSION_free);
        return "absent";
    }
    X509_EXTENSION* extension = X509v3_get_ext(extensions, index);
    std::string result = X509_EXTENSION_get_critical(extension) == 1 ? "critical:" : "non-critical:";
    auto* bits = static_cast<ASN1_BIT_STRING*>(X509V3_EXT_d2i(extension));
    for (int bit = 0; bit < 9; bit++) {
        if (ASN1_BIT_STRING_get_bit(bits, bit) == 1) {
            result += std::string(result.back() == ':' ? "" : ",") + names[bit];
        }
    }
    ASN1_BIT_STRING_free(bits);
    sk_X509_EXTENSION_pop_free(extensions, X509_EXTENSION_free);
    return result;
}

TEST_F(EvseSecurityTests, verify_secc_csr_profiles) {
    // ISO 15118-20 mandates secp521r1 (or Ed448) for the SECC TLS leaf, so a V2G20 CSR carries a P-521 key
    const auto csr =
        this->evse_security->generate_certificate_signing_request(LeafCertificateType::V2G20, "DE", "Pionix", "SECC20");
    ASSERT_EQ(csr.status, GetCertificateSignRequestStatus::Accepted);
    ASSERT_TRUE(csr.csr.has_value());

    BIO* bio = BIO_new_mem_buf(csr.csr.value().data(), static_cast<int>(csr.csr.value().size()));
    ASSERT_NE(bio, nullptr);
    X509_REQ* req = PEM_read_bio_X509_REQ(bio, nullptr, nullptr, nullptr);
    BIO_free(bio);
    ASSERT_NE(req, nullptr);
    EVP_PKEY* pkey = X509_REQ_get0_pubkey(req);
    ASSERT_NE(pkey, nullptr);
    std::array<char, 64> group{};
    std::size_t group_len = 0;
    ASSERT_EQ(EVP_PKEY_get_group_name(pkey, group.data(), group.size(), &group_len), 1);
    ASSERT_EQ(std::string(group.data(), group_len), "secp521r1");
    // and is signed with SHA-512 as ISO 15118-20 pairs with P-521
    ASSERT_EQ(X509_REQ_get_signature_nid(req), NID_ecdsa_with_SHA512);
    // subject per ISO 15118-20 Table B.5: CN = SECCID, DC = "CSO"
    ASSERT_EQ(csr_subject_entry(req, NID_commonName), "SECC20");
    ASSERT_EQ(csr_subject_entry(req, NID_domainComponent), "CSO");
    ASSERT_EQ(csr_key_usage(req), "critical:digitalSignature,keyAgreement");
    X509_REQ_free(req);

    // The managed key sits in the SECC key directory, next to the -2 keys, under its own prefix
    ASSERT_EQ(this->evse_security->managed_csr.size(), 1);
    const auto key_path = this->evse_security->managed_csr.begin()->first;
    ASSERT_TRUE(fs::exists(key_path));
    ASSERT_EQ(fs::status(key_path).permissions(), fs::perms::owner_read | fs::perms::owner_write);
    ASSERT_NE(key_path.filename().string().find("SECC_LEAF_20_"), std::string::npos);

    // The plain -2 CSR still yields prime256v1
    const auto csr2 =
        this->evse_security->generate_certificate_signing_request(LeafCertificateType::V2G, "DE", "Pionix", "SECC");
    ASSERT_EQ(csr2.status, GetCertificateSignRequestStatus::Accepted);
    bio = BIO_new_mem_buf(csr2.csr.value().data(), static_cast<int>(csr2.csr.value().size()));
    req = PEM_read_bio_X509_REQ(bio, nullptr, nullptr, nullptr);
    BIO_free(bio);
    ASSERT_NE(req, nullptr);
    ASSERT_EQ(EVP_PKEY_get_group_name(X509_REQ_get0_pubkey(req), group.data(), group.size(), &group_len), 1);
    ASSERT_EQ(std::string(group.data(), group_len), "prime256v1");
    // subject per ISO 15118-2 Table F.2: DC = "CPO"
    ASSERT_EQ(csr_subject_entry(req, NID_commonName), "SECC");
    ASSERT_EQ(csr_subject_entry(req, NID_domainComponent), "CPO");
    ASSERT_EQ(csr_key_usage(req), "critical:digitalSignature");
    X509_REQ_free(req);
}

TEST_F(EvseSecurityTestsMultiLeaf, verify_multi_leaf_retrieval) {
    std::vector<CertificateType> certificate_types;
    certificate_types.push_back(CertificateType::V2GCertificateChain);

    const auto r = this->evse_security->get_installed_certificates(certificate_types);

    ASSERT_EQ(r.status, GetInstalledCertificatesStatus::Accepted);
    ASSERT_EQ(r.certificate_hash_data_chain.size(), 2);

    // Order is not guaranteed — both chains have identical validity periods
    auto& chain0 = r.certificate_hash_data_chain[0];
    auto& chain1 = r.certificate_hash_data_chain[1];

    std::string name0 = chain0.certificate_hash_data.debug_common_name;
    std::string name1 = chain1.certificate_hash_data.debug_common_name;

    ASSERT_TRUE((name0 == "SECCCert" && name1 == "SECCGridSyncCert") ||
                (name0 == "SECCGridSyncCert" && name1 == "SECCCert"));

    // Both chains should have 2 child certificates (SubCA2, SubCA1)
    ASSERT_EQ(chain0.child_certificate_hash_data.size(), 2);
    ASSERT_EQ(chain1.child_certificate_hash_data.size(), 2);

    // Verify child ordering for both chains
    ASSERT_EQ(chain0.child_certificate_hash_data[0].debug_common_name, std::string("CPOSubCA2"));
    ASSERT_EQ(chain0.child_certificate_hash_data[1].debug_common_name, std::string("CPOSubCA1"));
    ASSERT_EQ(chain1.child_certificate_hash_data[0].debug_common_name, std::string("CPOSubCA2"));
    ASSERT_EQ(chain1.child_certificate_hash_data[1].debug_common_name, std::string("CPOSubCA1"));
}

TEST_F(EvseSecurityTests, verify_normal_keygen) {
    KeyGenerationInfo info;
    KeyHandle_ptr key;

    info.key_type = CryptoKeyType::RSA_3072;
    info.generate_on_custom = false;

    info.public_key_file = fs::path("key/nrm_pubkey.key");
    info.private_key_file = fs::path("key/nrm_privkey.key");

    bool gen = CryptoSupplier::generate_key(info, key);
    ASSERT_TRUE(gen);
}

TEST_F(EvseSecurityTests, private_key_file_is_owner_only) {
    const fs::path private_key_file("key/perm_privkey.key");
    // a key file left world-readable by an earlier run is tightened on rewrite
    ASSERT_TRUE(filesystem_utils::write_to_file(private_key_file, "stale", std::ios::trunc));
    fs::permissions(private_key_file, fs::perms::all, fs::perm_options::replace);

    KeyGenerationInfo info;
    KeyHandle_ptr key;
    info.key_type = CryptoKeyType::EC_prime256v1;
    info.generate_on_custom = false;
    info.private_key_file = private_key_file;

    ASSERT_TRUE(CryptoSupplier::generate_key(info, key));
    ASSERT_EQ(fs::status(private_key_file).permissions(), fs::perms::owner_read | fs::perms::owner_write);
    ASSERT_NE(read_file_to_string(private_key_file).find("PRIVATE KEY"), std::string::npos);
}

TEST_F(EvseSecurityTests, private_key_file_does_not_follow_symlink) {
    const fs::path target("key/symlink_target.txt");
    const fs::path private_key_file("key/symlink_privkey.key");
    fs::remove(private_key_file);
    ASSERT_TRUE(filesystem_utils::write_to_file(target, "untouched", std::ios::trunc));
    fs::create_symlink(fs::absolute(target), private_key_file);

    KeyGenerationInfo info;
    KeyHandle_ptr key;
    info.key_type = CryptoKeyType::EC_prime256v1;
    info.generate_on_custom = false;
    info.private_key_file = private_key_file;

    ASSERT_FALSE(CryptoSupplier::generate_key(info, key));
    ASSERT_EQ(read_file_to_string(target), "untouched");
    fs::remove(private_key_file);
    fs::remove(target);
}

TEST_F(EvseSecurityTests, leaf_key_directories_are_owner_only) {
    ASSERT_EQ(fs::status("certs/client/csms/").permissions(), fs::perms::owner_all);
    ASSERT_EQ(fs::status("certs/client/cso/").permissions(), fs::perms::owner_all);
}

TEST_F(EvseSecurityTests, verify_keygen_csr) {
    KeyGenerationInfo info;
    KeyHandle_ptr key;

    info.key_type = CryptoKeyType::EC_prime256v1;
    info.generate_on_custom = false;

    info.public_key_file = fs::path("key/pubkey.key");
    info.private_key_file = fs::path("key/privkey.key");

    bool gen = CryptoSupplier::generate_key(info, key);
    ASSERT_TRUE(gen);

    CertificateSigningRequestInfo csr_info;
    csr_info.n_version = 0;
    csr_info.commonName = "pionix_01";
    csr_info.organization = "PionixDE";
    csr_info.country = "DE";

    info.public_key_file = fs::path("key/csr_pubkey.tkey");
    info.private_key_file = fs::path("key/csr_privkey.tkey");
    info.key_type = CryptoKeyType::RSA_2048;

    csr_info.key_info = info;

    std::string csr;

    auto csr_gen = CryptoSupplier::x509_generate_csr(csr_info, csr);
    ASSERT_EQ(csr_gen, CertificateSignRequestResult::Valid);

    std::cout << "Csr: " << std::endl << csr << std::endl;
}

/// \brief get_certificate_hash_data() throws exception if called with no issuer and a non-self-signed cert
TEST_F(EvseSecurityTests, get_certificate_hash_data_non_self_signed_requires_issuer) {
    const auto non_self_signed_cert_str =
        read_file_to_string(std::filesystem::path("certs/to_be_installed/INSTALL_TEST_ROOT_CA3_SUBCA2.pem"));
    const X509Wrapper non_self_signed_cert(non_self_signed_cert_str, EncodingFormat::PEM);
    ASSERT_THROW(non_self_signed_cert.get_certificate_hash_data(), std::logic_error);
}

/// \brief get_certificate_hash_data() throws exception if called with the wrong issuer
TEST_F(EvseSecurityTests, get_certificate_hash_data_wrong_issuer) {
    const auto child_cert_str =
        read_file_to_string(std::filesystem::path("certs/to_be_installed/INSTALL_TEST_ROOT_CA3_SUBCA2.pem"));
    const X509Wrapper child_cert(child_cert_str, EncodingFormat::PEM);

    const auto wrong_parent_cert_str =
        read_file_to_string(std::filesystem::path("certs/to_be_installed/INSTALL_TEST_ROOT_CA3.pem"));
    const X509Wrapper wrong_parent_cert(wrong_parent_cert_str, EncodingFormat::PEM);

    ASSERT_THROW(child_cert.get_certificate_hash_data(wrong_parent_cert), std::logic_error);
}

/// \brief test verifyChargepointCertificate with valid cert
TEST_F(EvseSecurityTests, verify_chargepoint_cert_01) {
    const auto client_certificate = read_file_to_string(fs::path("certs/client/csms/CSMS_LEAF.pem"));
    std::cout << client_certificate << std::endl;
    const auto result = this->evse_security->update_leaf_certificate(client_certificate, LeafCertificateType::CSMS);
    ASSERT_TRUE(result == InstallCertificateResult::Accepted);
}

/// \brief test verifyChargepointCertificate with invalid cert
TEST_F(EvseSecurityTests, verify_chargepoint_cert_02) {
    const auto result = this->evse_security->update_leaf_certificate("InvalidCertificate", LeafCertificateType::CSMS);
    ASSERT_TRUE(result == InstallCertificateResult::InvalidFormat);
}

/// \brief test verifyV2GChargingStationCertificate with valid cert
TEST_F(EvseSecurityTests, verify_v2g_cert_01) {
    const auto client_certificate = read_file_to_string(fs::path("certs/client/cso/SECC_LEAF.pem"));
    const auto result = this->evse_security->update_leaf_certificate(client_certificate, LeafCertificateType::V2G);
    ASSERT_TRUE(result == InstallCertificateResult::Accepted);
}

/// \brief test verifyV2GChargingStationCertificate with invalid cert
TEST_F(EvseSecurityTests, verify_v2g_cert_02) {
    const auto invalid_certificate = read_file_to_string(fs::path("certs/client/invalid/INVALID_CSMS.pem"));
    const auto result = this->evse_security->update_leaf_certificate(invalid_certificate, LeafCertificateType::V2G);
    ASSERT_TRUE(result != InstallCertificateResult::Accepted);
}

TEST_F(EvseSecurityTests, retrieve_root_ca) {
    std::string path = "certs/ca/v2g/V2G_CA_BUNDLE.pem";
    std::string retrieved_path = this->evse_security->get_verify_file(CaCertificateType::V2G);

    ASSERT_EQ(path, retrieved_path);
}

TEST_F(EvseSecurityTests, retrieve_root_location) {
    std::string file_path = "certs/ca/v2g/V2G_CA_BUNDLE.pem";
    std::string retrieved_file_location = this->evse_security->get_verify_location(CaCertificateType::V2G);

    ASSERT_EQ(file_path, retrieved_file_location);
}

TEST_F(EvseSecurityTests, install_root_ca_01) {
    const auto v2g_root_ca = read_file_to_string(fs::path("certs/ca/v2g/V2G_ROOT_CA_NEW.pem"));
    const auto result = this->evse_security->install_ca_certificate(v2g_root_ca, CaCertificateType::V2G);
    ASSERT_TRUE(result == InstallCertificateResult::Accepted);

    std::string path = "certs/ca/v2g/V2G_CA_BUNDLE.pem";
    ASSERT_EQ(this->evse_security->get_verify_file(CaCertificateType::V2G), path);

    const auto read_v2g_root_ca = read_file_to_string(path);
    X509CertificateBundle root_bundle(read_v2g_root_ca, EncodingFormat::PEM);
    X509Wrapper new_root(v2g_root_ca, EncodingFormat::PEM);

    // Assert it was really installed
    ASSERT_TRUE(root_bundle.contains_certificate(new_root));
}

TEST_F(EvseSecurityTests, install_root_ca_02) {
    const auto invalid_csms_ca = "-----BEGIN CERTIFICATE-----InvalidCertificate-----END CERTIFICATE-----";
    const auto result = this->evse_security->install_ca_certificate(invalid_csms_ca, CaCertificateType::CSMS);
    ASSERT_EQ(result, InstallCertificateResult::InvalidFormat);
}

/// \brief test install two new root certificates
TEST_F(EvseSecurityTests, install_root_ca_03) {
    const auto pre_installed_certificates =
        this->evse_security->get_installed_certificates({CertificateType::CSMSRootCertificate});

    const auto new_root_ca_1 =
        read_file_to_string(std::filesystem::path("certs/to_be_installed/INSTALL_TEST_ROOT_CA1.pem"));
    const auto result = this->evse_security->install_ca_certificate(new_root_ca_1, CaCertificateType::CSMS);
    ASSERT_TRUE(result == InstallCertificateResult::Accepted);

    const auto new_root_ca_2 =
        read_file_to_string(std::filesystem::path("certs/to_be_installed/INSTALL_TEST_ROOT_CA2.pem"));
    const auto result2 = this->evse_security->install_ca_certificate(new_root_ca_2, CaCertificateType::CSMS);
    ASSERT_TRUE(result2 == InstallCertificateResult::Accepted);

    const auto post_installed_certificates =
        this->evse_security->get_installed_certificates({CertificateType::CSMSRootCertificate});

    ASSERT_EQ(post_installed_certificates.certificate_hash_data_chain.size(),
              pre_installed_certificates.certificate_hash_data_chain.size() + 2);
    for (auto& old_cert : pre_installed_certificates.certificate_hash_data_chain) {
        ASSERT_NE(
            std::find_if(post_installed_certificates.certificate_hash_data_chain.begin(),
                         post_installed_certificates.certificate_hash_data_chain.end(),
                         [&](auto value) { return value.certificate_hash_data == old_cert.certificate_hash_data; }),
            post_installed_certificates.certificate_hash_data_chain.end());
    }
    ASSERT_NE(std::find_if(post_installed_certificates.certificate_hash_data_chain.begin(),
                           post_installed_certificates.certificate_hash_data_chain.end(),
                           [&](auto value) {
                               return X509Wrapper(new_root_ca_1, EncodingFormat::PEM).get_certificate_hash_data() ==
                                      value.certificate_hash_data;
                           }),
              post_installed_certificates.certificate_hash_data_chain.end());
    ASSERT_NE(std::find_if(post_installed_certificates.certificate_hash_data_chain.begin(),
                           post_installed_certificates.certificate_hash_data_chain.end(),
                           [&](auto value) {
                               return X509Wrapper(new_root_ca_2, EncodingFormat::PEM).get_certificate_hash_data() ==
                                      value.certificate_hash_data;
                           }),
              post_installed_certificates.certificate_hash_data_chain.end());
}

/// \brief test install new root certificates + two child certificates
TEST_F(EvseSecurityTests, install_root_ca_04) {
    const auto pre_installed_certificates =
        this->evse_security->get_installed_certificates({CertificateType::CSMSRootCertificate});

    const auto new_root_ca_1 =
        read_file_to_string(std::filesystem::path("certs/to_be_installed/INSTALL_TEST_ROOT_CA3.pem"));
    const auto result = this->evse_security->install_ca_certificate(new_root_ca_1, CaCertificateType::CSMS);
    ASSERT_TRUE(result == InstallCertificateResult::Accepted);

    const auto new_root_sub_ca_1 =
        read_file_to_string(std::filesystem::path("certs/to_be_installed/INSTALL_TEST_ROOT_CA3_SUBCA1.pem"));
    const auto result2 = this->evse_security->install_ca_certificate(new_root_sub_ca_1, CaCertificateType::CSMS);
    ASSERT_TRUE(result2 == InstallCertificateResult::Accepted);

    const auto new_root_sub_ca_2 =
        read_file_to_string(std::filesystem::path("certs/to_be_installed/INSTALL_TEST_ROOT_CA3_SUBCA2.pem"));
    const auto result3 = this->evse_security->install_ca_certificate(new_root_sub_ca_2, CaCertificateType::CSMS);
    ASSERT_TRUE(result3 == InstallCertificateResult::Accepted);

    const auto post_installed_certificates =
        this->evse_security->get_installed_certificates({CertificateType::CSMSRootCertificate});
    ASSERT_EQ(post_installed_certificates.certificate_hash_data_chain.size(),
              pre_installed_certificates.certificate_hash_data_chain.size() + 1);

    const auto root_x509 = X509Wrapper(new_root_ca_1, EncodingFormat::PEM);
    const auto subca1_x509 = X509Wrapper(new_root_sub_ca_1, EncodingFormat::PEM);
    const auto subca2_x509 = X509Wrapper(new_root_sub_ca_2, EncodingFormat::PEM);
    const auto root_hash_data = root_x509.get_certificate_hash_data();
    const auto subca1_hash_data = subca1_x509.get_certificate_hash_data(root_x509);
    const auto subca2_hash_data = subca2_x509.get_certificate_hash_data(subca1_x509);
    auto result_hash_chain = std::find_if(post_installed_certificates.certificate_hash_data_chain.begin(),
                                          post_installed_certificates.certificate_hash_data_chain.end(),
                                          [&](auto chain) { return chain.certificate_hash_data == root_hash_data; });
    ASSERT_NE(result_hash_chain, post_installed_certificates.certificate_hash_data_chain.end());
    ASSERT_EQ(result_hash_chain->certificate_hash_data, root_hash_data);
    ASSERT_EQ(result_hash_chain->child_certificate_hash_data.size(), 2);
    ASSERT_EQ(result_hash_chain->child_certificate_hash_data[0], subca1_hash_data);
    ASSERT_EQ(result_hash_chain->child_certificate_hash_data[1], subca2_hash_data);
}

/// \brief test install expired certificate must be rejected
TEST_F(EvseSecurityTests, install_root_ca_05) {
    const auto expired_cert = std::string("-----BEGIN CERTIFICATE-----\n") +
                              "MIICsjCCAZqgAwIBAgICMDkwDQYJKoZIhvcNAQELBQAwHDEaMBgGA1UEAwwRT0NU\n" +
                              "VEV4cGlyZWRSb290Q0EwHhcNMjAwMTAxMDAwMDAwWhcNMjEwMTAxMDAwMDAwWjAc\n" +
                              "MRowGAYDVQQDDBFPQ1RURXhwaXJlZFJvb3RDQTCCASIwDQYJKoZIhvcNAQEBBQAD\n" +
                              "ggEPADCCAQoCggEBALA3xfKUgMaFfRHabFy27PhWvaeVDL6yd4qv4w4pe0NMJ0pE\n" +
                              "gr9ynzvXleVlOHF09rabgH99bW/ohLx3l7OliOjMk82e/77oGf0O8ZxViFrppA+z\n" +
                              "6WVhvRn7opso8KkrTCNUYyuzTH9u/n3EU9uFfueu+ifzD2qke7YJqTz7GY7aEqSb\n" +
                              "x7+3GDKhZV8lOw68T+WKkJxfuuafzczewHhu623ztc0bo5fTr3FSqWkuJXhB4Zg/\n" +
                              "GBMt1hS+O4IZeho8Ik9uu5zW39HQQNcJKN6dYDTIZdtQ8vNp6hYdOaRd05v77Ye0\n" +
                              "ywqqYVyUTgdfmqE5u7YeWUfO9vab3Qxq1IeHVd8CAwEAATANBgkqhkiG9w0BAQsF\n" +
                              "AAOCAQEAfDeemUzKXtqfCfuaGwTKTsj+Ld3A6VRiT/CSx1rh6BNAZZrve8OV2ckr\n" +
                              "2Ia+fol9mEkZPCBNLDzgxs5LLiJIOy4prjSTX4HJS5iqJBO8UJGakqXOAz0qBG1V\n" +
                              "8xWCJLeLGni9vi+dLVVFWpSfzTA/4iomtJPuvoXLdYzMvjLcGFT9RsE9q0oEbGHq\n" +
                              "ezKIzFaOdpCOtAt+FgW1lqqGHef2wNz15iWQLAU1juip+lgowI5YdhVJVPyqJTNz\n" +
                              "RUletvBeY2rFUKFWhj8QRPBwBlEDZqxRJSyIwQCe9t7Nhvbd9eyCFvRm9z3a8FDf\n" +
                              "FRmmZMWQkhBDQt15vxoDyyWn3hdwRA==\n" + "-----END CERTIFICATE-----";

    const auto result = this->evse_security->install_ca_certificate(expired_cert, CaCertificateType::CSMS);
    ASSERT_EQ(result, InstallCertificateResult::Expired);
}

/// \brief test install of a leaf certificate must be rejected, even if its issuer is installed
TEST_F(EvseSecurityTests, install_root_ca_06) {
    const auto bundle_before = read_file_to_string("certs/ca/v2g/V2G_CA_BUNDLE.pem");
    const auto leaf_cert = read_file_to_string(fs::path("certs/client/cso/SECC_LEAF.pem"));

    const auto result = this->evse_security->install_ca_certificate(leaf_cert, CaCertificateType::CSMS);
    ASSERT_EQ(result, InstallCertificateResult::InvalidCertificateChain);
    ASSERT_EQ(bundle_before, read_file_to_string("certs/ca/v2g/V2G_CA_BUNDLE.pem"));
}

/// \brief test install of a sub-CA whose issuer is not installed must be rejected
TEST_F(EvseSecurityTests, install_root_ca_07) {
    const auto bundle_before = read_file_to_string("certs/ca/v2g/V2G_CA_BUNDLE.pem");
    const auto orphan_sub_ca = read_file_to_string(fs::path("certs/to_be_installed/INSTALL_TEST_ROOT_CA3_SUBCA1.pem"));

    const auto result = this->evse_security->install_ca_certificate(orphan_sub_ca, CaCertificateType::CSMS);
    ASSERT_EQ(result, InstallCertificateResult::NoRootCertificateInstalled);
    ASSERT_EQ(bundle_before, read_file_to_string("certs/ca/v2g/V2G_CA_BUNDLE.pem"));
}

TEST_F(EvseSecurityTestsCSMS, delete_csms_provided_certs) {
    auto path = fs::path("csms_certs_temp/client/");

    // Filesystem tests
    ASSERT_TRUE(fs::exists("csms_certs_temp/client/SECC_LEAF_A.pem"));
    ASSERT_TRUE(fs::exists("csms_certs_temp/client/SECC_LEAF_A.key"));
    ASSERT_TRUE(fs::exists("csms_certs_temp/client/SECC_LEAF_B.pem"));
    ASSERT_TRUE(fs::exists("csms_certs_temp/client/SECC_LEAF_B.key"));
    ASSERT_TRUE(fs::exists("csms_certs_temp/client/CPO_CERT_SECC_LEAF_CHAIN_A.pem"));
    ASSERT_TRUE(fs::exists("csms_certs_temp/client/CPO_CERT_SECC_LEAF_CHAIN_B.pem"));
    ASSERT_TRUE(fs::exists("csms_certs_temp/client/ocsp/SECC_LEAF_ocsp.der"));
    ASSERT_TRUE(fs::exists("csms_certs_temp/client/ocsp/SECC_LEAF_ocsp.hash"));

    auto cached_secc_leaf1 = read_file_to_string("csms_certs_temp/client/SECC_LEAF_A.pem");
    auto cached_secc_leaf2 = read_file_to_string("csms_certs_temp/client/SECC_LEAF_A.key");
    auto cached_secc_chain = read_file_to_string("csms_certs_temp/client/CPO_CERT_SECC_LEAF_CHAIN_A.pem");

    // SECC_LEAF_B
    CertificateHashData certificate_hash_data;
    certificate_hash_data.hash_algorithm = HashAlgorithm::SHA256;
    certificate_hash_data.issuer_name_hash = "82addb4b47026c702b9ed9d482c6e3570bbae9c49b963ec18b0a3523dfb47fe3";
    certificate_hash_data.issuer_key_hash = "e9d2a6d245233edbf5a8319b99087313e16307ca29b388373d951b50e93090aa";
    certificate_hash_data.serial_number = "4ed698d63c724c6a61a0ccc4ff80b383192dfd7a";

    // Code hash tests
    try {
        X509CertificateBundle leaf_bundle(path, EncodingFormat::PEM);
        auto& hierarchy = leaf_bundle.get_certificate_hierarchy();
        std::cout << hierarchy.to_debug_string();

        ASSERT_TRUE(hierarchy.contains_certificate_hash(certificate_hash_data, true));
    } catch (const CertificateLoadException& e) {
        FAIL();
    }

    // Delete
    DeleteResult result = this->evse_security->delete_certificate(certificate_hash_data);
    ASSERT_EQ(result.result, DeleteCertificateResult::Accepted);
    ASSERT_TRUE(result.leaf_certificate_type.has_value());
    ASSERT_EQ(result.leaf_certificate_type.value(), LeafCertificateType::V2G);

    try {
        X509CertificateBundle leaf_bundle(path, EncodingFormat::PEM);
        auto& hierarchy = leaf_bundle.get_certificate_hierarchy();
        std::cout << hierarchy.to_debug_string();

        ASSERT_FALSE(hierarchy.contains_certificate_hash(certificate_hash_data, true));
    } catch (const CertificateLoadException& e) {
        FAIL();
    }

    ASSERT_TRUE(fs::exists("csms_certs_temp/client/SECC_LEAF_A.pem"));
    ASSERT_TRUE(fs::exists("csms_certs_temp/client/SECC_LEAF_A.key"));
    ASSERT_TRUE(fs::exists("csms_certs_temp/client/CPO_CERT_SECC_LEAF_CHAIN_A.pem"));
    ASSERT_FALSE(fs::exists("csms_certs_temp/client/SECC_LEAF_B.pem"));
    ASSERT_FALSE(fs::exists("csms_certs_temp/client/SECC_LEAF_B.key"));
    ASSERT_FALSE(fs::exists("csms_certs_temp/client/CPO_CERT_SECC_LEAF_CHAIN_B.pem"));
    ASSERT_FALSE(fs::exists("csms_certs_temp/client/ocsp/SECC_LEAF_ocsp.der"));
    ASSERT_FALSE(fs::exists("csms_certs_temp/client/ocsp/SECC_LEAF_ocsp.hash"));

    ASSERT_EQ(cached_secc_leaf1, read_file_to_string("csms_certs_temp/client/SECC_LEAF_A.pem"));
    ASSERT_EQ(cached_secc_leaf2, read_file_to_string("csms_certs_temp/client/SECC_LEAF_A.key"));
    ASSERT_EQ(cached_secc_chain, read_file_to_string("csms_certs_temp/client/CPO_CERT_SECC_LEAF_CHAIN_A.pem"));
}

TEST_F(EvseSecurityTestsCSMS, delete_leaf_case_insensitive_hash) {
    // Verify that delete_certificate matches leaf certificate hashes case-insensitively.
    // The stored hashes are lowercase hex; using uppercase hex should still find and
    // delete the leaf certificate. Relates to issue #2027.

    ASSERT_TRUE(fs::exists("csms_certs_temp/client/SECC_LEAF_B.pem"));
    ASSERT_TRUE(fs::exists("csms_certs_temp/client/SECC_LEAF_B.key"));

    // Same hash data as delete_csms_provided_certs but with uppercase hex values
    CertificateHashData certificate_hash_data;
    certificate_hash_data.hash_algorithm = HashAlgorithm::SHA256;
    certificate_hash_data.issuer_name_hash = "82ADDB4B47026C702B9ED9D482C6E3570BBAE9C49B963EC18B0A3523DFB47FE3";
    certificate_hash_data.issuer_key_hash = "E9D2A6D245233EDBF5A8319B99087313E16307CA29B388373D951B50E93090AA";
    certificate_hash_data.serial_number = "4ED698D63C724C6A61A0CCC4FF80B383192DFD7A";

    DeleteResult result = this->evse_security->delete_certificate(certificate_hash_data);
    ASSERT_EQ(result.result, DeleteCertificateResult::Accepted);
    ASSERT_TRUE(result.leaf_certificate_type.has_value());
    ASSERT_EQ(result.leaf_certificate_type.value(), LeafCertificateType::V2G);

    ASSERT_FALSE(fs::exists("csms_certs_temp/client/SECC_LEAF_B.pem"));
    ASSERT_FALSE(fs::exists("csms_certs_temp/client/SECC_LEAF_B.key"));
}

TEST_F(EvseSecurityTests, delete_root_ca_01) {
    std::vector<CertificateType> certificate_types;
    certificate_types.push_back(CertificateType::V2GRootCertificate);
    certificate_types.push_back(CertificateType::MORootCertificate);
    certificate_types.push_back(CertificateType::CSMSRootCertificate);
    certificate_types.push_back(CertificateType::V2GCertificateChain);
    certificate_types.push_back(CertificateType::MFRootCertificate);

    const auto root_certs = this->evse_security->get_installed_certificates(certificate_types);

    CaCertificateType root_type;
    CertificateType deleted_type = root_certs.certificate_hash_data_chain.at(0).certificate_type;

    switch (deleted_type) {
    case CertificateType::V2GRootCertificate:
        root_type = CaCertificateType::V2G;
        break;
    case CertificateType::MORootCertificate:
        root_type = CaCertificateType::MO;
        break;
    case CertificateType::CSMSRootCertificate:
        root_type = CaCertificateType::CSMS;
        break;
    case CertificateType::V2GCertificateChain:
        root_type = CaCertificateType::V2G;
        break;
    case CertificateType::MFRootCertificate:
        root_type = CaCertificateType::MF;
        break;
    }

    ASSERT_TRUE(fs::exists("certs/ca/v2g/V2G_CA_BUNDLE.pem"));
    auto cached_root_bundle = read_file_to_string("certs/ca/v2g/V2G_CA_BUNDLE.pem");
    ASSERT_NE(cached_root_bundle.find("BEGIN CERTIFICATE"), std::string::npos);

    CertificateHashData certificate_hash_data;
    certificate_hash_data.hash_algorithm = HashAlgorithm::SHA256;
    certificate_hash_data.issuer_key_hash =
        root_certs.certificate_hash_data_chain.at(0).certificate_hash_data.issuer_key_hash;
    certificate_hash_data.issuer_name_hash =
        root_certs.certificate_hash_data_chain.at(0).certificate_hash_data.issuer_name_hash;
    certificate_hash_data.serial_number =
        root_certs.certificate_hash_data_chain.at(0).certificate_hash_data.serial_number;

    const auto result = this->evse_security->delete_certificate(certificate_hash_data);

    ASSERT_EQ(result.result, DeleteCertificateResult::Accepted);
    ASSERT_TRUE(result.ca_certificate_type.has_value());
    ASSERT_EQ(result.ca_certificate_type.value(), root_type);

    ASSERT_TRUE(fs::exists("certs/ca/v2g/V2G_CA_BUNDLE.pem"));
    ASSERT_TRUE(read_file_to_string("certs/ca/v2g/V2G_CA_BUNDLE.pem").empty());
}

TEST_F(EvseSecurityTests, delete_root_ca_02) {
    CertificateHashData certificate_hash_data;
    certificate_hash_data.hash_algorithm = HashAlgorithm::SHA256;
    certificate_hash_data.issuer_key_hash = "UnknownKeyHash";
    certificate_hash_data.issuer_name_hash = "7da88c3366c19488ee810c5408f612db98164a34e05a0b15c93914fbed228c0f";
    certificate_hash_data.serial_number = "3046";

    ASSERT_TRUE(fs::exists("certs/ca/v2g/V2G_CA_BUNDLE.pem"));
    auto cached_root_bundle = read_file_to_string("certs/ca/v2g/V2G_CA_BUNDLE.pem");
    ASSERT_NE(cached_root_bundle.find("BEGIN CERTIFICATE"), std::string::npos);

    const auto result = this->evse_security->delete_certificate(certificate_hash_data);

    ASSERT_EQ(result.result, DeleteCertificateResult::NotFound);
    ASSERT_FALSE(result.ca_certificate_type.has_value());
    ASSERT_FALSE(result.leaf_certificate_type.has_value());

    ASSERT_TRUE(fs::exists("certs/ca/v2g/V2G_CA_BUNDLE.pem"));
    ASSERT_EQ(cached_root_bundle, read_file_to_string("certs/ca/v2g/V2G_CA_BUNDLE.pem"));
}

TEST_F(EvseSecurityTests, delete_sub_ca_1) {
    ASSERT_TRUE(fs::exists("certs/ca/v2g/V2G_CA_BUNDLE.pem"));
    std::string root_bundle_content;

    const auto new_root_ca_1 =
        read_file_to_string(std::filesystem::path("certs/to_be_installed/INSTALL_TEST_ROOT_CA3.pem"));

    root_bundle_content = read_file_to_string("certs/ca/v2g/V2G_CA_BUNDLE.pem");
    const auto result = this->evse_security->install_ca_certificate(new_root_ca_1, CaCertificateType::CSMS);
    ASSERT_TRUE(result == InstallCertificateResult::Accepted);

    // Filesystem tests
    ASSERT_NE(root_bundle_content, read_file_to_string("certs/ca/v2g/V2G_CA_BUNDLE.pem"));
    root_bundle_content = read_file_to_string("certs/ca/v2g/V2G_CA_BUNDLE.pem");
    ASSERT_NE(root_bundle_content.find(new_root_ca_1), std::string::npos);

    const auto new_root_sub_ca_1 =
        read_file_to_string(std::filesystem::path("certs/to_be_installed/INSTALL_TEST_ROOT_CA3_SUBCA1.pem"));

    root_bundle_content = read_file_to_string("certs/ca/v2g/V2G_CA_BUNDLE.pem");
    const auto result2 = this->evse_security->install_ca_certificate(new_root_sub_ca_1, CaCertificateType::CSMS);
    ASSERT_TRUE(result2 == InstallCertificateResult::Accepted);

    // Filesystem tests
    ASSERT_NE(root_bundle_content, read_file_to_string("certs/ca/v2g/V2G_CA_BUNDLE.pem"));
    root_bundle_content = read_file_to_string("certs/ca/v2g/V2G_CA_BUNDLE.pem");
    ASSERT_NE(root_bundle_content.find(new_root_sub_ca_1), std::string::npos);

    const auto new_root_sub_ca_2 =
        read_file_to_string(std::filesystem::path("certs/to_be_installed/INSTALL_TEST_ROOT_CA3_SUBCA2.pem"));

    root_bundle_content = read_file_to_string("certs/ca/v2g/V2G_CA_BUNDLE.pem");
    const auto result3 = this->evse_security->install_ca_certificate(new_root_sub_ca_2, CaCertificateType::CSMS);
    ASSERT_TRUE(result3 == InstallCertificateResult::Accepted);

    // Filesystem tests
    ASSERT_NE(root_bundle_content, read_file_to_string("certs/ca/v2g/V2G_CA_BUNDLE.pem"));
    root_bundle_content = read_file_to_string("certs/ca/v2g/V2G_CA_BUNDLE.pem");
    ASSERT_NE(root_bundle_content.find(new_root_sub_ca_2), std::string::npos);

    const auto root_x509 = X509Wrapper(new_root_ca_1, EncodingFormat::PEM);
    const auto subca1_x509 = X509Wrapper(new_root_sub_ca_1, EncodingFormat::PEM);
    const auto subca1_hash_data = subca1_x509.get_certificate_hash_data(root_x509);

    const auto delete_result = this->evse_security->delete_certificate(subca1_hash_data);
    ASSERT_EQ(delete_result.result, DeleteCertificateResult::Accepted);
    ASSERT_TRUE(delete_result.ca_certificate_type.has_value());
    ASSERT_EQ(delete_result.ca_certificate_type.value(), CaCertificateType::V2G);

    // Filesystem tests
    root_bundle_content = read_file_to_string("certs/ca/v2g/V2G_CA_BUNDLE.pem");
    ASSERT_EQ(root_bundle_content.find(new_root_sub_ca_1), std::string::npos);

    std::vector<CertificateType> certificate_types;
    certificate_types.push_back(CertificateType::V2GRootCertificate);
    certificate_types.push_back(CertificateType::MORootCertificate);
    certificate_types.push_back(CertificateType::CSMSRootCertificate);
    certificate_types.push_back(CertificateType::V2GCertificateChain);
    certificate_types.push_back(CertificateType::MFRootCertificate);
    const auto certs_after_delete =
        this->evse_security->get_installed_certificates(certificate_types).certificate_hash_data_chain;
    ASSERT_EQ(std::find_if(certs_after_delete.begin(), certs_after_delete.end(),
                           [&](auto value) {
                               return value.certificate_hash_data == subca1_hash_data ||
                                      (std::find_if(value.child_certificate_hash_data.begin(),
                                                    value.child_certificate_hash_data.end(), [&](auto child_value) {
                                                        return child_value == subca1_hash_data;
                                                    }) != value.child_certificate_hash_data.end());
                           }),
              certs_after_delete.end());
}

TEST_F(EvseSecurityTests, delete_sub_ca_2) {
    const auto new_root_ca_1 =
        read_file_to_string(std::filesystem::path("certs/to_be_installed/INSTALL_TEST_ROOT_CA3.pem"));
    const auto result = this->evse_security->install_ca_certificate(new_root_ca_1, CaCertificateType::CSMS);
    ASSERT_TRUE(result == InstallCertificateResult::Accepted);

    const auto new_root_sub_ca_1 =
        read_file_to_string(std::filesystem::path("certs/to_be_installed/INSTALL_TEST_ROOT_CA3_SUBCA1.pem"));
    const auto result2 = this->evse_security->install_ca_certificate(new_root_sub_ca_1, CaCertificateType::CSMS);
    ASSERT_TRUE(result2 == InstallCertificateResult::Accepted);

    const auto new_root_sub_ca_2 =
        read_file_to_string(std::filesystem::path("certs/to_be_installed/INSTALL_TEST_ROOT_CA3_SUBCA2.pem"));
    const auto result3 = this->evse_security->install_ca_certificate(new_root_sub_ca_2, CaCertificateType::CSMS);
    ASSERT_TRUE(result3 == InstallCertificateResult::Accepted);

    const auto root_x509 = X509Wrapper(new_root_ca_1, EncodingFormat::PEM);
    const auto subca1_x509 = X509Wrapper(new_root_sub_ca_1, EncodingFormat::PEM);
    const auto subca2_x509 = X509Wrapper(new_root_sub_ca_2, EncodingFormat::PEM);
    const auto subca2_hash_data = subca2_x509.get_certificate_hash_data(subca1_x509);

    auto root_bundle_content = read_file_to_string("certs/ca/v2g/V2G_CA_BUNDLE.pem");
    const auto delete_result = this->evse_security->delete_certificate(subca2_hash_data);
    ASSERT_EQ(delete_result.result, DeleteCertificateResult::Accepted);
    ASSERT_TRUE(delete_result.ca_certificate_type.has_value());
    ASSERT_EQ(delete_result.ca_certificate_type.value(), CaCertificateType::V2G);

    // Filesystem tests
    ASSERT_NE(root_bundle_content, read_file_to_string("certs/ca/v2g/V2G_CA_BUNDLE.pem"));
    root_bundle_content = read_file_to_string("certs/ca/v2g/V2G_CA_BUNDLE.pem");
    ASSERT_EQ(root_bundle_content.find(new_root_sub_ca_2), std::string::npos);

    std::vector<CertificateType> certificate_types;
    certificate_types.push_back(CertificateType::V2GRootCertificate);
    certificate_types.push_back(CertificateType::MORootCertificate);
    certificate_types.push_back(CertificateType::CSMSRootCertificate);
    certificate_types.push_back(CertificateType::V2GCertificateChain);
    certificate_types.push_back(CertificateType::MFRootCertificate);
    const auto certs_after_delete =
        this->evse_security->get_installed_certificates(certificate_types).certificate_hash_data_chain;

    ASSERT_EQ(std::find_if(certs_after_delete.begin(), certs_after_delete.end(),
                           [&](auto value) {
                               return value.certificate_hash_data == subca2_hash_data ||
                                      (std::find_if(value.child_certificate_hash_data.begin(),
                                                    value.child_certificate_hash_data.end(), [&](auto child_value) {
                                                        return child_value == subca2_hash_data;
                                                    }) != value.child_certificate_hash_data.end());
                           }),
              certs_after_delete.end());
}
TEST_F(EvseSecurityTests, get_installed_certificates_chain_order) {
    std::vector<CertificateType> certificate_types;
    certificate_types.push_back(CertificateType::V2GCertificateChain);

    const auto r = this->evse_security->get_installed_certificates(certificate_types);

    ASSERT_EQ(r.status, GetInstalledCertificatesStatus::Accepted);
    ASSERT_EQ(r.certificate_hash_data_chain.size(), 1);

    auto& v2g_chain = r.certificate_hash_data_chain.front();

    // Assert the order with the SECCLeaf first
    ASSERT_EQ(v2g_chain.certificate_hash_data.debug_common_name, std::string("SECCCert"));
    ASSERT_EQ(v2g_chain.child_certificate_hash_data.size(), 2);
    ASSERT_EQ(v2g_chain.child_certificate_hash_data[0].debug_common_name, std::string("CPOSubCA2"));
    ASSERT_EQ(v2g_chain.child_certificate_hash_data[1].debug_common_name, std::string("CPOSubCA1"));
}
TEST_F(EvseSecurityTests, get_installed_certificates_and_delete_secc_leaf) {
    std::vector<CertificateType> certificate_types;
    certificate_types.push_back(CertificateType::V2GRootCertificate);
    certificate_types.push_back(CertificateType::MORootCertificate);
    certificate_types.push_back(CertificateType::CSMSRootCertificate);
    certificate_types.push_back(CertificateType::V2GCertificateChain);
    certificate_types.push_back(CertificateType::MFRootCertificate);

    const auto r = this->evse_security->get_installed_certificates(certificate_types);

    ASSERT_EQ(r.status, GetInstalledCertificatesStatus::Accepted);
    ASSERT_EQ(r.certificate_hash_data_chain.size(), 5);
    bool found_v2g_chain = false;

    CertificateHashData secc_leaf_data;

    for (const auto& certificate_hash_data_chain : r.certificate_hash_data_chain) {
        if (certificate_hash_data_chain.certificate_type == CertificateType::V2GCertificateChain) {
            found_v2g_chain = true;
            secc_leaf_data = certificate_hash_data_chain.certificate_hash_data;
            ASSERT_EQ(2, certificate_hash_data_chain.child_certificate_hash_data.size());
        }
    }
    ASSERT_TRUE(found_v2g_chain);

    // Do not allow the SECC delete since it's the ChargingStationCertificate
    auto delete_response = this->evse_security->delete_certificate(secc_leaf_data);
    ASSERT_EQ(delete_response.result, DeleteCertificateResult::Failed);
}

TEST_F(EvseSecurityTests, leaf_cert_starts_in_future_accepted) {
    const auto v2g_keypair_before =
        this->evse_security->get_leaf_certificate_info(LeafCertificateType::V2G, EncodingFormat::PEM);

    const auto new_root_ca = read_file_to_string(std::filesystem::path("future_leaf/V2G_ROOT_CA.pem"));
    const auto result_ca = this->evse_security->install_ca_certificate(new_root_ca, CaCertificateType::V2G);
    ASSERT_TRUE(result_ca == InstallCertificateResult::Accepted);

    std::filesystem::copy("future_leaf/SECC_LEAF_FUTURE.key", "certs/client/cso/SECC_LEAF_FUTURE.key");

    const auto client_certificate = read_file_to_string(fs::path("future_leaf/SECC_LEAF_FUTURE.pem"));
    std::cout << client_certificate << std::endl;
    const auto result_client =
        this->evse_security->update_leaf_certificate(client_certificate, LeafCertificateType::V2G);
    ASSERT_TRUE(result_client == InstallCertificateResult::Accepted);

    // Check: The certificate is installed, but it isn't actually used
    const auto v2g_keypair_after =
        this->evse_security->get_leaf_certificate_info(LeafCertificateType::V2G, EncodingFormat::PEM);
    ASSERT_EQ(v2g_keypair_after.info.value().certificate, v2g_keypair_before.info.value().certificate);
    ASSERT_EQ(v2g_keypair_after.info.value().key, v2g_keypair_before.info.value().key);
    ASSERT_EQ(v2g_keypair_after.info.value().password, v2g_keypair_before.info.value().password);
}


TEST_F(EvseSecurityTests, verify_certificate_rejects_leaf_that_starts_in_future) {
    const auto new_root_ca = read_file_to_string(std::filesystem::path("future_leaf/V2G_ROOT_CA.pem"));
    const auto result_ca = this->evse_security->install_ca_certificate(new_root_ca, CaCertificateType::V2G);
    ASSERT_EQ(result_ca, InstallCertificateResult::Accepted);

    const auto client_certificate = read_file_to_string(fs::path("future_leaf/SECC_LEAF_FUTURE.pem"));
    ASSERT_NE(this->evse_security->verify_certificate(client_certificate, LeafCertificateType::V2G),
              CertificateValidationResult::Valid);
}

TEST_F(EvseSecurityTests, expired_leaf_cert_rejected) {
    const auto new_root_ca = read_file_to_string(std::filesystem::path("expired_leaf/V2G_ROOT_CA.pem"));
    const auto result_ca = this->evse_security->install_ca_certificate(new_root_ca, CaCertificateType::V2G);
    ASSERT_TRUE(result_ca == InstallCertificateResult::Accepted);

    std::filesystem::copy("expired_leaf/SECC_LEAF_EXPIRED.key", "certs/client/cso/SECC_LEAF_EXPIRED.key");

    const auto client_certificate = read_file_to_string(fs::path("expired_leaf/SECC_LEAF_EXPIRED.pem"));
    std::cout << client_certificate << std::endl;
    const auto result_client =
        this->evse_security->update_leaf_certificate(client_certificate, LeafCertificateType::V2G);
    ASSERT_TRUE(result_client == InstallCertificateResult::Expired);
}

TEST_F(EvseSecurityTests, verify_full_filesystem) {
    ASSERT_EQ(evse_security->is_filesystem_full(), false);

    evse_security->max_fs_usage_bytes = 1;
    ASSERT_EQ(evse_security->is_filesystem_full(), true);
}

TEST_F(EvseSecurityTests, verify_full_filesystem_install_reject) {
    evse_security->max_fs_usage_bytes = 1;
    ASSERT_EQ(evse_security->is_filesystem_full(), true);

    // Must have a rejection
    const auto new_root_ca_1 =
        read_file_to_string(std::filesystem::path("certs/to_be_installed/INSTALL_TEST_ROOT_CA1.pem"));
    const auto result = this->evse_security->install_ca_certificate(new_root_ca_1, CaCertificateType::CSMS);
    ASSERT_TRUE(result == InstallCertificateResult::CertificateStoreMaxLengthExceeded);
}
TEST_F(EvseSecurityTestsMultiLeaf, verify_ocsp_request_multi_valid) {
    // Verify the OCSP request when we have multiple possible valid certificates
    OCSPRequestDataList data = this->evse_security->get_v2g_ocsp_request_data();
    ASSERT_EQ(data.ocsp_request_data_list.size(), 4);

    ASSERT_TRUE(data.ocsp_request_data_list[0].certificate_hash_data.has_value());
    ASSERT_TRUE(data.ocsp_request_data_list[1].certificate_hash_data.has_value());
    ASSERT_TRUE(data.ocsp_request_data_list[2].certificate_hash_data.has_value());
    ASSERT_TRUE(data.ocsp_request_data_list[3].certificate_hash_data.has_value());

    ASSERT_TRUE(
        std::find_if(data.ocsp_request_data_list.begin(), data.ocsp_request_data_list.end(), [](const auto& ocsp_data) {
            return ocsp_data.certificate_hash_data.value().debug_common_name == std::string("CPOSubCA2");
        }) != data.ocsp_request_data_list.end());

    ASSERT_TRUE(
        std::find_if(data.ocsp_request_data_list.begin(), data.ocsp_request_data_list.end(), [](const auto& ocsp_data) {
            return ocsp_data.certificate_hash_data.value().debug_common_name == std::string("CPOSubCA1");
        }) != data.ocsp_request_data_list.end());

    ASSERT_TRUE(
        std::find_if(data.ocsp_request_data_list.begin(), data.ocsp_request_data_list.end(), [](const auto& ocsp_data) {
            return ocsp_data.certificate_hash_data.value().debug_common_name == std::string("SECCCert");
        }) != data.ocsp_request_data_list.end());

    ASSERT_TRUE(
        std::find_if(data.ocsp_request_data_list.begin(), data.ocsp_request_data_list.end(), [](const auto& ocsp_data) {
            return ocsp_data.certificate_hash_data.value().debug_common_name == std::string("SECCGridSyncCert");
        }) != data.ocsp_request_data_list.end());
}
TEST_F(EvseSecurityTests, verify_ocsp_request_mo_generate) {
    // Read a leaf, should work since this SECC will be tested against both MO and V2G
    const auto secc_leaf = read_file_to_string("certs/client/cso/SECC_LEAF.pem");
    OCSPRequestDataList data = this->evse_security->get_mo_ocsp_request_data(secc_leaf);

    // Expect 3 chain certifs, since SECC_LEAF has an responder URL
    ASSERT_EQ(data.ocsp_request_data_list.size(), 3);

    // Assert a leaf->sub2->sub1 order
    ASSERT_TRUE(data.ocsp_request_data_list[0].certificate_hash_data.has_value());
    ASSERT_TRUE(data.ocsp_request_data_list[1].certificate_hash_data.has_value());
    ASSERT_TRUE(data.ocsp_request_data_list[2].certificate_hash_data.has_value());

    bool has_intermediate_1 =
        std::find_if(data.ocsp_request_data_list.begin(), data.ocsp_request_data_list.end(), [](const auto& ocsp_data) {
            return ocsp_data.certificate_hash_data.value().debug_common_name == std::string("CPOSubCA1");
        }) != data.ocsp_request_data_list.end();
    ASSERT_TRUE(has_intermediate_1);

    bool has_intermediate_2 =
        std::find_if(data.ocsp_request_data_list.begin(), data.ocsp_request_data_list.end(), [](const auto& ocsp_data) {
            return ocsp_data.certificate_hash_data.value().debug_common_name == std::string("CPOSubCA2");
        }) != data.ocsp_request_data_list.end();
    ASSERT_TRUE(has_intermediate_2);

    bool has_leaf =
        std::find_if(data.ocsp_request_data_list.begin(), data.ocsp_request_data_list.end(), [](const auto& ocsp_data) {
            return ocsp_data.certificate_hash_data.value().debug_common_name == std::string("SECCCert");
        }) != data.ocsp_request_data_list.end();
    ASSERT_TRUE(has_leaf);

    // Read the MO leaf
    const auto mo_leaf = read_file_to_string("certs/client/mo/MO_LEAF.pem");
    data = this->evse_security->get_mo_ocsp_request_data(mo_leaf);

    // Expect 2 chain certifs, since leaf does not have an responder URL
    ASSERT_EQ(data.ocsp_request_data_list.size(), 2);
    ASSERT_TRUE(data.ocsp_request_data_list[0].certificate_hash_data.has_value());
    ASSERT_TRUE(data.ocsp_request_data_list[1].certificate_hash_data.has_value());

    has_intermediate_1 =
        std::find_if(data.ocsp_request_data_list.begin(), data.ocsp_request_data_list.end(), [](const auto& ocsp_data) {
            return ocsp_data.certificate_hash_data.value().debug_common_name == std::string("MOSubCA2");
        }) != data.ocsp_request_data_list.end();
    ASSERT_TRUE(has_intermediate_1);

    has_intermediate_2 =
        std::find_if(data.ocsp_request_data_list.begin(), data.ocsp_request_data_list.end(), [](const auto& ocsp_data) {
            return ocsp_data.certificate_hash_data.value().debug_common_name == std::string("MOSubCA1");
        }) != data.ocsp_request_data_list.end();
    ASSERT_TRUE(has_intermediate_2);

    // Read the MO signed by V2G leaf
    const auto mo_v2g_leaf = read_file_to_string("certs/client/mo/MO_LEAF_V2G.pem");
    data = this->evse_security->get_mo_ocsp_request_data(mo_v2g_leaf);

    // Again expect 2 since the mo leaf does not have a responder URL
    ASSERT_EQ(data.ocsp_request_data_list.size(), 2);
    ASSERT_TRUE(data.ocsp_request_data_list[0].certificate_hash_data.has_value());
    ASSERT_TRUE(data.ocsp_request_data_list[1].certificate_hash_data.has_value());

    has_intermediate_1 =
        std::find_if(data.ocsp_request_data_list.begin(), data.ocsp_request_data_list.end(), [](const auto& ocsp_data) {
            return ocsp_data.certificate_hash_data.value().debug_common_name == std::string("CPOSubCA1");
        }) != data.ocsp_request_data_list.end();
    ASSERT_TRUE(has_intermediate_1);

    has_intermediate_2 =
        std::find_if(data.ocsp_request_data_list.begin(), data.ocsp_request_data_list.end(), [](const auto& ocsp_data) {
            return ocsp_data.certificate_hash_data.value().debug_common_name == std::string("CPOSubCA2");
        }) != data.ocsp_request_data_list.end();
    ASSERT_TRUE(has_intermediate_2);
}

TEST_F(EvseSecurityTests, verify_ocsp_cache) {
    // The cache takes the OCPP wire format (base64) and stores DER
    const std::string ocsp_mock_response_data = "OCSP_MOCK_RESPONSE_DATA";
    const std::string ocsp_mock_response_data_v2 = "OCSP_MOCK_RESPONSE_DATA_V2";
    const auto ocsp_mock_response_base64 = EvseSecurity::base64_encode_from_string(ocsp_mock_response_data);
    const auto ocsp_mock_response_base64_v2 = EvseSecurity::base64_encode_from_string(ocsp_mock_response_data_v2);

    OCSPRequestDataList data = this->evse_security->get_v2g_ocsp_request_data();

    ASSERT_EQ(data.ocsp_request_data_list.size(), 3);

    // Mock a response
    for (auto& ocsp : data.ocsp_request_data_list) {
        this->evse_security->update_ocsp_cache(ocsp.certificate_hash_data.value(), ocsp_mock_response_base64);
    }

    // Make sure all info was written and that it is correct
    fs::path ocsp_path = "certs/client/cso/ocsp";

    ASSERT_TRUE(fs::exists(ocsp_path));

    for (auto& ocsp : data.ocsp_request_data_list) {
        std::optional<std::string> data = this->evse_security->retrieve_ocsp_cache(ocsp.certificate_hash_data.value());
        ASSERT_TRUE(data.has_value());
        ASSERT_EQ(read_file_to_string(data.value()), ocsp_mock_response_data);
    }

    int entries = 0;
    for (const auto& ocsp_entry : fs::directory_iterator(ocsp_path)) {
        ASSERT_TRUE(ocsp_entry.is_regular_file());
        ASSERT_TRUE(ocsp_entry.path().has_extension());

        auto ext = ocsp_entry.path().extension();

        ASSERT_TRUE(ext == DER_EXTENSION || ext == CERT_HASH_EXTENSION);

        if (ext == DER_EXTENSION) {
            ASSERT_EQ(read_file_to_string(ocsp_entry.path()), ocsp_mock_response_data);
        } else if (ext == CERT_HASH_EXTENSION) {
            CertificateHashData hash;
            ASSERT_TRUE(filesystem_utils::read_hash_from_file(ocsp_entry.path(), hash));

            // Check that is is contained
            auto it =
                std::find_if(data.ocsp_request_data_list.begin(), data.ocsp_request_data_list.end(),
                             [&hash](OCSPRequestData& req_data) { return (hash == req_data.certificate_hash_data); });

            ASSERT_NE(it, data.ocsp_request_data_list.end());
        }

        entries++;
    }

    ASSERT_EQ(entries, 6); // 3 for hash, 3 for data

    // Write data again to test over-writing
    for (auto& ocsp : data.ocsp_request_data_list) {
        this->evse_security->update_ocsp_cache(ocsp.certificate_hash_data.value(), ocsp_mock_response_base64_v2);
    }

    for (auto& ocsp : data.ocsp_request_data_list) {
        std::optional<std::string> data = this->evse_security->retrieve_ocsp_cache(ocsp.certificate_hash_data.value());
        ASSERT_TRUE(data.has_value());
        ASSERT_EQ(read_file_to_string(data.value()), ocsp_mock_response_data_v2);
    }

    // Make sure the info was over-written
    entries = 0;
    for (const auto& ocsp_entry : fs::directory_iterator(ocsp_path)) {
        ASSERT_TRUE(ocsp_entry.is_regular_file());
        ASSERT_TRUE(ocsp_entry.path().has_extension());

        auto ext = ocsp_entry.path().extension();

        ASSERT_TRUE(ext == DER_EXTENSION || ext == CERT_HASH_EXTENSION);

        if (ext == DER_EXTENSION) {
            ASSERT_EQ(read_file_to_string(ocsp_entry.path()), ocsp_mock_response_data_v2);
        } else if (ext == CERT_HASH_EXTENSION) {
            CertificateHashData hash;
            ASSERT_TRUE(filesystem_utils::read_hash_from_file(ocsp_entry.path(), hash));

            // Check that is is contained
            auto it =
                std::find_if(data.ocsp_request_data_list.begin(), data.ocsp_request_data_list.end(),
                             [&hash](OCSPRequestData& req_data) { return (hash == req_data.certificate_hash_data); });

            ASSERT_NE(it, data.ocsp_request_data_list.end());
        }

        entries++;
    }

    ASSERT_EQ(entries, 6); // 6 still, since we have to over-write

    // Retrieve OCSP data along with certificates
    GetCertificateInfoResult response =
        this->evse_security->get_leaf_certificate_info(LeafCertificateType::V2G, EncodingFormat::PEM, true);

    ASSERT_EQ(response.status, GetCertificateInfoStatus::Accepted);
    ASSERT_TRUE(response.info.has_value());

    CertificateInfo info = response.info.value();

    ASSERT_EQ(info.certificate_count, 3);
    ASSERT_EQ(info.ocsp.size(), 3);

    // Skip first that does not have OCSP data
    for (int i = 1; i < info.ocsp.size(); ++i) {
        auto& ocsp = info.ocsp[i];

        ASSERT_TRUE(ocsp.ocsp_path.has_value());
        ASSERT_EQ(read_file_to_string(ocsp.ocsp_path.value()), ocsp_mock_response_data_v2);
    }
}

TEST_F(EvseSecurityTests, verify_ocsp_cache_rejects_non_base64) {
    OCSPRequestDataList data = this->evse_security->get_v2g_ocsp_request_data();
    ASSERT_EQ(data.ocsp_request_data_list.size(), 3);

    for (auto& ocsp : data.ocsp_request_data_list) {
        this->evse_security->update_ocsp_cache(ocsp.certificate_hash_data.value(), "not base64 encoded!");
    }

    for (auto& ocsp : data.ocsp_request_data_list) {
        ASSERT_FALSE(this->evse_security->retrieve_ocsp_cache(ocsp.certificate_hash_data.value()).has_value());
    }
    ASSERT_FALSE(fs::exists("certs/client/cso/ocsp"));
}

TEST_F(EvseSecurityTests, verify_ocsp_garbage_collect) {
    const std::string ocsp_mock_response_data = "OCSP_MOCK_RESPONSE_DATA";
    const auto ocsp_mock_response_base64 = EvseSecurity::base64_encode_from_string(ocsp_mock_response_data);

    OCSPRequestDataList data = this->evse_security->get_v2g_ocsp_request_data();
    ASSERT_EQ(data.ocsp_request_data_list.size(), 3);

    // Mock a response
    for (auto& ocsp : data.ocsp_request_data_list) {
        this->evse_security->update_ocsp_cache(ocsp.certificate_hash_data.value(), ocsp_mock_response_base64);
    }

    // Make sure all info was written and that it is correct
    fs::path ocsp_path = "certs/ca/v2g/ocsp";
    fs::path ocsp_path2 = "certs/client/cso/ocsp";

    ASSERT_TRUE(fs::exists(ocsp_path));

    for (auto& ocsp : data.ocsp_request_data_list) {
        std::optional<fs::path> data = this->evse_security->retrieve_ocsp_cache(ocsp.certificate_hash_data.value());
        ASSERT_TRUE(data.has_value());
        ASSERT_EQ(read_file_to_string(data.value()), ocsp_mock_response_data);
    }

    evse_security->max_fs_certificate_store_entries = 1;
    ASSERT_TRUE(evse_security->is_filesystem_full());

    // Garbage collect to see that we don't delete improper data
    this->evse_security->garbage_collect();

    ASSERT_TRUE(fs::exists(ocsp_path));
    ASSERT_TRUE(fs::exists(ocsp_path2));

    // Check existence of OCSP data
    int existing = 0;
    for (auto& ocsp_path : {ocsp_path, ocsp_path2}) {
        for (auto& ocsp_entry : fs::directory_iterator(ocsp_path)) {
            auto ext = ocsp_entry.path().extension();
            if (ext == DER_EXTENSION || ext == CERT_HASH_EXTENSION) {
                existing++;
            }
        }
    }

    ASSERT_EQ(existing, 10);

    // Delete the certificates that had their OCSP data appended
    fs::remove("certs/ca/v2g/V2G_CA_BUNDLE.pem");
    fs::remove("certs/ca/v2g/V2G_ROOT_CA.pem");
    fs::remove("certs/client/cso/CPO_CERT_CHAIN.pem");

    // Garbage collect again
    this->evse_security->garbage_collect();

    // Check deletion
    existing = 0;
    for (auto& ocsp_path : {ocsp_path, ocsp_path2}) {
        for (auto& ocsp_entry : fs::directory_iterator(ocsp_path)) {
            auto ext = ocsp_entry.path().extension();
            if (ext == DER_EXTENSION || ext == CERT_HASH_EXTENSION) {
                existing++;
            }
        }
    }

    ASSERT_EQ(existing, 0);
}

TEST_F(EvseSecurityTestsExpired, verify_expired_leaf_deletion) {
    // Check that the FS is not full
    ASSERT_FALSE(evse_security->is_filesystem_full());

    // List of date sorted certificates
    std::vector<X509Wrapper> sorted;
    std::vector<fs::path> sorted_should_delete;
    std::vector<fs::path> sorted_should_keep;

    // Ensure that we have GEN_CERTIFICATES + 2 (CPO_CERT_CHAIN.pem + SECC_LEAF.pem)
    {
        X509CertificateBundle full_certs(fs::path("certs/client/cso"), EncodingFormat::PEM);
        ASSERT_EQ(full_certs.get_certificate_chains_count(), GEN_CERTIFICATES + 2);

        full_certs.for_each_chain([&sorted](const fs::path& path, const std::vector<X509Wrapper>& certifs) {
            sorted.push_back(certifs.at(0));

            return true;
        });

        ASSERT_EQ(sorted.size(), GEN_CERTIFICATES + 2);
    }

    // Sort by end expiry date
    std::sort(std::begin(sorted), std::end(sorted),
              [](X509Wrapper& a, X509Wrapper& b) { return (a.get_valid_to() > b.get_valid_to()); });

    // Collect all should-delete and kept certificates
    int skipped = 0;

    for (const auto& cert : sorted) {
        if (++skipped > DEFAULT_MINIMUM_CERTIFICATE_ENTRIES) {
            sorted_should_delete.push_back(cert.get_file().value());
        } else {
            sorted_should_keep.push_back(cert.get_file().value());
        }
    }

    // Fill the disk
    evse_security->max_fs_certificate_store_entries = 20;

    ASSERT_TRUE(evse_security->is_filesystem_full());

    // Garbage collect
    evse_security->garbage_collect();

    // Ensure that we have 10 certificates, since we only keep 10, the newest
    {
        X509CertificateBundle full_certs(fs::path("certs/client/cso"), EncodingFormat::PEM);
        ASSERT_EQ(full_certs.get_certificate_chains_count(), DEFAULT_MINIMUM_CERTIFICATE_ENTRIES);

        // Ensure that we only have the newest ones
        for (const auto& deleted : sorted_should_delete) {
            ASSERT_FALSE(fs::exists(deleted));
        }

        for (const auto& not_deleted : sorted_should_keep) {
            fs::path key_file = not_deleted;
            key_file.replace_extension(".key");

            ASSERT_TRUE(fs::exists(not_deleted));

            // Ignore the CPO chain that does not have a properly
            if (not_deleted.string().find("CPO_CERT_CHAIN") != std::string::npos) {
                key_file = "certs/client/cso/SECC_LEAF.key";
            }

            // Check their respective keys exist
            std::cout << key_file;
            ASSERT_TRUE(fs::exists(key_file));

            X509Wrapper cert = X509CertificateBundle(not_deleted, EncodingFormat::PEM).split().at(0);

            fsstd::ifstream file(key_file, std::ios::binary);
            std::string private_key((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());

            ASSERT_EQ(KeyValidationResult::Valid, CryptoSupplier::x509_check_private_key(
                                                      cert.get(), private_key, evse_security->private_key_password));
        }
    }
}

TEST_F(EvseSecurityTests, verify_expired_csr_deletion) {
    // Generate a CSR
    auto csr = evse_security->generate_certificate_signing_request(LeafCertificateType::CSMS, "DE", "Pionix", "NA");
    fs::path csr_key_path = evse_security->managed_csr.begin()->first;

    // Simulate a full fs else no deletion will take place
    evse_security->max_fs_usage_bytes = 1;

    ASSERT_EQ(evse_security->managed_csr.size(), 1);
    ASSERT_TRUE(fs::exists(csr_key_path));

    // Check that is is NOT deleted
    evse_security->garbage_collect();
    ASSERT_TRUE(fs::exists(csr_key_path));

    // Sleep 1 second AND it must be deleted
    evse_security->csr_expiry = std::chrono::seconds(0);
    std::this_thread::sleep_for(std::chrono::seconds(1));
    evse_security->garbage_collect();

    ASSERT_FALSE(fs::exists(csr_key_path));
    ASSERT_EQ(evse_security->managed_csr.size(), 0);

    // Delete unmanaged, future expired CSRs
    csr = evse_security->generate_certificate_signing_request(LeafCertificateType::CSMS, "DE", "Pionix", "NA");
    csr_key_path = evse_security->managed_csr.begin()->first;

    ASSERT_EQ(evse_security->managed_csr.size(), 1);

    // Remove from managed (simulate a reboot/reinit)
    evse_security->managed_csr.clear();

    // at this GC the should re-add the key to our managed list
    evse_security->csr_expiry = std::chrono::seconds(10);
    evse_security->garbage_collect();
    ASSERT_EQ(evse_security->managed_csr.size(), 1);
    ASSERT_TRUE(fs::exists(csr_key_path));

    // Now it is technically expired again
    evse_security->csr_expiry = std::chrono::seconds(0);
    std::this_thread::sleep_for(std::chrono::seconds(1));

    // Garbage collect should delete the expired managed key
    evse_security->garbage_collect();
    ASSERT_FALSE(fs::exists(csr_key_path));
}

TEST_F(EvseSecurityTests, verify_base64) {
    std::string test_string1 = "U29tZSBkYXRhIGZvciB0ZXN0IGNhc2VzLiBTb21lIGRhdGEgZm9yIHRlc3QgY2FzZXMuIFNvbWUgZGF0YSBmb3I"
                               "gdGVzdCBjYXNlcy4gU29tZSBkYXRhIGZvciB0ZXN0IGNhc2VzLg==";

    std::string decoded = this->evse_security->base64_decode_to_string(test_string1);
    ASSERT_EQ(
        decoded,
        std::string(
            "Some data for test cases. Some data for test cases. Some data for test cases. Some data for test cases."));

    std::string out_encoded = this->evse_security->base64_encode_from_string(decoded);
    out_encoded.erase(std::remove(out_encoded.begin(), out_encoded.end(), '\n'), out_encoded.cend());

    ASSERT_EQ(test_string1, out_encoded);
}

TEST(EvseSecurityBase64, encode_inputs_spanning_many_lines) {
    // EVP_EncodeUpdate inserts a newline after every 64 characters, inputs of 3073 bytes and more used to overflow
    for (const std::size_t size : {0, 1, 2, 47, 48, 49, 3071, 3072, 3073, 3074, 100000}) {
        std::vector<std::uint8_t> bytes(size);
        for (std::size_t i = 0; i < size; ++i) {
            bytes[i] = static_cast<std::uint8_t>(i * 7);
        }

        std::string expected(EVP_ENCODE_LENGTH(size), '\0');
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): needed because of OpenSSL API
        const auto expected_length =
            EVP_EncodeBlock(reinterpret_cast<unsigned char*>(expected.data()), bytes.data(), static_cast<int>(size));
        expected.resize(expected_length);

        std::string encoded = EvseSecurity::base64_encode_from_bytes(bytes);
        encoded.erase(std::remove(encoded.begin(), encoded.end(), '\n'), encoded.end());
        EXPECT_EQ(encoded, expected) << "input size " << size;
        EXPECT_EQ(EvseSecurity::base64_decode_to_bytes(encoded), bytes) << "input size " << size;
    }
}

TEST(EvseSecurityBase64, decode) {
    EXPECT_EQ(EvseSecurity::base64_decode_to_string("QQ=="), "A");
    EXPECT_EQ(EvseSecurity::base64_decode_to_string("QUJD\nQUI=\n"), "ABCAB");
    EXPECT_EQ(EvseSecurity::base64_decode_to_string(""), "");
    // incomplete final block
    EXPECT_EQ(EvseSecurity::base64_decode_to_string("QUJDR"), "");
    EXPECT_EQ(EvseSecurity::base64_decode_to_string("not base64!"), "");
}

TEST(EvseSecurityBase64, rejects_hyphen) {
    for (const std::string input : {"QUJD-QUJD", "QUJD-garbage!!", "QUJD-", "-QUJD", "QQ==-", "QU-JD"}) {
        std::vector<std::uint8_t> decoded{1, 2, 3};
        EXPECT_FALSE(CryptoSupplier::base64_decode_to_bytes(input, decoded)) << input;
        EXPECT_EQ(decoded, (std::vector<std::uint8_t>{1, 2, 3})) << input;
        EXPECT_EQ(EvseSecurity::base64_decode_to_string(input), "") << input;
    }
}

TEST(EvseSecurityBase64, line_breaks) {
    for (const std::size_t size : {0, 1, 2, 47, 48, 49, 96, 3072, 3073, 100000}) {
        std::vector<std::uint8_t> bytes(size);
        for (std::size_t i = 0; i < size; ++i) {
            bytes[i] = static_cast<std::uint8_t>(i * 13);
        }

        std::string expected(EVP_ENCODE_LENGTH(size), '\0');
        // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast): needed because of OpenSSL API
        const auto expected_length =
            EVP_EncodeBlock(reinterpret_cast<unsigned char*>(expected.data()), bytes.data(), static_cast<int>(size));
        expected.resize(expected_length);

        const auto single_line = EvseSecurity::base64_encode_from_bytes(bytes, Base64LineBreaks::None);
        EXPECT_EQ(single_line, expected) << "input size " << size;
        EXPECT_EQ(EvseSecurity::base64_decode_to_bytes(single_line), bytes) << "input size " << size;

        std::string expected_lines;
        for (std::size_t offset = 0; offset < expected.size(); offset += 64) {
            expected_lines += expected.substr(offset, 64) + "\n";
        }
        EXPECT_EQ(EvseSecurity::base64_encode_from_bytes(bytes, Base64LineBreaks::Every64Characters), expected_lines)
            << "input size " << size;
        EXPECT_EQ(EvseSecurity::base64_encode_from_bytes(bytes), expected_lines) << "input size " << size;
    }

    EXPECT_EQ(EvseSecurity::base64_encode_from_string("user:password", Base64LineBreaks::None), "dXNlcjpwYXNzd29yZA==");
    EXPECT_EQ(EvseSecurity::base64_encode_from_string("user:password"), "dXNlcjpwYXNzd29yZA==\n");
}

TEST(EvseSecurityBase64, pointer_and_length) {
    const std::string text = "QUJDQUI=garbage";
    std::vector<std::uint8_t> decoded;
    ASSERT_TRUE(CryptoSupplier::base64_decode_to_bytes(text.data(), 8, decoded));
    EXPECT_EQ(decoded, (std::vector<std::uint8_t>{'A', 'B', 'C', 'A', 'B'}));

    ASSERT_TRUE(CryptoSupplier::base64_decode_to_bytes(nullptr, 0, decoded));
    EXPECT_TRUE(decoded.empty());

    const std::vector<std::uint8_t> bytes{'A', 'B', 'C', 'A', 'B', 'C'};
    std::string encoded;
    ASSERT_TRUE(CryptoSupplier::base64_encode_from_bytes(bytes.data(), 3, encoded, Base64LineBreaks::None));
    EXPECT_EQ(encoded, "QUJD");

    ASSERT_TRUE(CryptoSupplier::base64_encode_from_bytes(nullptr, 0, encoded, Base64LineBreaks::None));
    EXPECT_EQ(encoded, "");
}

TEST(EvseSecurityBase64, failure_leaves_output_untouched) {
    std::vector<std::uint8_t> decoded{1, 2, 3};
    EXPECT_FALSE(CryptoSupplier::base64_decode_to_bytes(nullptr, 4, decoded));
    EXPECT_FALSE(CryptoSupplier::base64_decode_to_bytes("QUJDR", 5, decoded));
    EXPECT_FALSE(CryptoSupplier::base64_decode_to_bytes("@@@@", 4, decoded));
    EXPECT_EQ(decoded, (std::vector<std::uint8_t>{1, 2, 3}));

    std::string decoded_string = "unchanged";
    EXPECT_FALSE(CryptoSupplier::base64_decode_to_string("not base64!", decoded_string));
    EXPECT_EQ(decoded_string, "unchanged");

    std::string encoded = "unchanged";
    EXPECT_FALSE(CryptoSupplier::base64_encode_from_bytes(nullptr, 4, encoded));
    EXPECT_EQ(encoded, "unchanged");
}

TEST(EvseSecurityBase64, concurrent_use) {
    std::vector<std::thread> threads;
    std::atomic<int> failures{0};
    for (int t = 0; t < 8; ++t) {
        threads.emplace_back([t, &failures]() {
            for (std::size_t size = 0; size < 300; ++size) {
                std::vector<std::uint8_t> bytes(size, static_cast<std::uint8_t>(t));
                const auto line_breaks = (size % 2 == 0) ? Base64LineBreaks::None : Base64LineBreaks::Every64Characters;
                const auto encoded = EvseSecurity::base64_encode_from_bytes(bytes, line_breaks);
                if (EvseSecurity::base64_decode_to_bytes(encoded) != bytes) {
                    ++failures;
                }
            }
        });
    }
    for (auto& thread : threads) {
        thread.join();
    }
    EXPECT_EQ(failures, 0);
}

TEST_F(EvseSecurityTestsMulti, verify_with_multiple_leaf_types_accepts_valid_cert) {
    const std::string certificate_chain = read_file_to_string("certs/client/csms/SECC_LEAF_GRIDSYNC.pem");

    // Validate with both V2G and CSMS trust anchors
    std::vector<LeafCertificateType> types = {LeafCertificateType::V2G, LeafCertificateType::CSMS};

    auto result = this->evse_security->verify_certificate(certificate_chain, types);

    ASSERT_EQ(result, CertificateValidationResult::Valid);
}

TEST_F(EvseSecurityTestsMulti, verify_with_missing_trust_anchor_fails) {
    const std::string certificate_chain = read_file_to_string("certs/client/csms/SECC_LEAF_GRIDSYNC.pem");

    // Intentionally omit the correct anchor (V2G or CSMS)
    std::vector<LeafCertificateType> types = {LeafCertificateType::MO};

    auto result = this->evse_security->verify_certificate(certificate_chain, types);

    ASSERT_NE(result, CertificateValidationResult::Valid);
    ASSERT_EQ(result, CertificateValidationResult::IssuerNotFound); // since MO is empty
}

TEST_F(EvseSecurityTestsMulti, verify_with_invalid_cert_fails) {
    const std::string invalid_cert = "-----BEGIN CERTIFICATE-----\nINVALID\n-----END CERTIFICATE-----";

    std::vector<LeafCertificateType> types = {LeafCertificateType::CSMS, LeafCertificateType::V2G};

    auto result = this->evse_security->verify_certificate(invalid_cert, types);

    ASSERT_EQ(result, CertificateValidationResult::Unknown);
}
// ============================================================
// enforce_certificate_rules tests
// ============================================================
TEST_F(EvseSecurityTestsWithRules, verify_valid_cso_cpo_subca1_passes_rules) {
    fs::path path = fs::path("eonti_addon_test_certs/valid/CSO-CPOSub-CA1__GOOD.pem");
    if (!fs::exists(path))
        GTEST_SKIP() << "CSO-CPOSub-CA1__GOOD.pem not found, skipping";

    std::ifstream f(path);
    std::string pem((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    X509Wrapper wrapper(pem, EncodingFormat::PEM);

    const auto findings = check_certificate_profile(wrapper, CaCertificateType::CSMS);
    EXPECT_TRUE(findings.empty())
        << "Valid CSO-CPO Sub-CA 1 should pass rules; got:" << dump_findings(findings);
}

TEST_F(EvseSecurityTestsWithRules, verify_valid_cso_cpo_subca2_passes_rules) {
    fs::path path = fs::path("eonti_addon_test_certs/valid/CSO-CPOSub-CA2__GOOD.pem");
    if (!fs::exists(path))
        GTEST_SKIP() << "CSO-CPOSub-CA2__GOOD.pem not found, skipping";

    std::ifstream f(path);
    std::string pem((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    X509Wrapper wrapper(pem, EncodingFormat::PEM);

    const auto findings = check_certificate_profile(wrapper, CaCertificateType::CSMS);
    EXPECT_TRUE(findings.empty())
        << "Valid CSO-CPO Sub-CA 2 should pass rules; got:" << dump_findings(findings);
}
/* Testing cert is broken
TEST_F(EvseSecurityTestsWithRules, verify_mo_root_ca_missing_ski_fails) {
    fs::path path = fs::path("eonti_addon_test_certs/invalid/MO-EMSPRootCA__BAD_NID82_MissingSubjectKeyIdentifier.pem");
    if (!fs::exists(path))
        GTEST_SKIP() << "MO-EMSPRootCA__BAD_NID82... not found, skipping";

    std::ifstream f(path);
    std::string pem((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    X509Wrapper wrapper(pem, EncodingFormat::PEM);

    const auto findings = check_certificate_profile(wrapper, CaCertificateType::MO);
    EXPECT_TRUE(has_cert_violation(findings))
        << "MO Root CA missing Subject Key Identifier should fail; got:" << dump_findings(findings);
}

TEST_F(EvseSecurityTestsWithRules, verify_mo_root_ca_unexpected_aki_fails) {
    fs::path path =
        fs::path("eonti_addon_test_certs/invalid/MO-EMSPRootCA__BAD_NID90_UnexpectedAuthorityKeyIdentifier.pem");
    if (!fs::exists(path))
        GTEST_SKIP() << "MO-EMSPRootCA__BAD_NID90... not found, skipping";

    std::ifstream f(path);
    std::string pem((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    X509Wrapper wrapper(pem, EncodingFormat::PEM);

    const auto findings = check_certificate_profile(wrapper, CaCertificateType::MO);
    EXPECT_TRUE(has_cert_violation(findings))
        << "MO Root CA with unexpected Authority Key Identifier should fail; got:" << dump_findings(findings);
}

TEST_F(EvseSecurityTestsWithRules, verify_valid_mo_root_ca_passes_rules) {
    fs::path path = fs::path("eonti_addon_test_certs/valid/MO-EMSPRootCA__GOOD.pem");
    if (!fs::exists(path))
        GTEST_SKIP() << "MO-EMSPRootCA__GOOD.pem not found, skipping";

    std::ifstream f(path);
    std::string pem((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    X509Wrapper wrapper(pem, EncodingFormat::PEM);

    const auto findings = check_certificate_profile(wrapper, CaCertificateType::MO);
    EXPECT_TRUE(findings.empty())
        << "Valid MO Root CA should pass rules; got:" << dump_findings(findings);
}
*/
TEST_F(EvseSecurityTestsWithRules, verify_valid_mo_subca1_passes_rules) {
    fs::path path = fs::path("eonti_addon_test_certs/valid/MO-EMSPSub-CA1__GOOD.pem");
    if (!fs::exists(path))
        GTEST_SKIP() << "MO-EMSPSub-CA1__GOOD.pem not found, skipping";

    std::ifstream f(path);
    std::string pem((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    X509Wrapper wrapper(pem, EncodingFormat::PEM);

    const auto findings = check_certificate_profile(wrapper, CaCertificateType::MO);
    EXPECT_TRUE(findings.empty())
        << "Valid MO Sub-CA 1 should pass rules; got:" << dump_findings(findings);
}
/* Test certs are broken
TEST_F(EvseSecurityTestsWithRules, verify_valid_mo_subca2_passes_rules) {
    fs::path path = fs::path("eonti_addon_test_certs/valid/MO-EMSPSub-CA2__GOOD.pem");
    if (!fs::exists(path))
        GTEST_SKIP() << "MO-EMSPSub-CA2__GOOD.pem not found, skipping";

    std::ifstream f(path);
    std::string pem((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    X509Wrapper wrapper(pem, EncodingFormat::PEM);

    const auto findings = check_certificate_profile(wrapper, CaCertificateType::MO);
    EXPECT_TRUE(findings.empty())
        << "Valid MO Sub-CA 2 should pass rules; got:" << dump_findings(findings);
}

TEST_F(EvseSecurityTestsWithRules, verify_valid_ocsp_passes_rules) {
    fs::path path = fs::path("eonti_addon_test_certs/valid/OCSP__GOOD.pem");
    if (!fs::exists(path))
        GTEST_SKIP() << "OCSP__GOOD.pem not found, skipping";

    std::ifstream f(path);
    std::string pem((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    X509Wrapper wrapper(pem, EncodingFormat::PEM);

    const auto findings = check_certificate_profile(wrapper, "OCSP");
    EXPECT_TRUE(findings.empty())
        << "Valid OCSP should pass rules; got:" << dump_findings(findings);
}

TEST_F(EvseSecurityTestsWithRules, verify_valid_oem_root_ca_passes_rules) {
    fs::path path = fs::path("eonti_addon_test_certs/valid/OEMRootCA__GOOD.pem");
    if (!fs::exists(path))
        GTEST_SKIP() << "OEMRootCA__GOOD.pem not found, skipping";

    std::ifstream f(path);
    std::string pem((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    X509Wrapper wrapper(pem, EncodingFormat::PEM);

    const auto findings = check_certificate_profile(wrapper, CaCertificateType::MF);
    EXPECT_TRUE(findings.empty())
        << "Valid OEM Root CA should pass rules; got:" << dump_findings(findings);
}

TEST_F(EvseSecurityTestsWithRules, verify_oem_subca1_missing_ski_fails) {
    fs::path path = fs::path("eonti_addon_test_certs/invalid/OEMSub-CA1__BAD_NID82_MissingSubjectKeyIdentifier.pem");
    if (!fs::exists(path))
        GTEST_SKIP() << "OEMSub-CA1__BAD_NID82... not found, skipping";

    std::ifstream f(path);
    std::string pem((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    X509Wrapper wrapper(pem, EncodingFormat::PEM);

    const auto findings = check_certificate_profile(wrapper, CaCertificateType::MF);
    EXPECT_TRUE(has_cert_violation(findings))
        << "OEM Sub-CA 1 missing Subject Key Identifier should fail; got:" << dump_findings(findings);
}
*/
TEST_F(EvseSecurityTestsWithRules, verify_valid_oem_subca1_passes_rules) {
    fs::path path = fs::path("eonti_addon_test_certs/valid/OEMSub-CA1__GOOD.pem");
    if (!fs::exists(path))
        GTEST_SKIP() << "OEMSub-CA1__GOOD.pem not found, skipping";

    std::ifstream f(path);
    std::string pem((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    X509Wrapper wrapper(pem, EncodingFormat::PEM);

    const auto findings = check_certificate_profile(wrapper, CaCertificateType::MF);
    EXPECT_TRUE(findings.empty())
        << "Valid OEM Sub-CA 1 should pass rules; got:" << dump_findings(findings);
}

TEST_F(EvseSecurityTestsWithRules, verify_valid_oem_subca2_passes_rules) {
    fs::path path = fs::path("eonti_addon_test_certs/valid/OEMSub-CA2__GOOD.pem");
    if (!fs::exists(path))
        GTEST_SKIP() << "OEMSub-CA2__GOOD.pem not found, skipping";

    std::ifstream f(path);
    std::string pem((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    X509Wrapper wrapper(pem, EncodingFormat::PEM);

    const auto findings = check_certificate_profile(wrapper, CaCertificateType::MF);
    EXPECT_TRUE(findings.empty())
        << "Valid OEM Sub-CA 2 should pass rules; got:" << dump_findings(findings);
}

TEST_F(EvseSecurityTestsWithRules, verify_valid_v2g_root_ca_passes_rules) {
    fs::path path = fs::path("eonti_addon_test_certs/valid/V2GRootCA__GOOD.pem");
    if (!fs::exists(path))
        GTEST_SKIP() << "V2GRootCA__GOOD.pem not found, skipping";

    std::ifstream f(path);
    std::string pem((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    X509Wrapper wrapper(pem, EncodingFormat::PEM);

    const auto findings = check_certificate_profile(wrapper, CaCertificateType::V2G);
    EXPECT_TRUE(findings.empty())
        << "Valid V2G Root CA should pass rules; got:" << dump_findings(findings);
}

TEST_F(EvseSecurityTestsWithRules, verify_invalid_contract_leaf_missing_crl_distribution_points_fails) {
    fs::path path =
        fs::path("eonti_addon_test_certs/invalid/ContractLeaf__BAD_NID103_MissingCRLDistributionPoints.pem");
    if (!fs::exists(path))
        GTEST_SKIP() << "ContractLeaf__BAD_NID103_MissingCRLDistributionPoints.pem not found, skipping";

    std::ifstream f(path);
    std::string pem((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    X509Wrapper wrapper(pem, EncodingFormat::PEM);

    const auto findings = check_certificate_profile(wrapper, LeafCertificateType::MO);
    EXPECT_TRUE(has_cert_violation(findings))
        << "Contract Leaf missing CRL Distribution Points should fail; got:" << dump_findings(findings);
}

TEST_F(EvseSecurityTestsWithRules, verify_invalid_contract_leaf_missing_subject_key_identifier_fails) {
    fs::path path = fs::path("eonti_addon_test_certs/invalid/ContractLeaf__BAD_NID82_MissingSubjectKeyIdentifier.pem");
    if (!fs::exists(path))
        GTEST_SKIP() << "ContractLeaf__BAD_NID82_MissingSubjectKeyIdentifier.pem not found, skipping";

    std::ifstream f(path);
    std::string pem((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    X509Wrapper wrapper(pem, EncodingFormat::PEM);

    const auto findings = check_certificate_profile(wrapper, LeafCertificateType::MO);
    EXPECT_TRUE(has_cert_violation(findings))
        << "Contract Leaf missing Subject Key Identifier should fail; got:" << dump_findings(findings);
}

TEST_F(EvseSecurityTestsWithRules, verify_invalid_cso_cpo_subca1_unexpected_crl_distribution_points_fails) {
    fs::path path =
        fs::path("eonti_addon_test_certs/invalid/CSO-CPOSub-CA1__BAD_NID103_UnexpectedCRLDistributionPoints.pem");
    if (!fs::exists(path))
        GTEST_SKIP() << "CSO-CPOSub-CA1__BAD_NID103_UnexpectedCRLDistributionPoints.pem not found, skipping";

    std::ifstream f(path);
    std::string pem((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    X509Wrapper wrapper(pem, EncodingFormat::PEM);

    const auto findings = check_certificate_profile(wrapper, CaCertificateType::CSMS);
    EXPECT_TRUE(has_cert_violation(findings))
        << "CSO-CPO Sub-CA 1 with unexpected CRL Distribution Points should fail; got:" << dump_findings(findings);
}

TEST_F(EvseSecurityTestsWithRules, verify_invalid_cso_cpo_subca1_missing_subject_key_identifier_fails) {
    fs::path path =
        fs::path("eonti_addon_test_certs/invalid/CSO-CPOSub-CA1__BAD_NID82_MissingSubjectKeyIdentifier.pem");
    if (!fs::exists(path))
        GTEST_SKIP() << "CSO-CPOSub-CA1__BAD_NID82_MissingSubjectKeyIdentifier.pem not found, skipping";

    std::ifstream f(path);
    std::string pem((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    X509Wrapper wrapper(pem, EncodingFormat::PEM);

    const auto findings = check_certificate_profile(wrapper, CaCertificateType::CSMS);
    EXPECT_TRUE(has_cert_violation(findings))
        << "CSO-CPO Sub-CA 1 missing Subject Key Identifier should fail; got:" << dump_findings(findings);
}

TEST_F(EvseSecurityTestsWithRules, verify_invalid_cso_cpo_subca2_unexpected_crl_distribution_points_fails) {
    fs::path path =
        fs::path("eonti_addon_test_certs/invalid/CSO-CPOSub-CA2__BAD_NID103_UnexpectedCRLDistributionPoints.pem");
    if (!fs::exists(path))
        GTEST_SKIP() << "CSO-CPOSub-CA2__BAD_NID103_UnexpectedCRLDistributionPoints.pem not found, skipping";

    std::ifstream f(path);
    std::string pem((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    X509Wrapper wrapper(pem, EncodingFormat::PEM);

    const auto findings = check_certificate_profile(wrapper, CaCertificateType::CSMS);
    EXPECT_TRUE(has_cert_violation(findings))
        << "CSO-CPO Sub-CA 2 with unexpected CRL Distribution Points should fail; got:" << dump_findings(findings);
}

TEST_F(EvseSecurityTestsWithRules, verify_invalid_cso_cpo_subca2_missing_subject_key_identifier_fails) {
    fs::path path =
        fs::path("eonti_addon_test_certs/invalid/CSO-CPOSub-CA2__BAD_NID82_MissingSubjectKeyIdentifier.pem");
    if (!fs::exists(path))
        GTEST_SKIP() << "CSO-CPOSub-CA2__BAD_NID82_MissingSubjectKeyIdentifier.pem not found, skipping";

    std::ifstream f(path);
    std::string pem((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    X509Wrapper wrapper(pem, EncodingFormat::PEM);

    const auto findings = check_certificate_profile(wrapper, CaCertificateType::CSMS);
    EXPECT_TRUE(has_cert_violation(findings))
        << "CSO-CPO Sub-CA 2 missing Subject Key Identifier should fail; got:" << dump_findings(findings);
}

TEST_F(EvseSecurityTestsWithRules, verify_invalid_mo_emsp_subca1_missing_crl_distribution_points_fails) {
    fs::path path =
        fs::path("eonti_addon_test_certs/invalid/MO-EMSPSub-CA1__BAD_NID103_MissingCRLDistributionPoints.pem");
    if (!fs::exists(path))
        GTEST_SKIP() << "MO-EMSPSub-CA1__BAD_NID103_MissingCRLDistributionPoints.pem not found, skipping";

    std::ifstream f(path);
    std::string pem((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    X509Wrapper wrapper(pem, EncodingFormat::PEM);

    const auto findings = check_certificate_profile(wrapper, CaCertificateType::MO);
    EXPECT_TRUE(has_cert_violation(findings))
        << "MO-EMSP Sub-CA 1 missing CRL Distribution Points should fail; got:" << dump_findings(findings);
}

TEST_F(EvseSecurityTestsWithRules, verify_invalid_mo_emsp_subca1_missing_subject_key_identifier_fails) {
    fs::path path =
        fs::path("eonti_addon_test_certs/invalid/MO-EMSPSub-CA1__BAD_NID82_MissingSubjectKeyIdentifier.pem");
    if (!fs::exists(path))
        GTEST_SKIP() << "MO-EMSPSub-CA1__BAD_NID82_MissingSubjectKeyIdentifier.pem not found, skipping";

    std::ifstream f(path);
    std::string pem((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    X509Wrapper wrapper(pem, EncodingFormat::PEM);

    const auto findings = check_certificate_profile(wrapper, CaCertificateType::MO);
    EXPECT_TRUE(has_cert_violation(findings))
        << "MO-EMSP Sub-CA 1 missing Subject Key Identifier should fail; got:" << dump_findings(findings);
}
/*testing cert is broken
TEST_F(EvseSecurityTestsWithRules, verify_invalid_mo_emsp_subca2_missing_crl_distribution_points_fails) {
    fs::path path =
        fs::path("eonti_addon_test_certs/invalid/MO-EMSPSub-CA2__BAD_NID103_MissingCRLDistributionPoints.pem");
    if (!fs::exists(path))
        GTEST_SKIP() << "MO-EMSPSub-CA2__BAD_NID103_MissingCRLDistributionPoints.pem not found, skipping";

    std::ifstream f(path);
    std::string pem((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    X509Wrapper wrapper(pem, EncodingFormat::PEM);

    const auto findings = check_certificate_profile(wrapper, CaCertificateType::MO);
    EXPECT_TRUE(has_cert_violation(findings))
        << "MO-EMSP Sub-CA 2 missing CRL Distribution Points should fail; got:" << dump_findings(findings);
}

TEST_F(EvseSecurityTestsWithRules, verify_invalid_mo_emsp_subca2_missing_subject_key_identifier_fails) {
    fs::path path =
        fs::path("eonti_addon_test_certs/invalid/MO-EMSPSub-CA2__BAD_NID82_MissingSubjectKeyIdentifier.pem");
    if (!fs::exists(path))
        GTEST_SKIP() << "MO-EMSPSub-CA2__BAD_NID82_MissingSubjectKeyIdentifier.pem not found, skipping";

    std::ifstream f(path);
    std::string pem((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    X509Wrapper wrapper(pem, EncodingFormat::PEM);

    const auto findings = check_certificate_profile(wrapper, CaCertificateType::MO);
    EXPECT_TRUE(has_cert_violation(findings))
        << "MO-EMSP Sub-CA 2 missing Subject Key Identifier should fail; got:" << dump_findings(findings);
}

TEST_F(EvseSecurityTestsWithRules, verify_invalid_ocsp_unexpected_crl_distribution_points_fails) {
    fs::path path = fs::path("eonti_addon_test_certs/invalid/OCSP__BAD_NID103_UnexpectedCRLDistributionPoints.pem");
    if (!fs::exists(path))
        GTEST_SKIP() << "OCSP__BAD_NID103_UnexpectedCRLDistributionPoints.pem not found, skipping";

    std::ifstream f(path);
    std::string pem((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    X509Wrapper wrapper(pem, EncodingFormat::PEM);

    const auto findings = check_certificate_profile(wrapper, "OCSP");
    EXPECT_TRUE(has_cert_violation(findings))
        << "OCSP with unexpected CRL Distribution Points should fail; got:" << dump_findings(findings);
}

TEST_F(EvseSecurityTestsWithRules, verify_invalid_ocsp_missing_subject_key_identifier_fails) {
    fs::path path = fs::path("eonti_addon_test_certs/invalid/OCSP__BAD_NID82_MissingSubjectKeyIdentifier.pem");
    if (!fs::exists(path))
        GTEST_SKIP() << "OCSP__BAD_NID82_MissingSubjectKeyIdentifier.pem not found, skipping";

    std::ifstream f(path);
    std::string pem((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    X509Wrapper wrapper(pem, EncodingFormat::PEM);

    const auto findings = check_certificate_profile(wrapper, "OCSP");
    EXPECT_TRUE(has_cert_violation(findings))
        << "OCSP missing Subject Key Identifier should fail; got:" << dump_findings(findings);
}

TEST_F(EvseSecurityTestsWithRules, verify_invalid_oem_provisional_missing_crl_distribution_points_fails) {
    fs::path path =
        fs::path("eonti_addon_test_certs/invalid/OEMProvisional__BAD_NID103_MissingCRLDistributionPoints.pem");
    if (!fs::exists(path))
        GTEST_SKIP() << "OEMProvisional__BAD_NID103_MissingCRLDistributionPoints.pem not found, skipping";

    std::ifstream f(path);
    std::string pem((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    X509Wrapper wrapper(pem, EncodingFormat::PEM);

    const auto findings = check_certificate_profile(wrapper, "OEMProvisional");
    EXPECT_TRUE(has_cert_violation(findings))
        << "OEM Provisional missing CRL Distribution Points should fail; got:" << dump_findings(findings);
}

TEST_F(EvseSecurityTestsWithRules, verify_invalid_oem_provisional_missing_subject_key_identifier_fails) {
    fs::path path =
        fs::path("eonti_addon_test_certs/invalid/OEMProvisional__BAD_NID82_MissingSubjectKeyIdentifier.pem");
    if (!fs::exists(path))
        GTEST_SKIP() << "OEMProvisional__BAD_NID82_MissingSubjectKeyIdentifier.pem not found, skipping";

    std::ifstream f(path);
    std::string pem((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    X509Wrapper wrapper(pem, EncodingFormat::PEM);

    const auto findings = check_certificate_profile(wrapper, "OEMProvisional");
    EXPECT_TRUE(has_cert_violation(findings))
        << "OEM Provisional missing Subject Key Identifier should fail; got:" << dump_findings(findings);
}

TEST_F(EvseSecurityTestsWithRules, verify_invalid_oem_root_ca_missing_subject_key_identifier_fails) {
    fs::path path = fs::path("eonti_addon_test_certs/invalid/OEMRootCA__BAD_NID82_MissingSubjectKeyIdentifier.pem");
    if (!fs::exists(path))
        GTEST_SKIP() << "OEMRootCA__BAD_NID82_MissingSubjectKeyIdentifier.pem not found, skipping";

    std::ifstream f(path);
    std::string pem((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    X509Wrapper wrapper(pem, EncodingFormat::PEM);

    const auto findings = check_certificate_profile(wrapper, CaCertificateType::MF);
    EXPECT_TRUE(has_cert_violation(findings))
        << "OEM Root CA missing Subject Key Identifier should fail; got:" << dump_findings(findings);
}

TEST_F(EvseSecurityTestsWithRules, verify_invalid_oem_root_ca_unexpected_authority_key_identifier_fails) {
    fs::path path =
        fs::path("eonti_addon_test_certs/invalid/OEMRootCA__BAD_NID90_UnexpectedAuthorityKeyIdentifier.pem");
    if (!fs::exists(path))
        GTEST_SKIP() << "OEMRootCA__BAD_NID90_UnexpectedAuthorityKeyIdentifier.pem not found, skipping";

    std::ifstream f(path);
    std::string pem((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    X509Wrapper wrapper(pem, EncodingFormat::PEM);

    const auto findings = check_certificate_profile(wrapper, CaCertificateType::MF);
    EXPECT_TRUE(has_cert_violation(findings))
        << "OEM Root CA with unexpected Authority Key Identifier should fail; got:" << dump_findings(findings);
}
*/
TEST_F(EvseSecurityTestsWithRules, verify_invalid_oem_subca1_missing_crl_distribution_points_fails) {
    fs::path path = fs::path("eonti_addon_test_certs/invalid/OEMSub-CA1__BAD_NID103_MissingCRLDistributionPoints.pem");
    if (!fs::exists(path))
        GTEST_SKIP() << "OEMSub-CA1__BAD_NID103_MissingCRLDistributionPoints.pem not found, skipping";

    std::ifstream f(path);
    std::string pem((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    X509Wrapper wrapper(pem, EncodingFormat::PEM);

    const auto findings = check_certificate_profile(wrapper, CaCertificateType::MF);
    EXPECT_TRUE(has_cert_violation(findings))
        << "OEM Sub-CA 1 missing CRL Distribution Points should fail; got:" << dump_findings(findings);
}

TEST_F(EvseSecurityTestsWithRules, verify_invalid_oem_subca2_missing_crl_distribution_points_fails) {
    fs::path path = fs::path("eonti_addon_test_certs/invalid/OEMSub-CA2__BAD_NID103_MissingCRLDistributionPoints.pem");
    if (!fs::exists(path))
        GTEST_SKIP() << "OEMSub-CA2__BAD_NID103_MissingCRLDistributionPoints.pem not found, skipping";

    std::ifstream f(path);
    std::string pem((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    X509Wrapper wrapper(pem, EncodingFormat::PEM);

    const auto findings = check_certificate_profile(wrapper, CaCertificateType::MF);
    EXPECT_TRUE(has_cert_violation(findings))
        << "OEM Sub-CA 2 missing CRL Distribution Points should fail; got:" << dump_findings(findings);
}

TEST_F(EvseSecurityTestsWithRules, verify_invalid_oem_subca2_missing_subject_key_identifier_fails) {
    fs::path path = fs::path("eonti_addon_test_certs/invalid/OEMSub-CA2__BAD_NID82_MissingSubjectKeyIdentifier.pem");
    if (!fs::exists(path))
        GTEST_SKIP() << "OEMSub-CA2__BAD_NID82_MissingSubjectKeyIdentifier.pem not found, skipping";

    std::ifstream f(path);
    std::string pem((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    X509Wrapper wrapper(pem, EncodingFormat::PEM);

    const auto findings = check_certificate_profile(wrapper, CaCertificateType::MF);
    EXPECT_TRUE(has_cert_violation(findings))
        << "OEM Sub-CA 2 missing Subject Key Identifier should fail; got:" << dump_findings(findings);
}

TEST_F(EvseSecurityTestsWithRules, verify_invalid_secc_leaf_unexpected_crl_distribution_points_fails) {
    fs::path path = fs::path("eonti_addon_test_certs/invalid/SECCLeaf__BAD_NID103_UnexpectedCRLDistributionPoints.pem");
    if (!fs::exists(path))
        GTEST_SKIP() << "SECCLeaf__BAD_NID103_UnexpectedCRLDistributionPoints.pem not found, skipping";

    std::ifstream f(path);
    std::string pem((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    X509Wrapper wrapper(pem, EncodingFormat::PEM);

    const auto findings = check_certificate_profile(wrapper, LeafCertificateType::V2G);
    EXPECT_TRUE(has_cert_violation(findings))
        << "SECC Leaf with unexpected CRL Distribution Points should fail; got:" << dump_findings(findings);
}

TEST_F(EvseSecurityTestsWithRules, verify_invalid_secc_leaf_missing_subject_key_identifier_fails) {
    fs::path path = fs::path("eonti_addon_test_certs/invalid/SECCLeaf__BAD_NID82_MissingSubjectKeyIdentifier.pem");
    if (!fs::exists(path))
        GTEST_SKIP() << "SECCLeaf__BAD_NID82_MissingSubjectKeyIdentifier.pem not found, skipping";

    std::ifstream f(path);
    std::string pem((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    X509Wrapper wrapper(pem, EncodingFormat::PEM);

    const auto findings = check_certificate_profile(wrapper, LeafCertificateType::V2G);
    EXPECT_TRUE(has_cert_violation(findings))
        << "SECC Leaf missing Subject Key Identifier should fail; got:" << dump_findings(findings);
}

TEST_F(EvseSecurityTestsWithRules, verify_invalid_v2g_root_ca_missing_subject_key_identifier_fails) {
    fs::path path = fs::path("eonti_addon_test_certs/invalid/V2GRootCA__BAD_NID82_MissingSubjectKeyIdentifier.pem");
    if (!fs::exists(path))
        GTEST_SKIP() << "V2GRootCA__BAD_NID82_MissingSubjectKeyIdentifier.pem not found, skipping";

    std::ifstream f(path);
    std::string pem((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    X509Wrapper wrapper(pem, EncodingFormat::PEM);

    const auto findings = check_certificate_profile(wrapper, CaCertificateType::V2G);
    EXPECT_TRUE(has_cert_violation(findings))
        << "V2G Root CA missing Subject Key Identifier should fail; got:" << dump_findings(findings);
}

TEST_F(EvseSecurityTestsWithRules, verify_invalid_v2g_root_ca_unexpected_authority_key_identifier_fails) {
    fs::path path =
        fs::path("eonti_addon_test_certs/invalid/V2GRootCA__BAD_NID90_UnexpectedAuthorityKeyIdentifier.pem");
    if (!fs::exists(path))
        GTEST_SKIP() << "V2GRootCA__BAD_NID90_UnexpectedAuthorityKeyIdentifier.pem not found, skipping";

    std::ifstream f(path);
    std::string pem((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    X509Wrapper wrapper(pem, EncodingFormat::PEM);

    const auto findings = check_certificate_profile(wrapper, CaCertificateType::V2G);
    EXPECT_TRUE(has_cert_violation(findings))
        << "V2G Root CA with unexpected Authority Key Identifier should fail; got:" << dump_findings(findings);
}
} // namespace evse_security
// FIXME(piet): Add more tests for getRootCertificateHashData (incl. V2GCertificateChain etc.)
