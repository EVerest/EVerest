// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#ifndef UTILS_ERROR_MANAGER_REQ_GLOBAL_HPP
#define UTILS_ERROR_MANAGER_REQ_GLOBAL_HPP

#include <utils/error.hpp>

#include <list>
#include <map>
#include <memory>

namespace Everest {
namespace error {

struct ErrorDatabase;
struct ErrorTypeMap;

class ErrorManagerReqGlobal {
public:
    /// \brief Subscribes the given callback to every state update of every error: raised, cleared and updated
    using SubscribeGlobalAllErrorsFunc = std::function<void(const ErrorCallback&)>;

    ErrorManagerReqGlobal(std::shared_ptr<ErrorTypeMap> error_type_map, std::shared_ptr<ErrorDatabase> error_database,
                          SubscribeGlobalAllErrorsFunc subscribe_global_all_errors_func);

    /// \param update_callback Called when an active error is updated; without it, updates are not notified
    void subscribe_global_all_errors(const ErrorCallback& callback, const ErrorCallback& clear_callback,
                                     const ErrorCallback& update_callback = nullptr);

private:
    struct Subscription {
        Subscription(const ErrorCallback& callback, const ErrorCallback& clear_callback,
                     const ErrorCallback& update_callback);
        ErrorCallback callback;
        ErrorCallback clear_callback;
        ErrorCallback update_callback;
    };

    void on_error_message(const Error& error);
    void on_error_raised(const Error& error);
    void on_error_cleared(const Error& error);
    void on_error_updated(const Error& error);

    std::shared_ptr<ErrorTypeMap> error_type_map;
    std::shared_ptr<ErrorDatabase> database;

    SubscribeGlobalAllErrorsFunc subscribe_global_all_errors_func;

    std::list<Subscription> subscriptions;
};

} // namespace error
} // namespace Everest

#endif // UTILS_ERROR_MANAGER_REQ_GLOBAL_HPP
