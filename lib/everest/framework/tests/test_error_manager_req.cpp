// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include <catch2/catch_all.hpp>

#include <memory>
#include <string>
#include <vector>

#include <utils/error.hpp>
#include <utils/error/error_database_map.hpp>
#include <utils/error/error_manager_req.hpp>
#include <utils/error/error_manager_req_global.hpp>
#include <utils/error/error_type_map.hpp>

namespace {

using Everest::error::Error;
using Everest::error::ErrorCallback;

const std::string ERROR_TYPE = "evse_manager/Inoperative";

Error make_error(const std::string& uuid, const std::string& description) {
    return Error{ERROR_TYPE,
                 "",
                 "a message",
                 description,
                 ImplementationIdentifier("evse_manager_1", "evse"),
                 "com.example",
                 Everest::error::Severity::High,
                 Everest::Date::from_rfc3339("2026-10-13T10:00:00.000Z"),
                 Everest::error::UUID(uuid),
                 Everest::error::State::Active};
}

std::shared_ptr<Everest::error::ErrorTypeMap> error_type_map() {
    auto result = std::make_shared<Everest::error::ErrorTypeMap>();
    result->load_error_types_map({{ERROR_TYPE, "Charging is not possible"}});
    return result;
}

struct Notifications {
    std::vector<Error> raised;
    std::vector<Error> cleared;
    std::vector<Error> updated;

    ErrorCallback on_raised = [this](const Error& error) { raised.push_back(error); };
    ErrorCallback on_cleared = [this](const Error& error) { cleared.push_back(error); };
    ErrorCallback on_updated = [this](const Error& error) { updated.push_back(error); };
};

} // namespace

SCENARIO("A requirement receives an active error once more") {
    const auto database = std::make_shared<Everest::error::ErrorDatabaseMap>();
    ErrorCallback publish_raised;
    Everest::error::ErrorManagerReq manager(error_type_map(), database, {ERROR_TYPE},
                                            [&publish_raised](const Everest::error::ErrorType&,
                                                              const ErrorCallback& raised,
                                                              const ErrorCallback&) { publish_raised = raised; });

    Notifications with_update_callback;
    Notifications without_update_callback;
    manager.subscribe_error(ERROR_TYPE, with_update_callback.on_raised, with_update_callback.on_cleared,
                            with_update_callback.on_updated);
    manager.subscribe_all_errors(without_update_callback.on_raised, without_update_callback.on_cleared);

    publish_raised(make_error("the-uuid", "one cause"));

    WHEN("It has the uuid of the active error") {
        publish_raised(make_error("the-uuid", "two causes"));

        THEN("A subscriber with an update callback is notified of the update") {
            CHECK(with_update_callback.raised.size() == 1);
            REQUIRE(with_update_callback.updated.size() == 1);
            CHECK(with_update_callback.updated.front().description == "two causes");
        }
        THEN("A subscriber without an update callback is not notified") {
            CHECK(without_update_callback.raised.size() == 1);
            CHECK(without_update_callback.cleared.empty());
        }
        THEN("The error database holds the updated error") {
            const auto active = database->get_errors({});
            REQUIRE(active.size() == 1);
            CHECK(active.front()->description == "two causes");
        }
    }

    WHEN("It has another uuid") {
        publish_raised(make_error("another-uuid", "two causes"));

        THEN("It is ignored") {
            CHECK(with_update_callback.raised.size() == 1);
            CHECK(with_update_callback.updated.empty());
            CHECK(database->get_errors({}).front()->description == "one cause");
        }
    }
}

SCENARIO("A global subscriber receives an active error once more") {
    const auto database = std::make_shared<Everest::error::ErrorDatabaseMap>();
    ErrorCallback publish_raised;
    Everest::error::ErrorManagerReqGlobal manager(
        error_type_map(), database,
        [&publish_raised](const ErrorCallback& raised, const ErrorCallback&) { publish_raised = raised; });

    Notifications with_update_callback;
    Notifications without_update_callback;
    manager.subscribe_global_all_errors(with_update_callback.on_raised, with_update_callback.on_cleared,
                                        with_update_callback.on_updated);
    manager.subscribe_global_all_errors(without_update_callback.on_raised, without_update_callback.on_cleared);

    publish_raised(make_error("the-uuid", "one cause"));
    publish_raised(make_error("the-uuid", "two causes"));

    THEN("A subscriber with an update callback is notified of the update") {
        CHECK(with_update_callback.raised.size() == 1);
        REQUIRE(with_update_callback.updated.size() == 1);
        CHECK(with_update_callback.updated.front().description == "two causes");
    }
    THEN("A subscriber without an update callback is not notified") {
        CHECK(without_update_callback.raised.size() == 1);
    }
    THEN("The error database holds the updated error") {
        CHECK(database->get_errors({}).front()->description == "two causes");
    }
}
