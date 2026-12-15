// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <catch2/catch_all.hpp>

#include "../ErrorDatabaseSqlite.hpp"
#include "helpers.hpp"

SCENARIO("Check ErrorDatabaseSqlite class", "[!throws]") {
    GIVEN("An ErrorDatabaseSqlite object") {
        const std::string bin_dir = get_bin_dir().string() + "/";
        const std::string db_name = get_unique_db_name();
        TestDatabase db(bin_dir + "/databases/" + db_name, true);
        WHEN("Getting all errors") {
            THEN("The database should be empty") {
                auto errors = db.get_errors(std::list<Everest::error::ErrorFilter>());
                REQUIRE(errors.empty());
            }
        }
        WHEN("Adding an error") {
            std::vector<Everest::error::ErrorPtr> test_errors = {std::make_shared<Everest::error::Error>(
                "test_type", "test_sub_type", "test_message", "test_description",
                ImplementationIdentifier("test_origin_module", "test_origin_implementation"), "everest-test",
                Everest::error::Severity::Low, date::utc_clock::now(), Everest::error::UUID(),
                Everest::error::State::Active)};
            db.add_error(test_errors.at(0));
            THEN("The error should be in the database") {
                check_expected_errors_in_list(test_errors, db.get_errors(std::list<Everest::error::ErrorFilter>()));
            }
        }
        WHEN("Adding multiple errors") {
            std::vector<Everest::error::ErrorPtr> test_errors = {
                std::make_shared<Everest::error::Error>(
                    "test_type_a", "test_sub_type_a", "test_message_a", "test_description_a",
                    ImplementationIdentifier("test_origin_module_a", "test_origin_implementation_a"), "everest-test",
                    Everest::error::Severity::High, date::utc_clock::now(), Everest::error::UUID(),
                    Everest::error::State::ClearedByModule),
                std::make_shared<Everest::error::Error>(
                    "test_type_b", "test_sub_type_b", "test_message_b", "test_description_b",
                    ImplementationIdentifier("test_origin_module_b", "test_origin_implementation_b"), "everest-test",
                    Everest::error::Severity::Medium, date::utc_clock::now(), Everest::error::UUID(),
                    Everest::error::State::ClearedByReboot)};
            for (Everest::error::ErrorPtr error : test_errors) {
                db.add_error(error);
            }
            THEN("The errors should be in the database") {
                auto errors = db.get_errors(std::list<Everest::error::ErrorFilter>());
                check_expected_errors_in_list(test_errors, errors);
            }
        }
    }
    GIVEN("12 Errors in a connected ErrorDatabaseSqlite object") {
        const std::string bin_dir = get_bin_dir().string() + "/";
        const std::string db_name = get_unique_db_name();
        TestDatabase db(bin_dir + "/databases/" + db_name, true);
        std::vector<Everest::error::ErrorPtr> test_errors = get_test_errors();
        for (Everest::error::ErrorPtr error : test_errors) {
            db.add_error(error);
        }
        WHEN("Getting all errors") {
            auto errors = db.get_errors(std::list<Everest::error::ErrorFilter>());
            THEN("The result should contain all 12 errors") {
                check_expected_errors_in_list(test_errors, errors);
            }
        }
        WHEN("Getting all errors with StateFilter") {
            auto errors = db.get_errors({Everest::error::ErrorFilter(Everest::error::StateFilter::Active)});
            THEN("The result should contain specific errors") {
                std::vector<Everest::error::ErrorPtr> expected_errors({test_errors[3], test_errors[4], test_errors[5]});
                check_expected_errors_in_list(expected_errors, errors);
            }
        }
        WHEN("Getting all errors with OriginFilter") {
            auto errors = db.get_errors({Everest::error::ErrorFilter(
                Everest::error::OriginFilter("test_origin_module_a", "test_origin_implementation_a"))});
            THEN("The result should contain specific errors") {
                std::vector<Everest::error::ErrorPtr> expected_errors(
                    {test_errors[0], test_errors[2], test_errors[4], test_errors[6], test_errors[8], test_errors[10]});
                check_expected_errors_in_list(expected_errors, errors);
            }
        }
        WHEN("Getting all errors with TypeFilter") {
            auto errors = db.get_errors({Everest::error::ErrorFilter(Everest::error::TypeFilter("test_type_c"))});
            THEN("The result should contain specific errors") {
                std::vector<Everest::error::ErrorPtr> expected_errors(
                    {test_errors[2], test_errors[3], test_errors[4], test_errors[5], test_errors[9], test_errors[10]});
                check_expected_errors_in_list(expected_errors, errors);
            }
        }
        WHEN("Getting all errors with SeverityFilter") {
            auto errors = db.get_errors({Everest::error::ErrorFilter(Everest::error::SeverityFilter::MEDIUM_GE)});
            THEN("The result should contain specific errors") {
                std::vector<Everest::error::ErrorPtr> expected_errors({test_errors[4], test_errors[5], test_errors[6],
                                                                       test_errors[7], test_errors[8], test_errors[9],
                                                                       test_errors[10], test_errors[11]});
                check_expected_errors_in_list(expected_errors, errors);
            }
        }
        WHEN("Getting all errors with TimePeriodFilter") {
            auto errors = db.get_errors({Everest::error::ErrorFilter(
                Everest::error::TimePeriodFilter{date::utc_clock::now() + std::chrono::minutes(150),
                                                 date::utc_clock::now() + std::chrono::minutes(270)})});
            THEN("The result should contain specific errors") {
                std::vector<Everest::error::ErrorPtr> expected_errors({test_errors[3], test_errors[4]});
                check_expected_errors_in_list(expected_errors, errors);
            }
        }
        WHEN("Getting all errors with HandleFilter") {
            auto errors =
                db.get_errors({Everest::error::ErrorFilter(Everest::error::HandleFilter(test_errors[4]->uuid))});
            THEN("The result should contain specific errors") {
                std::vector<Everest::error::ErrorPtr> expected_errors({test_errors[4]});
                check_expected_errors_in_list(expected_errors, errors);
            }
        }
        WHEN("Getting all errors with multiple filters") {
            auto errors = db.get_errors({Everest::error::ErrorFilter(Everest::error::StateFilter::Active),
                                         Everest::error::ErrorFilter(Everest::error::OriginFilter(
                                             "test_origin_module_a", "test_origin_implementation_a"))});
            THEN("The result should contain specific errors") {
                std::vector<Everest::error::ErrorPtr> expected_errors({test_errors[4]});
                check_expected_errors_in_list(expected_errors, errors);
            }
        }
        WHEN("Filtering all errors out") {
            auto errors = db.get_errors({
                Everest::error::ErrorFilter(Everest::error::StateFilter::ClearedByModule),
                Everest::error::ErrorFilter(
                    Everest::error::OriginFilter("test_origin_module_a", "test_origin_implementation_a")),
                Everest::error::ErrorFilter(Everest::error::TypeFilter("test_type_c")),
                Everest::error::ErrorFilter(Everest::error::SeverityFilter::HIGH_GE),
            });
            THEN("The result should contain no errors") {
                REQUIRE(errors.empty());
            }
        }

        WHEN("Edit error type") {
            std::list<Everest::error::ErrorFilter> filters = {
                Everest::error::ErrorFilter(Everest::error::HandleFilter(test_errors[4]->uuid))};
            Everest::error::ErrorDatabase::EditErrorFunc edit_func = [](Everest::error::ErrorPtr error) {
                error->type = "new_type";
            };
            REQUIRE(db.get_errors(filters).size() > 0);
            db.edit_errors(filters, edit_func);
            THEN("The error should be edited") {
                auto errors = db.get_errors(filters);
                REQUIRE(errors.size() == 1);
                REQUIRE(errors.front()->type == "new_type");
            }
        }
        WHEN("An active error is updated") {
            std::list<Everest::error::ErrorFilter> filters = {
                Everest::error::ErrorFilter(Everest::error::HandleFilter(test_errors[4]->uuid))};
            const auto stored = *db.get_errors(filters).front();
            auto update = stored;
            update.message = "updated message";
            update.description = "updated description";
            update.vendor_id = "updated vendor";
            db.edit_errors(filters, [&update](Everest::error::ErrorPtr error) {
                Everest::error::update_error_attributes(*error, update);
            });
            THEN("The stored error describes itself as updated and is otherwise unchanged") {
                auto errors = db.get_errors(filters);
                REQUIRE(errors.size() == 1);
                REQUIRE(errors.front()->message == "updated message");
                REQUIRE(errors.front()->description == "updated description");
                REQUIRE(errors.front()->vendor_id == "updated vendor");
                REQUIRE(errors.front()->type == stored.type);
                REQUIRE(errors.front()->state == stored.state);
                REQUIRE(errors.front()->timestamp == stored.timestamp);
            }
        }
        WHEN("An active error is cleared with a trigger value") {
            std::list<Everest::error::ErrorFilter> filters = {
                Everest::error::ErrorFilter(Everest::error::HandleFilter(test_errors[4]->uuid))};
            const auto stored = *db.get_errors(filters).front();
            auto cleared = stored;
            cleared.state = Everest::error::State::ClearedByModule;
            cleared.trigger_value = Everest::error::TriggerValue{"70.1 degC"};
            db.edit_errors(filters, [&cleared](Everest::error::ErrorPtr error) {
                Everest::error::take_over_cleared_error(*error, cleared);
            });
            THEN("The stored error is cleared and carries the trigger value") {
                auto errors = db.get_errors(filters);
                REQUIRE(errors.size() == 1);
                REQUIRE(errors.front()->state == Everest::error::State::ClearedByModule);
                REQUIRE(errors.front()->trigger_value.has_value());
                REQUIRE(errors.front()->trigger_value.value().text_repr == "70.1 degC");
                REQUIRE(errors.front()->message == stored.message);
                REQUIRE(errors.front()->timestamp == stored.timestamp);
            }
        }
        WHEN("Edit error state") {
            std::list<Everest::error::ErrorFilter> filters = {
                Everest::error::ErrorFilter(Everest::error::HandleFilter(test_errors[4]->uuid))};
            Everest::error::ErrorDatabase::EditErrorFunc edit_func = [](Everest::error::ErrorPtr error) {
                error->state = Everest::error::State::ClearedByModule;
            };
            REQUIRE(db.get_errors(filters).size() > 0);
            db.edit_errors(filters, edit_func);
            THEN("The error should be edited") {
                auto errors = db.get_errors(filters);
                REQUIRE(errors.size() == 1);
                REQUIRE(errors.front()->state == Everest::error::State::ClearedByModule);
                REQUIRE(errors.front()->trigger_value.has_value());
                REQUIRE(errors.front()->trigger_value.value().text_repr == "");
                REQUIRE(errors.front()->origin.mapping.has_value());
                REQUIRE(errors.front()->origin.mapping.value().evse == 1);
                REQUIRE(errors.front()->origin.mapping.value().connector == 1);
            }
        }
        WHEN("Edit error severity") {
            std::list<Everest::error::ErrorFilter> filters = {
                Everest::error::ErrorFilter(Everest::error::HandleFilter(test_errors[4]->uuid))};
            Everest::error::ErrorDatabase::EditErrorFunc edit_func = [](Everest::error::ErrorPtr error) {
                error->severity = Everest::error::Severity::High;
            };
            REQUIRE(db.get_errors(filters).size() > 0);
            db.edit_errors(filters, edit_func);
            THEN("The error should be edited") {
                auto errors = db.get_errors(filters);
                REQUIRE(errors.size() == 1);
                REQUIRE(errors.front()->severity == Everest::error::Severity::High);
            }
        }
        WHEN("Edit error message") {
            std::list<Everest::error::ErrorFilter> filters = {
                Everest::error::ErrorFilter(Everest::error::HandleFilter(test_errors[4]->uuid))};
            Everest::error::ErrorDatabase::EditErrorFunc edit_func = [](Everest::error::ErrorPtr error) {
                error->message = "new_message";
            };
            REQUIRE(db.get_errors(filters).size() > 0);
            db.edit_errors(filters, edit_func);
            THEN("The error should be edited") {
                auto errors = db.get_errors(filters);
                REQUIRE(errors.size() == 1);
                REQUIRE(errors.front()->message == "new_message");
            }
        }
        WHEN("Edit error description") {
            std::list<Everest::error::ErrorFilter> filters = {
                Everest::error::ErrorFilter(Everest::error::HandleFilter(test_errors[4]->uuid))};
            Everest::error::ErrorDatabase::EditErrorFunc edit_func = [](Everest::error::ErrorPtr error) {
                error->description = "new_description";
            };
            REQUIRE(db.get_errors(filters).size() > 0);
            db.edit_errors(filters, edit_func);
            THEN("The error should be edited") {
                auto errors = db.get_errors(filters);
                REQUIRE(errors.size() == 1);
                REQUIRE(errors.front()->description == "new_description");
            }
        }
        WHEN("Edit error origin") {
            std::list<Everest::error::ErrorFilter> filters = {
                Everest::error::ErrorFilter(Everest::error::HandleFilter(test_errors[4]->uuid))};
            Everest::error::ErrorDatabase::EditErrorFunc edit_func = [](Everest::error::ErrorPtr error) {
                error->origin = ImplementationIdentifier("new_origin_module", "new_origin_implementation");
            };
            REQUIRE(db.get_errors(filters).size() > 0);
            db.edit_errors(filters, edit_func);
            THEN("The error should be edited") {
                auto errors = db.get_errors(filters);
                REQUIRE(errors.size() == 1);
                REQUIRE(errors.front()->origin ==
                        ImplementationIdentifier("new_origin_module", "new_origin_implementation"));
            }
        }
        WHEN("Edit error timestamp") {
            std::list<Everest::error::ErrorFilter> filters = {
                Everest::error::ErrorFilter(Everest::error::HandleFilter(test_errors[4]->uuid))};
            auto new_timestamp = date::utc_clock::now() + std::chrono::hours(10);
            Everest::error::ErrorDatabase::EditErrorFunc edit_func = [&new_timestamp](Everest::error::ErrorPtr error) {
                error->timestamp = new_timestamp;
            };
            REQUIRE(db.get_errors(filters).size() > 0);
            db.edit_errors(filters, edit_func);
            THEN("The error should be edited") {
                auto errors = db.get_errors(filters);
                REQUIRE(errors.size() == 1);
                REQUIRE(Everest::Date::to_rfc3339(errors.front()->timestamp) ==
                        Everest::Date::to_rfc3339(new_timestamp));
            }
        }
        WHEN("Edit error uuid") {
            Everest::error::UUID new_uuid;
            std::list<Everest::error::ErrorFilter> filters = {
                Everest::error::ErrorFilter(Everest::error::HandleFilter(test_errors[4]->uuid))};
            Everest::error::ErrorDatabase::EditErrorFunc edit_func = [&new_uuid](Everest::error::ErrorPtr error) {
                error->uuid = new_uuid;
            };
            REQUIRE(db.get_errors(filters).size() > 0);
            db.edit_errors(filters, edit_func);
            THEN("The error should be edited") {
                auto errors = db.get_errors(filters);
                REQUIRE(errors.size() == 0);
                errors = db.get_errors({Everest::error::ErrorFilter(Everest::error::HandleFilter(new_uuid))});
                REQUIRE(errors.size() == 1);
            }
        }

        WHEN("Remove error") {
            std::list<Everest::error::ErrorFilter> filters = {
                Everest::error::ErrorFilter(Everest::error::HandleFilter(test_errors[4]->uuid))};
            REQUIRE(db.get_errors(filters).size() > 0);
            db.remove_errors(filters);
            THEN("The error should be removed") {
                auto errors = db.get_errors(filters);
                REQUIRE(errors.size() == 0);
            }
        }
        WHEN("Remove multiple errors") {
            std::list<Everest::error::ErrorFilter> filters = {
                Everest::error::ErrorFilter(Everest::error::StateFilter::Active),
                Everest::error::ErrorFilter(
                    Everest::error::OriginFilter("test_origin_module_c", "test_origin_implementation_c"))};
            REQUIRE(db.get_errors(filters).size() > 0);
            db.remove_errors(filters);
            THEN("The errors should be removed") {
                auto errors = db.get_errors(filters);
                REQUIRE(errors.size() == 0);
            }
        }
        WHEN("Remove all errors") {
            std::list<Everest::error::ErrorFilter> filters = {};
            REQUIRE(db.get_errors(filters).size() > 0);
            db.remove_errors(filters);
            THEN("The errors should be removed") {
                auto errors = db.get_errors(filters);
                REQUIRE(errors.size() == 0);
            }
        }

        const std::string injection = "x' OR '1'='1";
        WHEN("Getting errors with SQL in string filters") {
            THEN("The filter values should not be interpreted as SQL") {
                REQUIRE(db.get_errors({Everest::error::ErrorFilter(Everest::error::TypeFilter(injection))}).empty());
                REQUIRE(db.get_errors({Everest::error::ErrorFilter(Everest::error::OriginFilter(injection, injection))})
                            .empty());
                REQUIRE(db.get_errors({Everest::error::ErrorFilter(Everest::error::HandleFilter(injection))}).empty());
                REQUIRE(db.get_errors({Everest::error::ErrorFilter(Everest::error::SubTypeFilter(injection))}).empty());
                REQUIRE(
                    db.get_errors({Everest::error::ErrorFilter(Everest::error::VendorIdFilter(injection))}).empty());
            }
        }
        WHEN("Removing errors with SQL in the handle filter") {
            db.remove_errors({Everest::error::ErrorFilter(Everest::error::HandleFilter(injection))});
            THEN("No error should be removed") {
                check_expected_errors_in_list(test_errors, db.get_errors(std::list<Everest::error::ErrorFilter>()));
            }
        }
        WHEN("Editing errors with a stacked SQL statement in the handle filter") {
            const auto edited = db.edit_errors(
                {Everest::error::ErrorFilter(Everest::error::HandleFilter("x'); DROP TABLE errors; --"))},
                [](Everest::error::ErrorPtr error) { error->state = Everest::error::State::ClearedByModule; });
            THEN("No error should be edited and the table should be intact") {
                REQUIRE(edited.empty());
                check_expected_errors_in_list(test_errors, db.get_errors(std::list<Everest::error::ErrorFilter>()));
            }
        }
        WHEN("Adding an error with a quote in its type") {
            std::vector<Everest::error::ErrorPtr> quoted_errors = {std::make_shared<Everest::error::Error>(
                "test_type_'quoted'", "test_sub_type", "test_message", "test_description",
                ImplementationIdentifier("test_origin_module", "test_origin_implementation"), "everest-test",
                Everest::error::Severity::Low, date::utc_clock::now(), Everest::error::UUID(),
                Everest::error::State::Active)};
            db.add_error(quoted_errors.at(0));
            THEN("Filtering by that type should find exactly this error") {
                check_expected_errors_in_list(
                    quoted_errors,
                    db.get_errors({Everest::error::ErrorFilter(Everest::error::TypeFilter("test_type_'quoted'"))}));
            }
        }
    }
}
