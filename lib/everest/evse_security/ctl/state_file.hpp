// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <vector>

#include <evse_security/evse_types.hpp>

namespace evse_security::ctl {

/// A root installed by the sync, remembered so a later CTL version can drop it.
struct InstalledRoot {
    CertificateHashData hash;
    CaCertificateType type;
};

struct State {
    std::uint8_t ctl_version{0};
    std::uint16_t sequence_number{0};
    std::vector<InstalledRoot> installed_roots;
};

/// Read the state file.
///
/// Returns nullopt if the file is absent, unreadable, fails to parse, or has an
/// unknown schema_version. The caller treats nullopt as "first run": install all
/// desired roots, remove nothing, then write a fresh state. Any of those cases
/// is logged inside read_state; there is no error to propagate.
std::optional<State> read_state(const std::filesystem::path& path);

/// Atomic write: 0600 temp file in the same directory, fsync, rename.
///
/// @throws std::runtime_error on I/O failure. The concept (§4) treats a state
///         write failure as recoverable — the next start repeats the sync — so
///         callers should log and continue, not abort the sync.
void write_state(const std::filesystem::path& path, const State& state);

} // namespace evse_security::ctl