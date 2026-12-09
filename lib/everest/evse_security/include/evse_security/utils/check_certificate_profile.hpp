#include <evse_security/certificate/x509_wrapper.hpp>
#include <evse_security/evse_security.hpp>
#include <openssl/ssl.h>
#include <openssl/x509.h>
#include <string>

#pragma once

#ifndef ENFORCE_CERTIFICATE_RULES
#define ENFORCE_CERTIFICATE_RULES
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

std::vector<Finding> check_certificate_profile(const evse_security::X509Wrapper& wrapper,
                              const std::string& manualCertType = ""); // enforces standards rules
#endif
