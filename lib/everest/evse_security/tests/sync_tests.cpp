// SPDX-License-Identifier: Apache-2.0
#include <gtest/gtest.h>

#include <evse_security/evse_security.hpp>
#include <evse_security/evse_types.hpp>

#include <ctl/load_ctl.hpp>
#include <ctl/openssl_ASN1_ctl.hpp>
#include <ctl/state_file.hpp>
#include <ctl/sync.hpp>

#include <unistd.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <string>
#include <system_error>
#include <vector>

namespace {

namespace fs = std::filesystem;

using evse_security::CaCertificateType;
using evse_security::CertificateType;
using evse_security::DeleteCertificateResult;
using evse_security::EvseSecurity;
using evse_security::FilePaths;
using evse_security::GetInstalledCertificatesResult;
using evse_security::InstallCertificateResult;

using evse_security::ctl::RefusalReason;
using evse_security::ctl::SyncResult;
using evse_security::ctl::TrustList;

// Files are copied by tests/CMakeLists.txt into <build>/.../tests/CTL/,
// and ctest sets WORKING_DIRECTORY to <build>/.../tests. So relative
// "CTL/<name>.der" resolves correctly under ctest.
std::vector<std::uint8_t> read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in) throw std::runtime_error("cannot open " + p.string());
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

TrustList load_ctl_fixture(const char* name) {
    return evse_security::ctl::decode_der(read_file(fs::path{"CTL"} / name));
}

std::string unique_id() {
    static std::atomic<unsigned> ctr{0};
    return std::to_string(::getpid()) + "_" + std::to_string(ctr.fetch_add(1));
}

bool store_contains(const GetInstalledCertificatesResult& r,
                    const evse_security::CertificateHashData& h) {
    for (const auto& chain : r.certificate_hash_data_chain) {
        if (chain.certificate_hash_data == h) return true;
    }
    return false;
}

std::vector<CertificateType> all_ca_types() {
    return {
        CertificateType::V2GRootCertificate,
        CertificateType::MORootCertificate,
        CertificateType::MFRootCertificate,
        CertificateType::CSMSRootCertificate,
    };
}

class SyncTests : public ::testing::Test {
protected:
    fs::path tmp_root_;
    fs::path state_path_;
    std::unique_ptr<EvseSecurity> security_;

    void SetUp() override {
        if (!fs::exists("CTL/CTL-S1.der")) {
            GTEST_SKIP() << "CTL fixtures missing — run under ctest, or from build/.../tests/";
            return;
        }

        tmp_root_ = fs::temp_directory_path() / ("evse_ctl_test_" + unique_id());
        fs::create_directories(tmp_root_);

        FilePaths fp;
        fp.v2g_ca_bundle  = empty_file(tmp_root_ / "v2g_ca.pem");
        fp.mf_ca_bundle   = empty_file(tmp_root_ / "mf_ca.pem");
        fp.mo_ca_bundle   = empty_file(tmp_root_ / "mo_ca.pem");
        fp.csms_ca_bundle = empty_file(tmp_root_ / "csms_ca.pem");

        fp.directories.csms_leaf_cert_directory = make_dir(tmp_root_ / "csms_leaf");
        fp.directories.csms_leaf_key_directory  = fp.directories.csms_leaf_cert_directory;
        fp.directories.secc_leaf_cert_directory = make_dir(tmp_root_ / "secc_leaf");
        fp.directories.secc_leaf_key_directory  = fp.directories.secc_leaf_cert_directory;

        state_path_ = tmp_root_ / "ctl.state";
        security_ = std::make_unique<EvseSecurity>(fp);
    }

    void TearDown() override {
        security_.reset();
        if (tmp_root_.empty()) return;
        std::error_code ec;
        fs::remove_all(tmp_root_, ec);
    }

private:
    static fs::path empty_file(const fs::path& p) {
        std::ofstream(p).close();
        return p;
    }
    static fs::path make_dir(const fs::path& p) {
        fs::create_directories(p);
        return p;
    }
};

} // namespace

// Test 0 — sanity: DER→PEM→install→hash→delete round-trip must work before
// the sync tests can mean anything. If this fails, the state-file design
// (which records hashes from get_certificate_hash_data) has no leg.
TEST_F(SyncTests, round_trip_install_then_delete_by_hash) {
    auto ctl = load_ctl_fixture("CTL-S1.der");
    ASSERT_GE(ctl.roots.size(), 1u) << "S1 fixture should contain at least one root";

    const auto& root = ctl.roots.front();
    const auto hash = root.cert.get_certificate_hash_data();

    const auto pem = evse_security::ctl::encode_pem(root.cert.get());
    ASSERT_EQ(security_->install_ca_certificate(pem, root.type), InstallCertificateResult::Accepted);

    ASSERT_TRUE(store_contains(security_->get_installed_certificates(all_ca_types()), hash))
        << "installed root not findable by hash";

    ASSERT_EQ(security_->delete_certificate(hash).result, DeleteCertificateResult::Accepted);
    ASSERT_FALSE(store_contains(security_->get_installed_certificates(all_ca_types()), hash))
        << "deleted root still present";
}

// Test 1 — first import installs every active root and writes state.
TEST_F(SyncTests, first_import_writes_state_and_installs_roots) {
    const auto ctl = load_ctl_fixture("CTL-S1.der");
    ASSERT_GE(ctl.roots.size(), 1u);

    const auto r = evse_security::ctl::sync(*security_, "CTL/CTL-S1.der", state_path_);

    ASSERT_EQ(r.outcome, SyncResult::Outcome::Applied);
    ASSERT_EQ(r.roots_installed, ctl.roots.size());
    ASSERT_EQ(r.roots_removed, 0u);
    ASSERT_TRUE(fs::exists(state_path_));

    const auto st = evse_security::ctl::read_state(state_path_);
    ASSERT_TRUE(st.has_value());
    ASSERT_EQ(st->sequence_number, ctl.sequence_number);
    ASSERT_EQ(st->ctl_version, ctl.ctl_version);
    ASSERT_EQ(st->installed_roots.size(), ctl.roots.size());
}

// Test 2 — re-applying the same sequence number is a no-op.
TEST_F(SyncTests, same_sequence_is_already_applied) {
    ASSERT_EQ(evse_security::ctl::sync(*security_, "CTL/CTL-S1.der", state_path_).outcome,
              SyncResult::Outcome::Applied);

    const auto r = evse_security::ctl::sync(*security_, "CTL/CTL-S1.der", state_path_);
    ASSERT_EQ(r.outcome, SyncResult::Outcome::AlreadyApplied);
    ASSERT_EQ(r.roots_installed, 0u);
    ASSERT_EQ(r.roots_removed, 0u);
}

// Test 3 — a newer CTL that drops a root removes it from the store.
TEST_F(SyncTests, newer_ctl_removes_dropped_root) {
    const auto s1 = load_ctl_fixture("CTL-S1.der");
    const auto s2 = load_ctl_fixture("CTL-S2-absent.der");
    ASSERT_GT(s2.sequence_number, s1.sequence_number) << "fixture ordering broken";

    ASSERT_EQ(evse_security::ctl::sync(*security_, "CTL/CTL-S1.der", state_path_).outcome,
              SyncResult::Outcome::Applied);

    const auto r = evse_security::ctl::sync(*security_, "CTL/CTL-S2-absent.der", state_path_);
    ASSERT_EQ(r.outcome, SyncResult::Outcome::Applied);
    ASSERT_GT(r.roots_removed, 0u) << "S2-absent should drop at least one root";
}

// Test 3b — a root marked deprecated in a newer CTL is also removed.
// Separate from 3 because the code path differs (status filter vs absent entry).
TEST_F(SyncTests, deprecated_root_is_removed) {
    ASSERT_EQ(evse_security::ctl::sync(*security_, "CTL/CTL-S1.der", state_path_).outcome,
              SyncResult::Outcome::Applied);

    const auto r = evse_security::ctl::sync(*security_, "CTL/CTL-S2-deprecated.der", state_path_);
    ASSERT_EQ(r.outcome, SyncResult::Outcome::Applied);
    ASSERT_GT(r.roots_removed, 0u) << "deprecated root should be removed";
}

// Test 4 — an older CTL is refused, store and state untouched.
TEST_F(SyncTests, older_sequence_is_refused) {
    const auto s1 = load_ctl_fixture("CTL-S1.der");
    const auto s3 = load_ctl_fixture("CTL-S3.der");
    ASSERT_GT(s3.sequence_number, s1.sequence_number) << "fixture ordering broken";

    ASSERT_EQ(evse_security::ctl::sync(*security_, "CTL/CTL-S3.der", state_path_).outcome,
              SyncResult::Outcome::Applied);

    const auto r = evse_security::ctl::sync(*security_, "CTL/CTL-S1.der", state_path_);
    ASSERT_EQ(r.outcome, SyncResult::Outcome::Refused);
    ASSERT_EQ(r.refusals.size(), 1u);
    ASSERT_EQ(r.refusals[0].reason, RefusalReason::OlderThanRecorded);
}

// Test 5 — a root deleted out-of-band stays deleted until the next CTL version.
TEST_F(SyncTests, manual_delete_survives_restart_same_version) {
    const auto s1 = load_ctl_fixture("CTL-S1.der");
    ASSERT_GE(s1.roots.size(), 1u);

    ASSERT_EQ(evse_security::ctl::sync(*security_, "CTL/CTL-S1.der", state_path_).outcome,
              SyncResult::Outcome::Applied);

    const auto target = s1.roots.front().cert.get_certificate_hash_data();
    ASSERT_EQ(security_->delete_certificate(target).result, DeleteCertificateResult::Accepted);

    // Re-applying the same sequence number must be a no-op, not a re-install.
    const auto r2 = evse_security::ctl::sync(*security_, "CTL/CTL-S1.der", state_path_);
    ASSERT_EQ(r2.outcome, SyncResult::Outcome::AlreadyApplied);
    ASSERT_EQ(r2.roots_installed, 0u);

    ASSERT_FALSE(store_contains(security_->get_installed_certificates(all_ca_types()), target))
        << "deleted root was unexpectedly re-installed";
}

// Test 6 — an expired CTL is refused; no state is written.
TEST_F(SyncTests, expired_ctl_is_refused) {
    const auto expired = load_ctl_fixture("CTL-S3-expired.der");
    ASSERT_EQ(evse_security::ctl::validate(expired),
              evse_security::ctl::ValidationError::OutsideValidity)
        << "fixture isn't actually expired — check not_after in CTL-S3-expired.der";

    const auto r = evse_security::ctl::sync(*security_, "CTL/CTL-S3-expired.der", state_path_);
    ASSERT_EQ(r.outcome, SyncResult::Outcome::Refused);
    ASSERT_EQ(r.refusals.size(), 1u);
    ASSERT_EQ(r.refusals[0].reason, RefusalReason::OutsideValidity);
    ASSERT_FALSE(fs::exists(state_path_)) << "state must not be written on refusal";
}

// Test 7 — if the state file is lost, the sync installs but cannot remove.
TEST_F(SyncTests, lost_state_file_installs_without_removals) {
    ASSERT_EQ(evse_security::ctl::sync(*security_, "CTL/CTL-S1.der", state_path_).outcome,
              SyncResult::Outcome::Applied);
    ASSERT_TRUE(fs::exists(state_path_));

    fs::remove(state_path_);

    // S2-absent would normally remove a root; without state there's nothing
    // recorded to remove, so this pass must be install-only.
    const auto r = evse_security::ctl::sync(*security_, "CTL/CTL-S2-absent.der", state_path_);
    ASSERT_EQ(r.outcome, SyncResult::Outcome::Applied);
    ASSERT_EQ(r.roots_removed, 0u) << "no state → no removals";
    ASSERT_TRUE(fs::exists(state_path_)) << "state should be recreated";
}