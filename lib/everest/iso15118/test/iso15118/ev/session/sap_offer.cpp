// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include <catch2/catch_test_macros.hpp>

#include <string>
#include <vector>

#include <iso15118/ev/session/sap_offer.hpp>

using namespace iso15118;
using namespace iso15118::ev::session;

namespace {

using ServiceCategory = message_20::datatypes::ServiceCategory;

std::vector<std::string> namespaces(const std::vector<OfferedProtocol>& offer) {
    std::vector<std::string> list;
    for (const auto& entry : offer) {
        list.push_back(entry.entry.protocol_namespace);
    }
    return list;
}

SapOfferInput all_generations(ServiceCategory service) {
    SapOfferInput input;
    input.preferences.protocols = {ProtocolId::ISO15118_20, ProtocolId::ISO15118_2, ProtocolId::DIN70121};
    input.preferences.services = {service};
    return input;
}

} // namespace

SCENARIO("ISO15118-20 EV build_sap_offer covers the offered generations") {
    GIVEN("a DC service offering -20, -2 and DIN") {
        const auto offer = build_sap_offer(all_generations(ServiceCategory::DC));

        THEN("all three are offered in priority order with the DC -20 namespace") {
            REQUIRE(namespaces(offer) ==
                    std::vector<std::string>{ISO20_DC_PROTOCOL_NAMESPACE, ISO2_NAMESPACE, DIN70121_NAMESPACE});
            REQUIRE(offer[0].protocol == ProtocolId::ISO15118_20);
            REQUIRE(offer[1].protocol == ProtocolId::ISO15118_2);
            REQUIRE(offer[2].protocol == ProtocolId::DIN70121);
        }

        THEN("schema ids are numbered from 1 and equal the priority") {
            for (size_t i = 0; i < offer.size(); ++i) {
                REQUIRE(offer[i].entry.schema_id == static_cast<uint8_t>(i + 1));
                REQUIRE(offer[i].entry.priority == offer[i].entry.schema_id);
            }
        }

        THEN("the version numbers match the generations") {
            REQUIRE(offer[0].entry.version_number_major == 1);
            REQUIRE(offer[0].entry.version_number_minor == 0);
            REQUIRE(offer[1].entry.version_number_major == 2);
            REQUIRE(offer[2].entry.version_number_major == 2);
        }
    }

    GIVEN("an AC service offering -20, -2 and DIN") {
        const auto offer = build_sap_offer(all_generations(ServiceCategory::AC));

        THEN("the AC -20 namespace is used and DIN is dropped, renumbering the rest") {
            REQUIRE(namespaces(offer) == std::vector<std::string>{ISO20_AC_PROTOCOL_NAMESPACE, ISO2_NAMESPACE});
            REQUIRE(offer[1].entry.schema_id == 2);
        }
    }

    GIVEN("an AC_BPT service offering -20 only") {
        SapOfferInput input;
        input.preferences.services = {ServiceCategory::AC_BPT};
        const auto offer = build_sap_offer(input);

        THEN("the AC -20 namespace is used") {
            REQUIRE(namespaces(offer) == std::vector<std::string>{ISO20_AC_PROTOCOL_NAMESPACE});
        }
    }

    GIVEN("an AC_DER_IEC service offering -20 only") {
        SapOfferInput input;
        input.preferences.services = {ServiceCategory::AC_DER_IEC};
        const auto offer = build_sap_offer(input);

        THEN("only the AC-DER-IEC namespace is offered [V2G20-3020]") {
            REQUIRE(namespaces(offer) == std::vector<std::string>{ISO20_AC_DER_IEC_PROTOCOL_NAMESPACE});
            REQUIRE(offer[0].entry.version_number_major == 1);
            REQUIRE(offer[0].entry.version_number_minor == 0);
            REQUIRE(offer[0].protocol == ProtocolId::ISO15118_20);
        }
    }

    GIVEN("an AC_DER_SAE service offering -20 only") {
        SapOfferInput input;
        input.preferences.services = {ServiceCategory::AC_DER_SAE};
        const auto offer = build_sap_offer(input);

        THEN("only the AC-DER-SAE namespace is offered [V2G20-3216]") {
            REQUIRE(namespaces(offer) == std::vector<std::string>{ISO20_AC_DER_SAE_PROTOCOL_NAMESPACE});
            REQUIRE(offer[0].entry.version_number_major == 1);
            REQUIRE(offer[0].entry.version_number_minor == 0);
            REQUIRE(offer[0].protocol == ProtocolId::ISO15118_20);
        }
    }

    GIVEN("a DC service under TLS offering -20, -2 and DIN") {
        auto input = all_generations(ServiceCategory::DC);
        input.tls = true;
        const auto offer = build_sap_offer(input);

        THEN("DIN is dropped [V2G-DC-868]") {
            REQUIRE(namespaces(offer) == std::vector<std::string>{ISO20_DC_PROTOCOL_NAMESPACE, ISO2_NAMESPACE});
        }
    }

    GIVEN("no supported protocols at all") {
        SapOfferInput input;
        input.preferences.protocols = {};
        const auto offer = build_sap_offer(input);

        THEN("the offer is empty") {
            REQUIRE(offer.empty());
        }
    }
}

SCENARIO("ISO15118-20 EV build_sap_offer appends a custom protocol") {
    GIVEN("a DC -20 offer with an unknown custom namespace") {
        SapOfferInput input;
        input.custom_protocol = "urn:example:custom:MsgDef";
        const auto offer = build_sap_offer(input);

        THEN("it is appended last with the next schema id and treated as -20") {
            REQUIRE(namespaces(offer) ==
                    std::vector<std::string>{ISO20_DC_PROTOCOL_NAMESPACE, "urn:example:custom:MsgDef"});
            REQUIRE(offer[1].entry.schema_id == 2);
            REQUIRE(offer[1].protocol == ProtocolId::ISO15118_20);
        }
    }

    GIVEN("a DC -20 offer with a custom namespace that is a known generation") {
        SapOfferInput input;
        input.custom_protocol = ISO2_NAMESPACE;
        const auto offer = build_sap_offer(input);

        THEN("the entry maps to that generation") {
            REQUIRE(offer.size() == 2);
            REQUIRE(offer[1].protocol == ProtocolId::ISO15118_2);
        }
    }

    GIVEN("a custom namespace that duplicates an already offered one") {
        SapOfferInput input;
        input.custom_protocol = ISO20_DC_PROTOCOL_NAMESPACE;
        const auto offer = build_sap_offer(input);

        THEN("it is not offered twice") {
            REQUIRE(offer.size() == 1);
        }
    }
}

SCENARIO("ISO15118-20 EV build_sap_offer constrains a resumed session to one protocol") {
    GIVEN("a DC offer of -20, -2 and DIN resuming an ISO 15118-2 session") {
        auto input = all_generations(ServiceCategory::DC);
        input.resume_protocol = ProtocolId::ISO15118_2;
        input.custom_protocol = "urn:example:custom:MsgDef";
        const auto offer = build_sap_offer(input);

        THEN("only that protocol is offered, with schema id 1, and no custom entry is appended") {
            REQUIRE(offer.size() == 1);
            REQUIRE(offer[0].entry.protocol_namespace == ISO2_NAMESPACE);
            REQUIRE(offer[0].entry.schema_id == 1);
            REQUIRE(offer[0].protocol == ProtocolId::ISO15118_2);
        }
    }

    GIVEN("a resume protocol that is not in the supported list") {
        SapOfferInput input;
        input.preferences.protocols = {ProtocolId::ISO15118_20};
        input.resume_protocol = ProtocolId::DIN70121;
        const auto offer = build_sap_offer(input);

        THEN("nothing can be offered") {
            REQUIRE(offer.empty());
        }
    }
}

SCENARIO("ISO15118-20 EV offer_from_app_protocols adopts an explicit list") {
    GIVEN("a list mixing known and unknown namespaces") {
        const std::vector<message_20::SupportedAppProtocol> list{{ISO20_DC_PROTOCOL_NAMESPACE, 1, 0, 3, 3},
                                                                 {"urn:example:unknown:MsgDef", 1, 0, 4, 4},
                                                                 {DIN70121_NAMESPACE, 2, 0, 5, 5},
                                                                 {ISO20_AC_DER_SAE_PROTOCOL_NAMESPACE, 1, 0, 6, 6},
                                                                 {ISO20_AC_DER_IEC_PROTOCOL_NAMESPACE, 1, 0, 7, 7}};
        const auto offer = offer_from_app_protocols(list);

        THEN("the unknown namespace is dropped and the given schema ids are kept verbatim") {
            REQUIRE(offer.size() == 4);
            REQUIRE(offer[0].entry.schema_id == 3);
            REQUIRE(offer[0].protocol == ProtocolId::ISO15118_20);
            REQUIRE(offer[1].entry.schema_id == 5);
            REQUIRE(offer[1].protocol == ProtocolId::DIN70121);
            REQUIRE(offer[2].entry.schema_id == 6);
            REQUIRE(offer[2].protocol == ProtocolId::ISO15118_20);
            REQUIRE(offer[3].entry.schema_id == 7);
            REQUIRE(offer[3].protocol == ProtocolId::ISO15118_20);
        }
    }

    GIVEN("a list of only unknown namespaces") {
        const auto offer = offer_from_app_protocols({{"urn:example:unknown:MsgDef", 1, 0, 1, 1}});

        THEN("the offer is empty") {
            REQUIRE(offer.empty());
        }
    }
}

SCENARIO("EV offer_for_config narrows a tls_version auto offer to the negotiated TLS version") {
    using ev::config::TlsVersion;

    ev::config::EvConfig config;
    config.preferences.protocols = {ProtocolId::ISO15118_20, ProtocolId::ISO15118_2, ProtocolId::DIN70121};
    config.tls.mode = ev::config::TlsMode::Require;
    config.tls.version = TlsVersion::Auto;

    GIVEN("TLS 1.3 negotiated") {
        const auto offer = offer_for_config(config, TlsVersion::Tls1_3);

        THEN("only ISO 15118-20 is offered, numbered from 1") {
            REQUIRE(namespaces(offer) == std::vector<std::string>{ISO20_DC_PROTOCOL_NAMESPACE});
            REQUIRE(offer[0].entry.schema_id == 1);
        }
    }

    GIVEN("TLS 1.3 negotiated for an AC_DER_IEC service") {
        config.preferences.services = {ServiceCategory::AC_DER_IEC};
        const auto offer = offer_for_config(config, TlsVersion::Tls1_3);

        THEN("the AMD1 namespace stays in the offer") {
            REQUIRE(namespaces(offer) == std::vector<std::string>{ISO20_AC_DER_IEC_PROTOCOL_NAMESPACE});
        }
    }

    GIVEN("TLS 1.2 negotiated") {
        const auto offer = offer_for_config(config, TlsVersion::Tls1_2);

        THEN("only ISO 15118-2 is offered, numbered from 1") {
            REQUIRE(namespaces(offer) == std::vector<std::string>{ISO2_NAMESPACE});
            REQUIRE(offer[0].entry.schema_id == 1);
        }
    }

    GIVEN("only ISO 15118-20 enabled and TLS 1.2 negotiated") {
        config.preferences.protocols = {ProtocolId::ISO15118_20};

        THEN("nothing is left to offer") {
            REQUIRE(offer_for_config(config, TlsVersion::Tls1_2).empty());
        }
    }

    GIVEN("an explicit advertised_app_protocols list") {
        config.advertised_app_protocols = {{ISO20_DC_PROTOCOL_NAMESPACE, 1, 0, 1, 1}, {ISO2_NAMESPACE, 2, 0, 2, 2}};

        THEN("it is offered unfiltered under either version") {
            const auto both = std::vector<std::string>{ISO20_DC_PROTOCOL_NAMESPACE, ISO2_NAMESPACE};
            REQUIRE(namespaces(offer_for_config(config, TlsVersion::Tls1_3)) == both);
            REQUIRE(namespaces(offer_for_config(config, TlsVersion::Tls1_2)) == both);
        }
    }

    GIVEN("a pinned tls_version") {
        config.tls.version = TlsVersion::Tls1_3;

        THEN("the negotiated version does not narrow the offer") {
            REQUIRE(namespaces(offer_for_config(config, TlsVersion::Tls1_3)) ==
                    std::vector<std::string>{ISO20_DC_PROTOCOL_NAMESPACE, ISO2_NAMESPACE});
        }
    }
}

SCENARIO("EV auto_tls_versions offers a TLS version only for a protocol the offer holds") {
    ev::config::EvConfig config;
    config.tls.mode = ev::config::TlsMode::Require;

    GIVEN("ISO 15118-20 and ISO 15118-2 enabled") {
        config.preferences.protocols = {ProtocolId::ISO15118_20, ProtocolId::ISO15118_2};

        THEN("both versions are offered") {
            const auto versions = auto_tls_versions(config);
            REQUIRE(versions.tls_1_2);
            REQUIRE(versions.tls_1_3);
        }
    }

    GIVEN("only ISO 15118-2 enabled") {
        config.preferences.protocols = {ProtocolId::ISO15118_2};

        THEN("only TLS 1.2 is offered") {
            const auto versions = auto_tls_versions(config);
            REQUIRE(versions.tls_1_2);
            REQUIRE_FALSE(versions.tls_1_3);
        }
    }

    GIVEN("only ISO 15118-20 enabled") {
        config.preferences.protocols = {ProtocolId::ISO15118_20};

        THEN("only TLS 1.3 is offered") {
            const auto versions = auto_tls_versions(config);
            REQUIRE_FALSE(versions.tls_1_2);
            REQUIRE(versions.tls_1_3);
        }
    }

    GIVEN("a resumed ISO 15118-2 session with both protocols enabled") {
        config.preferences.protocols = {ProtocolId::ISO15118_20, ProtocolId::ISO15118_2};
        config.resume = ev::config::PausedSession{{}, ProtocolId::ISO15118_2, v2gtp::Security::TLS};

        THEN("only TLS 1.2 is offered") {
            const auto versions = auto_tls_versions(config);
            REQUIRE(versions.tls_1_2);
            REQUIRE_FALSE(versions.tls_1_3);
        }
    }

    GIVEN("an advertised_app_protocols list holding ISO 15118-2 alone") {
        config.preferences.protocols = {ProtocolId::ISO15118_20};
        message_20::SupportedAppProtocol entry;
        entry.protocol_namespace = ISO2_NAMESPACE;
        entry.version_number_major = 2;
        entry.schema_id = 1;
        entry.priority = 1;
        config.advertised_app_protocols = {entry};

        THEN("the list counts as the offer: only TLS 1.2 is offered") {
            const auto versions = auto_tls_versions(config);
            REQUIRE(versions.tls_1_2);
            REQUIRE_FALSE(versions.tls_1_3);
        }
    }
}

TEST_CASE("sap_orders_namespaces_and_deduplicates_services") {
    using S = ServiceCategory;
    const std::vector<S> services{S::DC_BPT, S::DC, S::AC, S::DC_BPT, S::AC_DER_SAE, S::AC_DER_IEC};
    SapOfferInput input;
    input.preferences.services = services;
    const auto offer = build_sap_offer(input);
    REQUIRE(namespaces(offer) == std::vector<std::string>{ISO20_DC_PROTOCOL_NAMESPACE, ISO20_AC_PROTOCOL_NAMESPACE,
                                                          ISO20_AC_DER_SAE_PROTOCOL_NAMESPACE,
                                                          ISO20_AC_DER_IEC_PROTOCOL_NAMESPACE});
    REQUIRE(offer.front().services == std::vector<S>{S::DC_BPT, S::DC});
    ev::config::EvConfig config;
    config.preferences = input.preferences;
    config.advertised_app_protocols = {offer.front().entry};
    REQUIRE(offer_for_config(config).front().services == offer.front().services);
    config.preferences.services = {S::AC};
    REQUIRE(offer_for_config(config).empty());
    for (size_t i = 0; i < offer.size(); ++i) {
        REQUIRE(offer[i].entry.schema_id == i + 1);
        REQUIRE(offer[i].entry.priority == i + 1);
    }
}

TEST_CASE("sap_filters_by_link_and_resume") {
    using namespace ev::config;
    EvConfig config;
    auto& preferences = config.preferences;
    preferences.protocols = {ProtocolId::DIN70121, ProtocolId::ISO15118_20, ProtocolId::ISO15118_2};
    preferences.services = {Service::DC, Service::AC_DER_IEC};
    REQUIRE(namespaces(offer_for_config(config)).front() == DIN70121_NAMESPACE);
    config.tls.mode = TlsMode::Prefer;
    REQUIRE(namespaces(offer_for_config(config, TlsVersion::Tls1_2)) == std::vector<std::string>{ISO2_NAMESPACE});
    REQUIRE(namespaces(offer_for_config(config, TlsVersion::Tls1_3)) ==
            std::vector<std::string>{ISO20_DC_PROTOCOL_NAMESPACE, ISO20_AC_DER_IEC_PROTOCOL_NAMESPACE});
    config.resume =
        PausedSession{{},
                      ProtocolId::ISO15118_20,
                      v2gtp::Security::TLS,
                      {},
                      ev::d20::SelectedService{Service::AC_DER_IEC, message_20::datatypes::ControlMode::Dynamic}};
    REQUIRE(namespaces(offer_for_config(config, TlsVersion::Tls1_3)) ==
            std::vector<std::string>{ISO20_AC_DER_IEC_PROTOCOL_NAMESPACE});
    config.custom_protocol = "urn:example:custom:MsgDef";
    config.resume->protocol_namespace = config.custom_protocol;
    REQUIRE(namespaces(offer_for_config(config, TlsVersion::Tls1_3)) ==
            std::vector<std::string>{*config.custom_protocol});
}
