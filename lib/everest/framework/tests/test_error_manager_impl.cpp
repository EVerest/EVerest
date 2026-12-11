// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include <catch2/catch_all.hpp>

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include <utils/error.hpp>
#include <utils/error/error_database_map.hpp>
#include <utils/error/error_manager_impl.hpp>

namespace {

Everest::error::Error make_error(const std::string& text_repr) {
    Everest::error::Error error{"evse_board_support/MREC3HighTemperature",
                                "SubType",
                                "a message",
                                "a description",
                                ImplementationIdentifier("bsp_1", "main"),
                                "com.example",
                                Everest::error::Severity::High,
                                Everest::Date::from_rfc3339("2026-10-13T10:00:00.000Z"),
                                Everest::error::UUID("the-uuid"),
                                Everest::error::State::Active};
    error.trigger_value = Everest::error::TriggerValue{text_repr};
    return error;
}

std::optional<std::string> raised_text_repr(const std::string& text_repr) {
    std::optional<std::string> published;
    Everest::error::ErrorManagerImpl manager(
        nullptr, std::make_shared<Everest::error::ErrorDatabaseMap>(), {},
        [&published](const Everest::error::Error& error) { published = error.trigger_value.value().text_repr; },
        [](const Everest::error::Error&) {}, false);
    manager.raise_error(make_error(text_repr));
    return published;
}

} // namespace

SCENARIO("Raising an error limits the length of its trigger value") {
    constexpr auto max_length = Everest::error::TriggerValue::text_repr_max_length;

    GIVEN("A text representation at the limit") {
        THEN("It is published unchanged") {
            CHECK(raised_text_repr(std::string(max_length, 'a')) == std::string(max_length, 'a'));
        }
    }

    GIVEN("A text representation over the limit") {
        THEN("It is truncated to the limit") {
            CHECK(raised_text_repr(std::string(max_length + 100, 'a')) == std::string(max_length, 'a'));
        }
    }

    GIVEN("Multi-byte characters at the limit") {
        THEN("Characters are counted, not bytes, and none is split") {
            const auto text = std::string(max_length - 1, 'a') + "äö";
            CHECK(raised_text_repr(text) == std::string(max_length - 1, 'a') + "ä");
        }
    }
}

SCENARIO("Updating an active error") {
    using Everest::error::Error;
    std::vector<Error> raised;
    std::vector<Error> cleared;
    std::vector<Error> updated;
    const auto database = std::make_shared<Everest::error::ErrorDatabaseMap>();
    Everest::error::ErrorManagerImpl manager(
        nullptr, database, {}, [&raised](const Error& error) { raised.push_back(error); },
        [&cleared](const Error& error) { cleared.push_back(error); }, false,
        [&updated](const Error& error) { updated.push_back(error); });

    auto update = make_error("42");
    update.message = "another message";
    update.description = "another description";
    update.vendor_id = "org.example";
    update.caused_by = {Everest::error::UUID("cause")};
    update.uuid = Everest::error::UUID("another-uuid");
    update.severity = Everest::error::Severity::Low;
    update.timestamp += std::chrono::hours(1);

    GIVEN("An active error") {
        const auto error = make_error("23");
        manager.raise_error(error);

        WHEN("It is updated") {
            CHECK(manager.update_error(update));

            THEN("It is published once more, with the attributes that describe it replaced") {
                REQUIRE(updated.size() == 1);
                CHECK(updated.front().message == "another message");
                CHECK(updated.front().description == "another description");
                CHECK(updated.front().vendor_id == "org.example");
                CHECK(updated.front().trigger_value.value().text_repr == "42");
                CHECK(updated.front().caused_by == update.caused_by);
            }
            THEN("It is still the same active error") {
                REQUIRE(updated.size() == 1);
                CHECK(updated.front().uuid == error.uuid);
                CHECK(updated.front().severity == error.severity);
                CHECK(updated.front().timestamp == error.timestamp);
                CHECK(updated.front().state == Everest::error::State::Active);
                CHECK(raised.size() == 1);
                CHECK(cleared.empty());
            }
            THEN("The error database holds the updated error") {
                const auto active = database->get_errors({});
                REQUIRE(active.size() == 1);
                CHECK(active.front()->message == "another message");
            }
        }

        WHEN("It is updated while a reader holds the stored error") {
            const auto held = database->get_errors({}).front();
            CHECK(manager.update_error(update));

            THEN("The reader keeps the error as it was") {
                CHECK(held->message == "a message");
                CHECK(database->get_errors({}).front()->message == "another message");
            }
        }

        WHEN("It is updated with a trigger value over the limit") {
            constexpr auto max_length = Everest::error::TriggerValue::text_repr_max_length;
            update.trigger_value = Everest::error::TriggerValue{std::string(max_length + 1, 'a')};
            CHECK(manager.update_error(update));

            THEN("The trigger value is truncated") {
                REQUIRE(updated.size() == 1);
                CHECK(updated.front().trigger_value.value().text_repr == std::string(max_length, 'a'));
            }
        }
    }

    GIVEN("No active error of that type and sub type") {
        THEN("Nothing is updated or raised") {
            CHECK_FALSE(manager.update_error(update));
            CHECK(updated.empty());
            CHECK(raised.empty());
        }
    }
}
