// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <array>
#include <cstdint>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <gtest/gtest.h>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

#include <evse_security/certificate/x509_wrapper.hpp>
#include <evse_security/utils/evse_filesystem.hpp>

// Private headers of the CTL target, reached relative to tests/
#include "../ctl/load_ctl.hpp"
#include "../ctl/openssl_ASN1_ctl.hpp"

// static: the base test file defines a global read_file_to_string, and both end up in one executable
static std::string read_file_to_string(const fs::path filepath) {
    fsstd::ifstream t(filepath.string());
    std::stringstream buffer;
    buffer << t.rdbuf();
    return buffer.str();
}

namespace evse_security {

/// GeneralizedTime string for "now + offset_days", so the tests do not expire
static std::string generalized_time_from_now(int offset_days) {
    const std::time_t t = std::time(nullptr) + static_cast<std::time_t>(offset_days) * 24 * 60 * 60;
    std::tm tm_utc{};
    gmtime_r(&t, &tm_utc);
    std::array<char, 16> buffer{};
    std::strftime(buffer.data(), buffer.size(), "%Y%m%d%H%M%S", &tm_utc);
    return std::string(buffer.data()) + "Z";
}

/// Build a one-root TrustList. Empty `nb` / `na` default to [now - 30 days, now + 365 days].
static ctl::TrustList make_ctl(const X509Wrapper& cert, CaCertificateType type = CaCertificateType::V2G,
                               ctl::Status status = ctl::Status::Active, std::uint8_t version = 1,
                               std::uint16_t seq = 1, const std::string& nb = "", const std::string& na = "") {
    ctl::TrustList tl;
    tl.ctl_version = version;
    tl.sequence_number = seq;
    tl.not_before = *ctl::GeneralizedTime::parse(nb.empty() ? generalized_time_from_now(-30) : nb);
    tl.not_after = *ctl::GeneralizedTime::parse(na.empty() ? generalized_time_from_now(365) : na);
    tl.roots.push_back(ctl::RootCertificate{type, status, X509Wrapper(cert)});
    return tl;
}

class CtlTests : public ::testing::Test {
protected:
    // A CA certificate to put into the trust lists
    std::unique_ptr<X509Wrapper> cert;

    void SetUp() override {
        fs::remove_all("certs");
        std::system("./generate_test_certs.sh");

        cert = std::make_unique<X509Wrapper>(read_file_to_string("certs/ca/v2g/V2G_ROOT_CA.pem"), EncodingFormat::PEM);
    }

    void TearDown() override {
        fs::remove_all("certs");
    }
};

// ---------------------------------------------------------------------------
//  Tests that need no certificates
// ---------------------------------------------------------------------------

TEST(CtlGeneralizedTime, parse_accepts_valid) {
    auto t = ctl::GeneralizedTime::parse("20240101123045Z");
    ASSERT_TRUE(t.has_value());
    ASSERT_EQ(t->value, "20240101123045Z");
}

TEST(CtlGeneralizedTime, parse_rejects_bad_format) {
    ASSERT_FALSE(ctl::GeneralizedTime::parse("").has_value());
    ASSERT_FALSE(ctl::GeneralizedTime::parse("20240101123045").has_value());
    ASSERT_FALSE(ctl::GeneralizedTime::parse("2024-01-01T12:30:45Z").has_value());
    ASSERT_FALSE(ctl::GeneralizedTime::parse("2024010112304AZ").has_value());
    ASSERT_FALSE(ctl::GeneralizedTime::parse("2024010112304Z").has_value());
}

TEST(CtlTrustList, is_newer_enforces_strict_monotonicity) {
    ASSERT_TRUE(ctl::is_newer(1, 2));
    ASSERT_FALSE(ctl::is_newer(2, 2));
    ASSERT_FALSE(ctl::is_newer(2, 1));
}

TEST(CtlDecode, rejects_empty_input) {
    ASSERT_THROW(ctl::decode_der(nullptr, 0), std::runtime_error);
    std::vector<std::uint8_t> empty;
    ASSERT_THROW(ctl::decode_der(empty), std::runtime_error);
}

TEST(CtlDecode, rejects_garbage) {
    std::vector<std::uint8_t> garbage{0xDE, 0xAD, 0xBE, 0xEF};
    ASSERT_THROW(ctl::decode_der(garbage), std::runtime_error);
}

// ---------------------------------------------------------------------------
//  validate()
// ---------------------------------------------------------------------------

TEST_F(CtlTests, validate_accepts_well_formed) {
    auto tl = make_ctl(*cert);
    ASSERT_EQ(ctl::validate(tl), ctl::ValidationError::None);
}

TEST_F(CtlTests, validate_rejects_bad_not_before) {
    auto tl = make_ctl(*cert);
    tl.not_before.value = "garbage";
    ASSERT_EQ(ctl::validate(tl), ctl::ValidationError::BadNotBefore);
}

TEST_F(CtlTests, validate_rejects_bad_not_after) {
    auto tl = make_ctl(*cert);
    tl.not_after.value = "2024";
    ASSERT_EQ(ctl::validate(tl), ctl::ValidationError::BadNotAfter);
}

TEST_F(CtlTests, validate_rejects_inverted_validity) {
    auto tl = make_ctl(*cert, CaCertificateType::V2G, ctl::Status::Active, 1, 1, "20250101000000Z", "20240101000000Z");
    ASSERT_EQ(ctl::validate(tl), ctl::ValidationError::ValidityInverted);
}

TEST_F(CtlTests, validate_rejects_equal_validity) {
    auto tl = make_ctl(*cert, CaCertificateType::V2G, ctl::Status::Active, 1, 1, "20240101000000Z", "20240101000000Z");
    ASSERT_EQ(ctl::validate(tl), ctl::ValidationError::ValidityInverted);
}

// ---------------------------------------------------------------------------
//  encode / decode
// ---------------------------------------------------------------------------

TEST_F(CtlTests, roundtrip_preserves_all_fields) {
    auto tl = make_ctl(*cert, CaCertificateType::MO, ctl::Status::Warning, 3, 42);

    std::vector<std::uint8_t> der = ctl::encode_der(tl);
    ASSERT_FALSE(der.empty());

    ctl::TrustList decoded = ctl::decode_der(der);

    ASSERT_EQ(decoded.ctl_version, 3u);
    ASSERT_EQ(decoded.sequence_number, 42u);
    ASSERT_EQ(decoded.not_before.value, tl.not_before.value);
    ASSERT_EQ(decoded.not_after.value, tl.not_after.value);
    ASSERT_EQ(decoded.roots.size(), 1u);
    ASSERT_EQ(decoded.roots[0].type, CaCertificateType::MO);
    ASSERT_EQ(decoded.roots[0].status, ctl::Status::Warning);
    ASSERT_TRUE(decoded.roots[0].cert == *cert);
}

TEST_F(CtlTests, roundtrip_preserves_multiple_roots) {
    ctl::TrustList tl = make_ctl(*cert);
    tl.roots.clear();
    tl.roots.push_back({CaCertificateType::V2G, ctl::Status::Active, X509Wrapper(*cert)});
    tl.roots.push_back({CaCertificateType::MO, ctl::Status::Warning, X509Wrapper(*cert)});
    tl.roots.push_back({CaCertificateType::CSMS, ctl::Status::Deprecated, X509Wrapper(*cert)});
    tl.roots.push_back({CaCertificateType::MF, ctl::Status::Active, X509Wrapper(*cert)});

    auto decoded = ctl::decode_der(ctl::encode_der(tl));

    ASSERT_EQ(decoded.roots.size(), 4u);
    ASSERT_EQ(decoded.roots[0].type, CaCertificateType::V2G);
    ASSERT_EQ(decoded.roots[1].type, CaCertificateType::MO);
    ASSERT_EQ(decoded.roots[2].type, CaCertificateType::CSMS);
    ASSERT_EQ(decoded.roots[3].type, CaCertificateType::MF);
    ASSERT_EQ(decoded.roots[0].status, ctl::Status::Active);
    ASSERT_EQ(decoded.roots[1].status, ctl::Status::Warning);
    ASSERT_EQ(decoded.roots[2].status, ctl::Status::Deprecated);
    ASSERT_EQ(decoded.roots[3].status, ctl::Status::Active);
}

TEST_F(CtlTests, decode_rejects_trailing_bytes) {
    auto tl = make_ctl(*cert);
    auto der = ctl::encode_der(tl);
    der.push_back(0x00);
    ASSERT_THROW(ctl::decode_der(der), std::runtime_error);
}

} // namespace evse_security