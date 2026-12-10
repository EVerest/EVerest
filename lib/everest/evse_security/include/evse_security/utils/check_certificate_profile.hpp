// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <string>
#include <string_view>
#include <vector>

#include <evse_security/certificate/x509_wrapper.hpp>
#include <evse_security/evse_types.hpp>

enum class CertPart {
    Subject,
    Issuer
};

enum class FindingCode {
    // --- cert violations
    rule_critical_extension_missing,
    rule_critical_flag_mismatch,
    rule_required_field_missing,
    rule_required_value_mismatch,
    rule_forbidden_field_present,
    key_usage_required_bit_missing,
    key_usage_forbidden_bit_present,
    basic_constraints_ca_mismatch,
    basic_constraints_path_length_missing,
    basic_constraints_path_length_mismatch,
    basic_constraints_path_length_unexpected,

    // --- profile / tooling errors (error channel, check did not run) ---
    profiles_dir_missing,
    no_profile_for_role,
    profile_open_failed,
    profile_invalid_yaml_root,
    profile_no_stand_section,
    profile_no_stand_rules,
    profile_no_effective_rules,
    basic_constraints_path_length_non_numeric,
    rule_issuer_field_unsupported,
    rule_unknown_field,
    rule_critical_on_non_extension,
    basic_constraints_ca_forbidden_meaningless,
};

struct Finding {
    FindingCode code;            // stable id
    std::string  message;         // human text

    // optional payload
    std::string  field;
    std::string  expected;
    std::string  actual;
    int          key_usage_bit = -1;
};

void set_certificate_profiles_dir(const std::string& dir);

// Enforces the rules of the profile whose header matches (domain_component, role, path_length),
// where role and path_length are derived from the certificate's own basicConstraints and
// self-signed status. An empty domain_component falls back to the cert's own DC.
std::vector<Finding> check_certificate_profile(const evse_security::X509Wrapper& wrapper,
                                                std::string_view domain_component = "");

// Typed overloads: callers pass the certificate type from the install hook; the library
// maps it to the profile-header domain_component.
std::vector<Finding> check_certificate_profile(const evse_security::X509Wrapper& wrapper,
                                                evse_security::CaCertificateType type);
std::vector<Finding> check_certificate_profile(const evse_security::X509Wrapper& wrapper,
                                                evse_security::LeafCertificateType type);

// True for findings that mean "the certificate violates the profile", false for
// findings that mean "the profile check could not fully run".
bool is_cert_violation(FindingCode code);

// Logs every finding at WARN. Returns true if install should proceed.
// In Enforce mode, returns false only when at least one cert-violation finding exists —
// profile/tooling errors never block install.
bool should_proceed_with_install(const std::vector<Finding>& findings,
                                  evse_security::CertificateCheckMode mode);