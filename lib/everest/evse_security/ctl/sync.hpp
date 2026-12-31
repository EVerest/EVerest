// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace evse_security {
class EvseSecurity;
}

namespace evse_security::ctl {

/// Why a CTL, or a single root inside it, was not applied.
enum class RefusalReason {
    ParseError,          ///< CTL could not be decoded
    OutsideValidity,     ///< CTL is not valid at the current time
    OlderThanRecorded,   ///< CTL sequence number is lower than the recorded one
    RootExpired,         ///< root certificate is expired
    RootNotCA,           ///< certificate is not a CA
    StoreLimitReached,   ///< cert store refused the install (limit)
    InstallFailed,       ///< install rejected for a reason not otherwise modelled
};

/// A single refusal. `subject` is empty for CTL-level refusals
/// and holds the root's subject for per-root refusals.
struct Refusal {
    RefusalReason reason;
    std::string subject;
};

struct SyncResult {
    enum class Outcome {
        Applied,        ///< CTL was applied (possibly with per-root refusals)
        AlreadyApplied, ///< same sequence number was already applied, nothing done
        Refused,        ///< whole CTL refused, see `refusals`
    };

    Outcome outcome{Outcome::AlreadyApplied};
    std::optional<std::uint64_t> sequence_number; ///< of the CTL, if it could be parsed
    std::size_t roots_installed{0};
    std::size_t roots_removed{0};
    std::vector<Refusal> refusals;
};

/// Import the CTL in `ctl_file` into the cert store of `security` and keep it
/// in sync across CTL versions. `state_file` records the applied sequence number
/// and the roots installed by the sync.
///
/// Rules:
///  - a CTL sequence number is applied only once
///  - only roots installed by the sync itself are ever removed
///  - the CSMS is authoritative: a deleted root stays deleted until the next CTL version
///  - an older CTL than the recorded one is refused
///
/// Trust assumption: `ctl_file` is validated upstream before this call, and the
/// path must not be writable by unprivileged processes. No signature check is done here.
SyncResult sync(EvseSecurity& security, const std::filesystem::path& ctl_file,
                const std::filesystem::path& state_file);

} // namespace evse_security::ctl