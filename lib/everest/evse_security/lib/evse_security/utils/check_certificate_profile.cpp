// SPDX-License-Identifier: Apache-2.0
// Copyright Contributors to the EVerest Project.

#include <algorithm>
#include <cctype>
#include <everest/logging.hpp>
#include <evse_security/certificate/x509_wrapper.hpp>
#include <evse_security/utils/check_certificate_profile.hpp>
#include <filesystem>
#include <fstream>
#include <optional>
#include <ryml.hpp>
#include <ryml_std.hpp>
#include <string>
#include <vector>



namespace {

using evse_security::BasicConstraints;
using evse_security::EllipticCurve;
using evse_security::KeyUsage;
using evse_security::CaCertificateType;
using evse_security::LeafCertificateType;

// find_child() returns an invalid node if the key is absent; has_val()/has_key()
// assert on such nodes, so guard with readable() first.
inline std::string node_val(ryml::ConstNodeRef n) {
    if (!n.readable())
        return {};
    if (!n.has_val() || n.val().str == nullptr)
        return {};
    return std::string(n.val().str, n.val().len);
}

inline std::string node_key(ryml::ConstNodeRef n) {
    if (!n.readable())
        return {};
    if (!n.has_key() || n.key().str == nullptr)
        return {};
    return std::string(n.key().str, n.key().len);
}

inline std::string to_lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

inline bool parse_bool(const std::string& s, bool default_v) {
    if (s.empty())
        return default_v;
    std::string v = to_lower(s);
    if (v == "true" || v == "1" || v == "yes" || v == "on")
        return true;
    if (v == "false" || v == "0" || v == "no" || v == "off")
        return false;
    return default_v;
}

enum class Presence {
    Required,
    Optional,
    Forbidden
};

inline std::optional<Presence> parse_presence(const std::string& s) {
    if (s.empty())
        return std::nullopt;
    std::string v = to_lower(s);
    if (v == "required" || v == "must")
        return Presence::Required;
    if (v == "optional" || v == "may")
        return Presence::Optional;
    if (v == "forbidden" || v == "must_not")
        return Presence::Forbidden;
    if (v == "true" || v == "1" || v == "yes")
        return Presence::Required;
    if (v == "false" || v == "0" || v == "no")
        return Presence::Forbidden;
    return std::nullopt;
}

inline bool is_issuer_target(const std::string& t) {
    std::string v = to_lower(t);
    return v == "issuer" || v == "issuer_cert" || v == "issuercertificate";
}

inline bool is_extension_field(const std::string& field) {
    return field == "basicConstraints" || field == "keyUsage" || field == "extendedKeyUsage" ||
           field == "subjectKeyIdentifier" || field == "authorityKeyIdentifier" ||
           field == "crlDistributionPointName" || field == "crlDistributionPoints" || field == "certificatePolicies" ||
           field == "authorityInfoAccessMethod";
}

inline void parse_stand_rule(ryml::ConstNodeRef ruleNode, std::string& field, std::string& mustExist,
                             std::string& critical, std::string& val, std::string& target) {
    field.clear();
    mustExist.clear();
    critical.clear();
    val.clear();
    target.clear();

    for (auto child : ruleNode.children()) {
        std::string k = node_key(child);
        std::string v = node_val(child);

        if (k == "field" || k == "field_name" || k == "name" || k == "key") {
            field = v;
        } else if (k == "mustExist" || k == "must" || k == "required") {
            mustExist = v;
        } else if (k == "critical") {
            critical = v;
        } else if (k == "val" || k == "value" || k == "expected") {
            val = v;
        } else if (k == "target") {
            target = v;
        } else if (field.empty()) {
            field = k;
            if (child.is_map()) {
                for (auto attr : child.children()) {
                    std::string ak = node_key(attr);
                    std::string av = node_val(attr);
                    if (ak == "mustExist" || ak == "must" || ak == "required") {
                        mustExist = av;
                    } else if (ak == "critical") {
                        critical = av;
                    } else if (ak == "val" || ak == "value" || ak == "expected") {
                        val = av;
                    } else if (ak == "target") {
                        target = av;
                    }
                }
            } else if (!v.empty()) {
                val = v;
            }
        }
    }
}

struct ProfileHeader {
    std::filesystem::path path;
    std::string domain_component;
    std::string role;
    std::optional<int> path_length;
    std::string standard;
    std::string version;
    std::string usage;
};

bool load_profile_header(const std::filesystem::path& p, ProfileHeader& out, bool& is_profile, std::string& err) {
    is_profile = false;
    out = ProfileHeader{};
    err.clear();

    std::ifstream f(p, std::ios::binary);
    if (!f.is_open()) {
        err = "cannot open file";
        return false;
    }
    std::string content((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (f.bad()) {
        err = "I/O error while reading profile";
        return false;
    }

    try {
        ryml::Tree t = ryml::parse_in_arena(ryml::to_csubstr(content));

        if (!t.rootref().readable()) {
            err = "invalid YAML root";
            return false;
        }

        ryml::NodeRef header = t.rootref().find_child("header");
        if (!header.readable()) {
            return true;
        }
        if (!header.is_map()) {
            err = "header is not a mapping";
            return false;
        }

        out.path = p;
        out.domain_component = node_val(header.find_child("domain_component"));
        out.role = node_val(header.find_child("role"));
        out.standard = node_val(header.find_child("standard"));
        out.version = node_val(header.find_child("version"));
        out.usage = node_val(header.find_child("usage"));

        ryml::NodeRef path_node = header.find_child("path_length");
        if (path_node.readable()) {
            const std::string raw = node_val(path_node);
            try {
                size_t consumed = 0;
                const int v = std::stoi(raw, &consumed);
                if (consumed != raw.size()) {
                    err = "header.path_length '" + raw + "' is not a plain integer";
                    return false;
                }
                out.path_length = v;
            } catch (...) {
                err = "header.path_length '" + raw + "' is not an integer";
                return false;
            }
        } else {
            out.path_length = std::nullopt;
        }

        if (out.domain_component.empty()) {
            err = "header.domain_component missing";
            return false;
        }
        if (out.role.empty()) {
            err = "header.role missing";
            return false;
        }
        if (out.role != "root" && out.role != "sub_ca" && out.role != "leaf") {
            err = "header.role '" + out.role + "' is not one of root|sub_ca|leaf";
            return false;
        }
        if (out.role == "sub_ca" && !out.path_length.has_value()) {
            err = "sub_ca profile must specify header.path_length";
            return false;
        }
        if (out.role != "sub_ca" && out.path_length.has_value()) {
            err = "header.path_length is only valid for role: sub_ca";
            return false;
        }

        is_profile = true;

        if (out.standard.empty()) {
            EVLOG_warning << "Profile " << p << " has no header.standard";
        }
        if (out.version.empty()) {
            EVLOG_warning << "Profile " << p << " has no header.version";
        }
        if (out.usage.empty()) {
            EVLOG_warning << "Profile " << p << " has no header.usage";
        }
        return true;
    } catch (const std::exception& e) {
        err = std::string("YAML parse error: ") + e.what();
        return false;
    } catch (...) {
        err = "YAML parse aborted";
        return false;
    }
}

enum class FieldResolve {
    Value,
    SkipIssuer,
    Unknown,
};

FieldResolve resolve_field(const evse_security::X509Wrapper& w, const std::string& field, bool is_issuer,
                           std::string& out) {
    if (field == "commonName") {
        out = is_issuer ? w.get_issuer_common_name() : w.get_common_name();
        return FieldResolve::Value;
    }
    if (field == "domainComponent") {
        out = is_issuer ? w.get_issuer_domain_component() : w.get_domain_component();
        return FieldResolve::Value;
    }
    if (field == "organization") {
        out = is_issuer ? w.get_issuer_organization() : w.get_organization();
        return FieldResolve::Value;
    }
    if (field == "organizationalUnit") {
        out = is_issuer ? w.get_issuer_organizational_unit() : w.get_organizational_unit();
        return FieldResolve::Value;
    }
    if (field == "country") {
        out = is_issuer ? w.get_issuer_country() : w.get_country();
        return FieldResolve::Value;
    }
    if (field == "state") {
        out = is_issuer ? w.get_issuer_state() : w.get_state();
        return FieldResolve::Value;
    }
    if (field == "locality") {
        out = is_issuer ? w.get_issuer_locality() : w.get_locality();
        return FieldResolve::Value;
    }
    if (field == "serialNumber") {
        if (is_issuer)
            return FieldResolve::SkipIssuer;
        out = w.get_serial_number();
        return FieldResolve::Value;
    }
    if (field == "crlDistributionPointName" || field == "crlDistributionPoints") {
        out = w.get_crl_distribution_points();
        return FieldResolve::Value;
    }

    if (field == "issuerNameHash") {
        out = w.get_issuer_name_hash();
        return FieldResolve::Value;
    }
    if (field == "keyHash") {
        out = w.get_key_hash();
        return FieldResolve::Value;
    }

    if (is_issuer)
        return FieldResolve::SkipIssuer;

    if (field == "keyUsage") {
        out = w.get_key_usage().to_string();
        return FieldResolve::Value;
    }
    if (field == "basicConstraints") {
        out = w.get_basic_constraints().to_string();
        return FieldResolve::Value;
    }
    if (field == "subjectKeyIdentifier") {
        out = w.get_subject_key_identifier();
        return FieldResolve::Value;
    }
    if (field == "authorityKeyIdentifier") {
        out = w.get_authority_key_identifier();
        return FieldResolve::Value;
    }

    if (field == "notBefore") {
        out = w.get_not_before();
        return FieldResolve::Value;
    }
    if (field == "notAfter") {
        out = w.get_not_after();
        return FieldResolve::Value;
    }
    if (field == "subjectPublicKeyAlgorithm") {
        out = w.get_public_key_algorithm();
        return FieldResolve::Value;
    }
    if (field == "subjectPublicKey") {
        out = w.get_public_key_bits();
        return FieldResolve::Value;
    }
    if (field == "extendedKeyUsage") {
        out = w.get_extended_key_usage();
        return FieldResolve::Value;
    }
    if (field == "certificatePolicies") {
        out = w.get_certificate_policies();
        return FieldResolve::Value;
    }
    if (field == "authorityInfoAccessMethod") {
        out = w.get_authority_info_access();
        return FieldResolve::Value;
    }
    
    return FieldResolve::Unknown;
}

std::string g_cert_profiles_dir = "share/everest/Security_Profiles/iso15118-2";
} // namespace

std::vector<Finding> check_certificate_profile(const evse_security::X509Wrapper& wrapper,
                                                CaCertificateType type) {
    switch (type) {
    case CaCertificateType::V2G:  return check_certificate_profile(wrapper, "V2G");
    case CaCertificateType::MO:   return check_certificate_profile(wrapper, "MO");
    case CaCertificateType::CSMS: return check_certificate_profile(wrapper, "CPO");
    case CaCertificateType::MF:   return check_certificate_profile(wrapper, "OEM");
    }
    return {{FindingCode::no_profile_for_role,
             "No domain component mapping for this CaCertificateType",
             "", "", "", -1}};
}

std::vector<Finding> check_certificate_profile(const evse_security::X509Wrapper& wrapper,
                                                LeafCertificateType type) {
    switch (type) {
    case LeafCertificateType::MO:    return check_certificate_profile(wrapper, "MO");
    case LeafCertificateType::V2G:   return check_certificate_profile(wrapper, "CPO");
    case LeafCertificateType::V2G20: return check_certificate_profile(wrapper, "CPO");
    case LeafCertificateType::CSMS:  return check_certificate_profile(wrapper, "CPO");
    case LeafCertificateType::MF:    return check_certificate_profile(wrapper, "OEM");
    }
    return {{FindingCode::no_profile_for_role,
             "No domain component mapping for this LeafCertificateType",
             "", "", "", -1}};
}


void set_certificate_profiles_dir(const std::string& dir) {
    g_cert_profiles_dir = dir;
}

std::vector<Finding> check_certificate_profile(const evse_security::X509Wrapper& wrapper,
                                                std::string_view domain_component) {

    const auto basic_constraints = wrapper.get_basic_constraints();
    const bool isCA = basic_constraints.ca;
    const std::optional<int> cert_pathlen = basic_constraints.path_length;
    std::vector<Finding> findings;
    std::string certType;

    if (isCA) {
        certType = wrapper.is_selfsigned() ? "root" : "sub_ca";
    } else {
        certType = "leaf";
    }

    const std::string profiles_dir = g_cert_profiles_dir;

    // --- Profile resolution -------------------------------------------------
    if (!std::filesystem::exists(profiles_dir) || !std::filesystem::is_directory(profiles_dir)) {
        findings.push_back({
            FindingCode::profiles_dir_missing,
            "Profiles directory does not exist: " + profiles_dir,
            "", "", "", -1});
        return findings;
    }

    std::string profile;
    for (const auto& entry : std::filesystem::directory_iterator(profiles_dir)) {
        if (entry.path().extension() != ".yaml")
            continue;

        ProfileHeader h;
        bool is_profile = false;
        std::string err;
        if (!load_profile_header(entry.path(), h, is_profile, err)) {
            // Skip malformed profiles rather than failing every certificate.
            EVLOG_error << "Skipping invalid profile " << entry.path() << ": " << err;
            continue;
        }
        if (!is_profile)
            continue;
        if (h.domain_component != domain_component)
            continue;
        if (h.role != certType)
            continue;

        if (certType == "sub_ca") {
            if (cert_pathlen.has_value() != h.path_length.has_value())
                continue;
            if (cert_pathlen.has_value() && *cert_pathlen != *h.path_length)
                continue;
        }

        profile = entry.path().string();
        break;
    }

    if (profile.empty()) {
        const std::string dc_str(domain_component);
        findings.push_back({
            FindingCode::no_profile_for_role,
            "No matching security profile found for DC=" + dc_str + ", role=" + certType +
                (cert_pathlen.has_value() ? ", path_length=" + std::to_string(*cert_pathlen)
                                          : ", path_length=<absent>"),
            "", "", "", -1});
        return findings;
    }

    // --- Load profile -------------------------------------------------------
    std::ifstream profile_file(profile);
    if (!profile_file.is_open()) {
        findings.push_back({
            FindingCode::profile_open_failed,
            "Failed to open: " + profile,
            "", "", "", -1});
        return findings;
    }
    const std::string profile_content((std::istreambuf_iterator<char>(profile_file)),
                                        std::istreambuf_iterator<char>());
    profile_file.close();

    ryml::Tree tree = ryml::parse_in_arena(ryml::to_csubstr(profile_content));
    ryml::NodeRef root = tree.rootref();
    if (!root.readable()) {
        findings.push_back({
            FindingCode::profile_invalid_yaml_root,
            "Invalid YAML root in profile: " + profile,
            "", "", "", -1});
        return findings;
    }

    ryml::NodeRef profileNode;
    for (auto child : root.children()) {
        if (node_key(child) == "header")
            continue;
        if (child.has_child("stand")) {
            profileNode = child;
            break;
        }
    }
    if (!profileNode.readable()) {
        findings.push_back({
            FindingCode::profile_no_stand_section,
            "No profile section with 'stand' found in: " + profile,
            "", "", "", -1});
        return findings;
    }

    ryml::NodeRef standNode = profileNode.find_child("stand");
    if (!standNode.readable()) {
        findings.push_back({
            FindingCode::profile_no_stand_rules,
            "No stand rules found in: " + profile,
            "", "", "", -1});
        return findings;
    }

    std::size_t effective_rule_count = 0;
    for (auto rule : standNode.children()) {
        std::string f, m, c, v, t;
        parse_stand_rule(rule, f, m, c, v, t);
        if (f.empty())
            continue;
        if (parse_presence(m).has_value() || !v.empty() || !c.empty())
            ++effective_rule_count;
    }
    if (effective_rule_count == 0) {
        findings.push_back({
            FindingCode::profile_no_effective_rules,
            "Profile contains no effective rules: " + profile,
            "", "", "", -1});
        return findings;
    }

    // --- Evaluate 'stand' rules --------------------------------------------
    for (auto ruleNode : standNode.children()) {
        std::string field_str, mustExist_str, critical_str, expected_val, target_str;
        parse_stand_rule(ruleNode, field_str, mustExist_str, critical_str, expected_val, target_str);

        if (field_str.empty())
            continue;

        const bool is_issuer = is_issuer_target(target_str);

        std::string cert_value;
        const FieldResolve res = resolve_field(wrapper, field_str, is_issuer, cert_value);
        if (res == FieldResolve::SkipIssuer) {
            findings.push_back({
                FindingCode::rule_issuer_field_unsupported,
                "Rule on issuer field '" + field_str + "' is not supported",
                field_str, "", "", -1});
            continue;
        }
        if (res == FieldResolve::Unknown) {
            findings.push_back({
                FindingCode::rule_unknown_field,
                "Unsupported field in profile: '" + field_str + "'",
                field_str, "", "", -1});
            continue;
        }

        if (!critical_str.empty()) {
            if (!is_extension_field(field_str)) {
                findings.push_back({
                    FindingCode::rule_critical_on_non_extension,
                    "Field '" + field_str + "' is not an extension; 'critical' has no meaning",
                    field_str, "", "", -1});
            } else {
                const bool expected_critical = parse_bool(critical_str, false);
                if (!wrapper.has_extension(field_str)) {
                    findings.push_back({
                        FindingCode::rule_critical_extension_missing,
                        "Extension " + field_str + " required for criticality check but missing",
                        field_str, "", "", -1});
                } else if (wrapper.is_extension_critical(field_str) != expected_critical) {
                    findings.push_back({
                        FindingCode::rule_critical_flag_mismatch,
                        "Extension " + field_str + " critical flag mismatch (expected " +
                            std::string(expected_critical ? "true" : "false") + ")",
                        field_str,
                        expected_critical ? "true" : "false",
                        wrapper.is_extension_critical(field_str) ? "true" : "false",
                        -1});
                }
            }
        }

        Presence presence;
        if (auto p = parse_presence(mustExist_str); p.has_value()) {
            presence = *p;
        } else if (!expected_val.empty()) {
            presence = Presence::Required;
        } else {
            continue;
        }

        const bool present = !cert_value.empty();

        switch (presence) {
        case Presence::Required:
            if (!present) {
                findings.push_back({
                    FindingCode::rule_required_field_missing,
                    "Field " + field_str + " required but missing",
                    field_str, "", "", -1});
            } else if (!expected_val.empty() && cert_value != expected_val) {
                findings.push_back({
                    FindingCode::rule_required_value_mismatch,
                    "Field " + field_str + " value mismatch: expected " + expected_val +
                        ", got " + cert_value,
                    field_str, expected_val, cert_value, -1});
            }
            break;
        case Presence::Optional:
            // Not expressible: 'mustExist: false' means Forbidden.
            break;
        case Presence::Forbidden:
            if (present) {
                findings.push_back({
                    FindingCode::rule_forbidden_field_present,
                    "Field " + field_str + " forbidden but present: " + cert_value,
                    field_str, "", cert_value, -1});
            }
            break;
        }
    }

    // --- key_usage ----------------------------------------------------------
    {
        ryml::NodeRef kuNode = profileNode.find_child("key_usage");
        if (kuNode.readable()) {
            const KeyUsage ku = wrapper.get_key_usage();
            auto ku_has = [&](int bit) { return ku.has(bit); };

            for (auto kuRule : kuNode.children()) {
                int bit = -1;
                std::string must_str, target;
                for (auto child : kuRule.children()) {
                    const std::string k = node_key(child);
                    const std::string v = node_val(child);
                    if (k == "keyUsageBit" || k == "bit" || k == "index" || k == "usage_bit") {
                        try { bit = std::stoi(v); } catch (...) { bit = -1; }
                    } else if (k == "value" || k == "mustExist" || k == "must" ||
                               k == "required" || k == "present" || k == "data") {
                        must_str = v;
                    } else if (k == "target") {
                        target = v;
                    }
                }
                if (bit < 0 || bit > 8)
                    continue;

                if (is_issuer_target(target)) {
                    findings.push_back({
                        FindingCode::rule_issuer_field_unsupported,
                        "keyUsage rule with issuer target is not supported",
                        "", "", "", bit});
                    continue;
                }

                auto presence_opt = parse_presence(must_str);
                if (!presence_opt.has_value())
                    continue;
                const Presence presence = *presence_opt;
                const bool present = ku_has(bit);

                switch (presence) {
                case Presence::Required:
                    if (!present) {
                        const std::string ku_name(KeyUsage::name(bit));
                        findings.push_back({
                            FindingCode::key_usage_required_bit_missing,
                            "keyUsage bit " + std::to_string(bit) + " (" + ku_name + ") missing",
                            "", ku_name, "", bit});
                    }
                    break;
                case Presence::Optional:
                    break;
                case Presence::Forbidden:
                    if (present) {
                        const std::string ku_name(KeyUsage::name(bit));
                        findings.push_back({
                            FindingCode::key_usage_forbidden_bit_present,
                            "keyUsage bit " + std::to_string(bit) + " (" + ku_name + ") unexpected",
                            "", ku_name, "", bit});
                    }
                    break;
                }
            }
        }
    }

    // --- basic_constraints --------------------------------------------------
    {
        ryml::NodeRef bcNode = profileNode.find_child("basic_constraints");
        if (bcNode.readable()) {
            for (auto bcRule : bcNode.children()) {
                std::string value_str, must_str, data_str, target;
                for (auto child : bcRule.children()) {
                    const std::string k = node_key(child);
                    const std::string v = node_val(child);
                    if (k == "value" || k == "name")                          value_str = v;
                    else if (k == "mustExist" || k == "must")                 must_str  = v;
                    else if (k == "data" || k == "val" || k == "expected")    data_str  = v;
                    else if (k == "target")                                   target    = v;
                }

                if (is_issuer_target(target)) {
                    findings.push_back({
                        FindingCode::rule_issuer_field_unsupported,
                        "basicConstraints rule with issuer target is not supported",
                        "", "", "", -1});
                    continue;
                }

                auto presence_opt = parse_presence(must_str);
                if (!presence_opt.has_value())
                    continue;
                const Presence presence = *presence_opt;

                if (value_str == "CA") {
                    const bool has_ca = basic_constraints.ca;
                    const bool expected_ca = parse_bool(data_str, false);

                    switch (presence) {
                    case Presence::Required:
                        if (has_ca != expected_ca) {
                            findings.push_back({
                                FindingCode::basic_constraints_ca_mismatch,
                                "basicConstraints CA mismatch: expected " +
                                    std::string(expected_ca ? "TRUE" : "FALSE") +
                                    ", got " + (has_ca ? "TRUE" : "FALSE"),
                                "CA",
                                expected_ca ? "true" : "false",
                                has_ca ? "true" : "false",
                                -1});
                        }
                        break;
                    case Presence::Optional:
                        break;
                    case Presence::Forbidden:
                        findings.push_back({
                            FindingCode::basic_constraints_ca_forbidden_meaningless,
                            "basicConstraints CA: 'forbidden' is not meaningful",
                            "CA", "", "", -1});
                        break;
                    }
                } else if (value_str == "path_length" || value_str == "pathlen") {
                    const std::optional<int> actual_opt = basic_constraints.path_length;
                    const bool present = actual_opt.has_value();
                    const int actual = actual_opt.value_or(-1);

                    switch (presence) {
                    case Presence::Required:
                        if (!present) {
                            findings.push_back({
                                FindingCode::basic_constraints_path_length_missing,
                                "basicConstraints path_length missing",
                                "path_length", "", "", -1});
                        } else if (!data_str.empty()) {
                            int expected = -1;
                            bool numeric = true;
                            try {
                                size_t consumed = 0;
                                expected = std::stoi(data_str, &consumed);
                                if (consumed != data_str.size())
                                    numeric = false;
                            } catch (...) {
                                numeric = false;
                            }
                            if (!numeric) {
                                findings.push_back({
                                    FindingCode::basic_constraints_path_length_non_numeric,
                                    "basicConstraints path_length rule has non-numeric value '" +
                                        data_str + "'",
                                    "path_length", "", data_str, -1});
                            } else if (actual != expected) {
                                findings.push_back({
                                    FindingCode::basic_constraints_path_length_mismatch,
                                    "basicConstraints path_length mismatch: expected " +
                                        std::to_string(expected) + ", got " +
                                        std::to_string(actual),
                                    "path_length", std::to_string(expected),
                                    std::to_string(actual), -1});
                            }
                        }
                        break;
                    case Presence::Optional:
                        break;
                    case Presence::Forbidden:
                        if (present) {
                            findings.push_back({
                                FindingCode::basic_constraints_path_length_unexpected,
                                "basicConstraints path_length unexpected",
                                "path_length", "", std::to_string(actual), -1});
                        }
                        break;
                    }
                }
            }
        }
    }

    return findings;
}

bool is_cert_violation(FindingCode code) {
    switch (code) {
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
        return false;
    }
}

bool should_proceed_with_install(const std::vector<Finding>& findings,
                                  evse_security::CertificateCheckMode mode) {
    using evse_security::CertificateCheckMode;

    if (mode == CertificateCheckMode::Off) {
        return true;
    }

    bool has_violation = false;
    for (const auto& f : findings) {
        if (is_cert_violation(f.code)) {
            EVLOG_warning << "Certificate profile violation: " << f.message;
            has_violation = true;
        } else {
            EVLOG_warning << "Certificate profile check could not fully run: " << f.message;
        }
    }

    if (mode == CertificateCheckMode::Enforce && has_violation) {
        EVLOG_error << "Refusing to install: certificate violates its profile in enforce mode";
        return false;
    }
    return true;
}