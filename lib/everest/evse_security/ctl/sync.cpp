// SPDX-License-Identifier: Apache-2.0
#include <ctl/sync.hpp>

#include <ctl/openssl_ASN1_ctl.hpp>
#include <ctl/load_ctl.hpp>
#include <ctl/state_file.hpp>

#include <everest/logging.hpp>

#include <evse_security/certificate/x509_wrapper.hpp>
#include <evse_security/evse_security.hpp>

#include <algorithm>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <stdexcept>
#include <string>
#include <vector>

namespace evse_security::ctl {
namespace {


std::vector<std::uint8_t> read_file(const std::filesystem::path& p) {
    std::ifstream in(p, std::ios::binary);
    if (!in) throw std::runtime_error("cannot open CTL file: " + p.string());
    return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

} // namespace

SyncResult sync(EvseSecurity& security, const std::filesystem::path& ctl_file,
                const std::filesystem::path& state_file) {
    SyncResult result;

    // 1. Decode
    TrustList ctl;
    try {
        ctl = decode_der(read_file(ctl_file));
        result.sequence_number = ctl.sequence_number;
    } catch (const std::exception& e) {
        EVLOG_error << "CTL: decode failed: " << e.what();
        result.outcome = SyncResult::Outcome::Refused;
        result.refusals.push_back({RefusalReason::ParseError, {}});
        return result;
    }

    // 2. Validate
    if (const auto err = validate(ctl); err != ValidationError::None) {
        EVLOG_error << "CTL: validation failed: " << to_string(err);
        result.outcome = SyncResult::Outcome::Refused;
        result.refusals.push_back({err == ValidationError::OutsideValidity ? RefusalReason::OutsideValidity
                                                                         : RefusalReason::ParseError,
                                   {}});
        return result;
    }

    // 3. Sequence gate
    auto state = read_state(state_file);
    if (state) {
        if (ctl.sequence_number == state->sequence_number) {
            result.outcome = SyncResult::Outcome::AlreadyApplied;
            return result;
        }
        if (!is_newer(state->sequence_number, ctl.sequence_number)) {
            result.outcome = SyncResult::Outcome::Refused;
            result.refusals.push_back({RefusalReason::OlderThanRecorded, {}});
            return result;
        }
    }

    struct Desired {
        const RootCertificate* root;
        CertificateHashData hash;
        CaCertificateType type;
    };
    std::vector<Desired> desired;
    for (const auto& r : ctl.roots) {
        if (r.status == Status::Deprecated) continue;
        desired.push_back({&r, r.cert.get_certificate_hash_data(), r.type});
    }

    auto in_desired = [&](const InstalledRoot& rec) {
        return std::any_of(desired.begin(), desired.end(), [&](const Desired& d) {
            return d.type == rec.type && d.hash == rec.hash;
        });
    };
    auto in_recorded = [&](const Desired& d) {
        return state && std::any_of(state->installed_roots.begin(), state->installed_roots.end(),
                                    [&](const InstalledRoot& rec) {
                                        return rec.type == d.type && rec.hash == d.hash;
                                    });
    };

    // 5. Removals: recorded roots no longer in desired
    if (state) {
        for (const auto& rec : state->installed_roots) {
            if (in_desired(rec)) continue;
            const auto del = security.delete_certificate(rec.hash);
            if (del.result == DeleteCertificateResult::Accepted) ++result.roots_removed;
        }
    }

    // 6. Installs: desired roots not already recorded
    std::vector<InstalledRoot> recorded;
    if (state) {
        for (const auto& rec : state->installed_roots)
            if (in_desired(rec)) recorded.push_back(rec);
    }

    for (const auto& d : desired) {
        if (in_recorded(d)) continue;
        if (!d.root->cert.is_ca()) {
            result.refusals.push_back({RefusalReason::RootNotCA, {}});
            continue;
        }
        if (d.root->cert.get_valid_to() <= 0) {
            result.refusals.push_back({RefusalReason::RootExpired, {}});
            continue;
        }

        const auto pem = encode_pem(d.root->cert.get());
        switch (security.install_ca_certificate(pem, d.type)) {
        case InstallCertificateResult::Accepted:
            ++result.roots_installed;
            recorded.push_back({d.hash, d.type});
            break;
        case InstallCertificateResult::CertificateStoreMaxLengthExceeded:
            result.refusals.push_back({RefusalReason::StoreLimitReached, {}});
            break;
        default:
            result.refusals.push_back({RefusalReason::InstallFailed, {}});
            break;
        }
    }

    // 7. State
    try {
        write_state(state_file, {ctl.ctl_version, ctl.sequence_number, std::move(recorded)});
    } catch (const std::exception& e) {
        EVLOG_error << "CTL: state file not written: " << e.what();
    }

    result.outcome = SyncResult::Outcome::Applied;
    return result;
}

} // namespace evse_security::ctl