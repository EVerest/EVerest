// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include <iso15118/ev/session/sap_offer.hpp>

#include <algorithm>
#include <string_view>
#include <utility>

#include <iso15118/ev/d20/service_family.hpp>

namespace iso15118::ev::session {

namespace {

// A DER service offers only its AMD1 namespace, with no -20:AC fallback: an SECC without AMD1 cannot serve it.
std::string_view iso20_namespace(message_20::datatypes::ServiceCategory service) {
    if (service == message_20::datatypes::ServiceCategory::AC_DER_IEC) {
        return ISO20_AC_DER_IEC_PROTOCOL_NAMESPACE;
    }
    if (service == message_20::datatypes::ServiceCategory::AC_DER_SAE) {
        return ISO20_AC_DER_SAE_PROTOCOL_NAMESPACE;
    }
    return d20::is_ac_family(service) ? ISO20_AC_PROTOCOL_NAMESPACE : ISO20_DC_PROTOCOL_NAMESPACE;
}

// -20 over TLS 1.3, -2 over TLS 1.2; no negotiated version keeps every protocol.
bool runs_over(ProtocolId protocol, std::optional<config::TlsVersion> negotiated) {
    if (not negotiated.has_value()) {
        return true;
    }
    if (protocol == ProtocolId::ISO15118_20) {
        return negotiated == config::TlsVersion::Tls1_3;
    }
    return protocol == ProtocolId::ISO15118_2 and negotiated == config::TlsVersion::Tls1_2;
}

void add_service(OfferedProtocol& entry, config::Service service) {
    if (std::find(entry.services.begin(), entry.services.end(), service) == entry.services.end()) {
        entry.services.push_back(service);
    }
}

} // namespace

std::vector<OfferedProtocol> build_sap_offer(const SapOfferInput& input) {
    std::vector<OfferedProtocol> offer;
    uint8_t counter = 1;

    const auto add = [&](const std::string& ns, uint32_t major, uint32_t minor, ProtocolId protocol,
                         std::optional<config::Service> service = std::nullopt) {
        if ((input.resume_namespace && ns != *input.resume_namespace) ||
            (protocol == ProtocolId::DIN70121 && input.tls) || !runs_over(protocol, input.negotiated_tls)) {
            return;
        }
        const auto known =
            std::find_if(offer.begin(), offer.end(), [&](const auto& o) { return o.entry.protocol_namespace == ns; });
        if (known != offer.end()) {
            if (service) {
                add_service(*known, *service);
            }
            return;
        }
        offer.push_back({{ns, major, minor, counter, counter}, protocol, {}});
        if (service) {
            offer.back().services.push_back(*service);
        }
        ++counter;
    };

    const auto& services = input.preferences.services;

    for (const auto protocol : input.preferences.protocols) {
        if (input.resume_protocol.has_value() and protocol != input.resume_protocol.value()) {
            continue;
        }
        switch (protocol) {
        case ProtocolId::ISO15118_20:
            for (auto service : services) {
                if (d20::is_ac_family(service) || d20::is_dc_family(service)) {
                    add(std::string(iso20_namespace(service)), 1, 0, protocol, service);
                }
            }
            break;
        case ProtocolId::ISO15118_2:
            add(ISO2_NAMESPACE, 2, 0, ProtocolId::ISO15118_2);
            break;
        case ProtocolId::DIN70121:
            if (not input.tls && std::any_of(services.begin(), services.end(), d20::is_dc_family)) {
                add(DIN70121_NAMESPACE, 2, 0, ProtocolId::DIN70121);
            }
            break;
        }
    }

    if (input.custom_protocol && (!input.resume_protocol || input.resume_namespace == input.custom_protocol)) {
        const auto resolved =
            protocol_id_from_namespace(input.custom_protocol.value()).value_or(ProtocolId::ISO15118_20);
        // ISO 15118-2 and DIN SPEC 70121 are version 2.0 on the wire, ISO 15118-20 is 1.0.
        const uint32_t major = (resolved == ProtocolId::ISO15118_2 or resolved == ProtocolId::DIN70121) ? 2 : 1;
        add(input.custom_protocol.value(), major, 0, resolved);
    }

    return offer;
}

std::optional<OfferedProtocol> resolve_schema_id(const std::vector<OfferedProtocol>& sent, std::uint8_t schema_id) {
    const auto limit = std::min(sent.size(), message_20::SupportedAppProtocolRequest{}.app_protocol.max_size());
    const auto end = sent.begin() + limit;
    const auto match =
        std::find_if(sent.begin(), end, [schema_id](const auto& entry) { return entry.entry.schema_id == schema_id; });
    return match == end ? std::nullopt : std::optional<OfferedProtocol>{*match};
}

std::vector<OfferedProtocol> offer_from_app_protocols(const std::vector<message_20::SupportedAppProtocol>& list) {
    std::vector<OfferedProtocol> offer;
    for (const auto& entry : list) {
        if (const auto protocol = protocol_id_from_namespace(entry.protocol_namespace)) {
            offer.push_back({entry, protocol.value()});
        }
    }
    return offer;
}

std::vector<OfferedProtocol> offer_for_config(const config::EvConfig& config,
                                              std::optional<config::TlsVersion> negotiated_tls,
                                              std::optional<bool> tls) {
    SapOfferInput input;
    input.preferences = config.preferences;
    input.tls = tls.value_or(config.tls.mode == config::TlsMode::Require);
    input.custom_protocol = config.custom_protocol;
    if (config.resume.has_value()) {
        input.resume_protocol = config.resume->protocol;
        input.resume_namespace = config.resume->protocol_namespace;
        if (!input.resume_namespace && config.resume->selected_service) {
            input.resume_namespace = iso20_namespace(config.resume->selected_service->service);
        }
    }
    if (config.tls.version == config::TlsVersion::Auto) {
        input.negotiated_tls = negotiated_tls;
    }
    if (!config.advertised_app_protocols.empty()) {
        std::vector<OfferedProtocol> offer;
        for (auto entry : offer_from_app_protocols(config.advertised_app_protocols)) {
            if ((entry.protocol == ProtocolId::DIN70121 && input.tls) ||
                (input.resume_protocol && entry.protocol != *input.resume_protocol) ||
                (input.resume_namespace && entry.entry.protocol_namespace != *input.resume_namespace)) {
                continue;
            }
            if (entry.protocol == ProtocolId::ISO15118_20) {
                for (auto service : input.preferences.services) {
                    if ((d20::is_ac_family(service) || d20::is_dc_family(service)) &&
                        entry.entry.protocol_namespace == iso20_namespace(service)) {
                        add_service(entry, service);
                    }
                }
                if (entry.services.empty()) {
                    continue;
                }
            }
            offer.push_back(std::move(entry));
        }
        return offer;
    }
    return build_sap_offer(input);
}

AutoTlsVersions auto_tls_versions(const config::EvConfig& config) {
    AutoTlsVersions versions;
    for (const auto& entry : offer_for_config(config)) {
        versions.tls_1_2 = versions.tls_1_2 or entry.protocol == ProtocolId::ISO15118_2;
        versions.tls_1_3 = versions.tls_1_3 or entry.protocol == ProtocolId::ISO15118_20;
    }
    return versions;
}

} // namespace iso15118::ev::session
