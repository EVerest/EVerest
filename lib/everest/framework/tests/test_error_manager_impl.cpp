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

SCENARIO("Clearing an error with a trigger value") {
    using Everest::error::Error;
    using Everest::error::TriggerValue;
    constexpr auto max_length = TriggerValue::text_repr_max_length;
    std::vector<Error> cleared;
    Everest::error::ErrorManagerImpl manager(
        nullptr, std::make_shared<Everest::error::ErrorDatabaseMap>(), {}, [](const Error&) {},
        [&cleared](const Error& error) { cleared.push_back(error); }, false);
    const auto type = Everest::error::ErrorType("evse_board_support/MREC3HighTemperature");
    const auto sub_type = Everest::error::ErrorSubType("SubType");

    GIVEN("An error raised with a trigger value") {
        manager.raise_error(make_error("23"));

        WHEN("It is cleared with another trigger value") {
            const auto result = manager.clear_error(type, sub_type, TriggerValue{"42"});

            THEN("The cleared error carries the new trigger value") {
                REQUIRE(cleared.size() == 1);
                REQUIRE(result.size() == 1);
                CHECK(cleared.front().trigger_value.value().text_repr == "42");
                CHECK(cleared.front().state == Everest::error::State::ClearedByModule);
            }
        }

        WHEN("It is cleared without a trigger value") {
            manager.clear_error(type, sub_type);

            THEN("The cleared error keeps the trigger value it was raised with") {
                REQUIRE(cleared.size() == 1);
                CHECK(cleared.front().trigger_value.value().text_repr == "23");
            }
        }

        WHEN("It is cleared with a trigger value over the limit") {
            manager.clear_error(type, sub_type, TriggerValue{std::string(max_length + 1, 'a')});

            THEN("The trigger value is truncated") {
                REQUIRE(cleared.size() == 1);
                CHECK(cleared.front().trigger_value.value().text_repr == std::string(max_length, 'a'));
            }
        }
    }

    GIVEN("An error raised without a trigger value") {
        auto error = make_error("23");
        error.trigger_value.reset();
        manager.raise_error(error);

        WHEN("It is cleared with a trigger value") {
            manager.clear_error(type, sub_type, TriggerValue{"42"});

            THEN("The cleared error carries it") {
                REQUIRE(cleared.size() == 1);
                CHECK(cleared.front().trigger_value.value().text_repr == "42");
            }
        }
    }

    GIVEN("No active error") {
        WHEN("An error is cleared with a trigger value") {
            const auto result = manager.clear_error(type, sub_type, TriggerValue{"42"});

            THEN("Nothing is published and nothing is returned") {
                CHECK(cleared.empty());
                CHECK(result.empty());
            }
        }
    }
}

SCENARIO("Taking over a cleared error") {
    using Everest::error::TriggerValue;
    auto error = make_error("23");

    GIVEN("A cleared error with a trigger value") {
        auto cleared = make_error("42");
        cleared.state = Everest::error::State::ClearedByModule;
        cleared.message = "other message";
        cleared.description = "other description";
        cleared.uuid = Everest::error::UUID("other-uuid");

        WHEN("It is taken over") {
            Everest::error::take_over_cleared_error(error, cleared);

            THEN("State and trigger value are taken over, the rest is untouched") {
                CHECK(error.state == Everest::error::State::ClearedByModule);
                CHECK(error.trigger_value.value().text_repr == "42");
                CHECK(error.message == "a message");
                CHECK(error.description == "a description");
                CHECK(error.uuid == Everest::error::UUID("the-uuid"));
            }
        }
    }

    GIVEN("A cleared error without a trigger value") {
        auto cleared = make_error("42");
        cleared.trigger_value.reset();
        cleared.state = Everest::error::State::ClearedByModule;

        WHEN("It is taken over") {
            Everest::error::take_over_cleared_error(error, cleared);

            THEN("The trigger value is reset") {
                CHECK_FALSE(error.trigger_value.has_value());
            }
        }
    }
}
