// SPDX-License-Identifier: Apache-2.0
#include <ctl/load_ctl.hpp>

#include <cctype>
#include <cstdio>
#include <ctime>

namespace evse_security::ctl {

namespace {

// Current UTC as "YYYYMMDDHHMMSSZ", same format and length as GeneralizedTime.
// Lexicographic comparison against not_before / not_after is chronological.
std::string utc_now_generalized() noexcept {
    const std::time_t t = std::time(nullptr);
    if (t == static_cast<std::time_t>(-1)) return {};
    std::tm tm{};
    if (gmtime_r(&t, &tm) == nullptr) return {};
    char buf[16] = {};
    std::snprintf(buf, sizeof buf, "%04d%02d%02d%02d%02d%02dZ",
                  tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
                  tm.tm_hour, tm.tm_min, tm.tm_sec);
    return buf;
}

} // namespace

std::optional<GeneralizedTime> GeneralizedTime::parse(std::string_view s) {
    if (s.size() != 15 || s.back() != 'Z') {
        return std::nullopt;
    }
    for (char c : s.substr(0, 14)) {
        if (!std::isdigit(static_cast<unsigned char>(c))) {
            return std::nullopt;
        }
    }
    return GeneralizedTime{std::string{s}};
}

ValidationError validate(const TrustList& ctl) noexcept {
    if (ctl.ctl_version > 255)
        return ValidationError::VersionOutOfRange;
    if (ctl.sequence_number > 65535)
        return ValidationError::SequenceOutOfRange;
    if (!GeneralizedTime::parse(ctl.not_before.value))
        return ValidationError::BadNotBefore;
    if (!GeneralizedTime::parse(ctl.not_after.value))
        return ValidationError::BadNotAfter;
    if (!(ctl.not_before < ctl.not_after))
        return ValidationError::ValidityInverted;

    const auto now = utc_now_generalized();
    if (!now.empty() && (now < ctl.not_before.value || now > ctl.not_after.value))
        return ValidationError::OutsideValidity;

    for (const auto& r : ctl.roots) {
        switch (r.status) {
        case Status::Active:
        case Status::Warning:
        case Status::Deprecated:
            break;
        default:
            return ValidationError::BadStatus;
        }
    }
    return ValidationError::None;
}

bool is_newer(std::uint16_t previous, std::uint16_t candidate) noexcept {
    return candidate > previous;
}

const char* to_string(ValidationError e) noexcept {
    switch (e) {
    case ValidationError::None:
        return "ok";
    case ValidationError::OutsideValidity:
        return "CTL is not valid at the current time";
    case ValidationError::VersionOutOfRange:
        return "ctlVersion out of range (0..255)";
    case ValidationError::SequenceOutOfRange:
        return "sequenceNumber out of range (0..65535)";
    case ValidationError::BadNotBefore:
        return "notBefore is not YYYYMMDDHHMMSSZ";
    case ValidationError::BadNotAfter:
        return "notAfter is not YYYYMMDDHHMMSSZ";
    case ValidationError::ValidityInverted:
        return "notBefore >= notAfter";
    case ValidationError::BadStatus:
        return "unknown ctlStatus";
    }
    return "unknown";
}

} // namespace evse_security::ctl