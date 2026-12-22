// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#ifndef ERROR_HISTORY_ERROR_HISTORY_IMPL_HPP
#define ERROR_HISTORY_ERROR_HISTORY_IMPL_HPP

//
// AUTO GENERATED - MARKED REGIONS WILL BE KEPT
// template version 7
//

#include <generated/interfaces/error_history/Implementation.hpp>

#include "../ErrorHistory.hpp"

// ev@75ac1216-19eb-4182-a85c-820f1fc2c091:v1
#include "../ErrorDatabaseSqlite.hpp"
// ev@75ac1216-19eb-4182-a85c-820f1fc2c091:v1

namespace module {
namespace error_history {

struct Conf {
    std::string database_path;
};

class error_historyImpl : public error_historyImplBase {
public:
    error_historyImpl() = delete;
    error_historyImpl(Everest::ModuleAdapter* ev, const Everest::PtrContainer<ErrorHistory>& mod, Conf& config) :
        error_historyImplBase(ev, "error_history"), mod(mod), config(config){};

    // ev@8ea32d28-373f-4c90-ae5e-b4fcc74e2a61:v1
    friend class ErrorDatabaseSqlite; // for write access to db
    // ev@8ea32d28-373f-4c90-ae5e-b4fcc74e2a61:v1

protected:
    // command handler functions (virtual)
    virtual std::vector<types::error_history::ErrorObject>
    handle_get_errors(types::error_history::FilterArguments& filters) override;

    // ev@d2d1847a-7b88-41dd-ad07-92785f06f5c4:v1
    // insert your protected definitions here
    // ev@d2d1847a-7b88-41dd-ad07-92785f06f5c4:v1

private:
    [[maybe_unused]] const Everest::PtrContainer<ErrorHistory>& mod;
    [[maybe_unused]] const Conf& config;

    virtual void init() override;
    virtual void ready() override;
    void shutdown() override;

    // ev@3370e4dd-95f4-47a9-aaec-ea76f34a66c9:v1
    // insert your private definitions here
    void handle_global_all_errors(const Everest::error::Error& error);
    void handle_global_all_errors_cleared(const Everest::error::Error& error);
    void handle_global_all_errors_updated(const Everest::error::Error& error);

    std::shared_ptr<ErrorDatabaseSqlite> db;
    // ev@3370e4dd-95f4-47a9-aaec-ea76f34a66c9:v1
};

// ev@3d7da0ad-02c2-493d-9920-0bbbd56b9876:v1
// insert other definitions here
// ev@3d7da0ad-02c2-493d-9920-0bbbd56b9876:v1

} // namespace error_history
} // namespace module

#endif // ERROR_HISTORY_ERROR_HISTORY_IMPL_HPP
