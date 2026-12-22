// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#ifndef MAIN_OCPP_DEVICE_MODEL_IMPL_HPP
#define MAIN_OCPP_DEVICE_MODEL_IMPL_HPP

//
// AUTO GENERATED - MARKED REGIONS WILL BE KEPT
// template version 4
//

#include <generated/interfaces/ocpp_device_model/Implementation.hpp>

#include "../ocpp_device_model_API.hpp"

// ev@75ac1216-19eb-4182-a85c-820f1fc2c091:v1
// insert your custom include headers here
// ev@75ac1216-19eb-4182-a85c-820f1fc2c091:v1

namespace module {
namespace main {

struct Conf {};

class ocpp_device_modelImpl : public ocpp_device_modelImplBase {
public:
    ocpp_device_modelImpl() = delete;
    ocpp_device_modelImpl(Everest::ModuleAdapter* ev, const Everest::PtrContainer<ocpp_device_model_API>& mod,
                          Conf& config) :
        ocpp_device_modelImplBase(ev, "main"), mod(mod), config(config){};

    // ev@8ea32d28-373f-4c90-ae5e-b4fcc74e2a61:v1
    // insert your public definitions here
    // ev@8ea32d28-373f-4c90-ae5e-b4fcc74e2a61:v1

protected:
    // command handler functions (virtual)
    virtual types::ocpp_device_model::Registrations handle_get_registrations() override;
    virtual void handle_set_registration_result(types::ocpp_device_model::RegistrationResult& result) override;
    virtual types::ocpp::SetVariableStatusEnumType handle_set_value(types::ocpp_device_model::WriteRequest& request,
                                                                    std::string& request_id) override;

    // ev@d2d1847a-7b88-41dd-ad07-92785f06f5c4:v1
    // insert your protected definitions here
    // ev@d2d1847a-7b88-41dd-ad07-92785f06f5c4:v1

private:
    [[maybe_unused]] const Everest::PtrContainer<ocpp_device_model_API>& mod;
    [[maybe_unused]] const Conf& config;

    virtual void init() override;
    virtual void ready() override;
    void shutdown() override;

    // ev@3370e4dd-95f4-47a9-aaec-ea76f34a66c9:v1
    // insert your private definitions here
    int timeout_s{10};
    void publish_write_result(const types::ocpp_device_model::WriteRequest& request, const std::string& request_id,
                              types::ocpp::SetVariableStatusEnumType status);
    // ev@3370e4dd-95f4-47a9-aaec-ea76f34a66c9:v1
};

// ev@3d7da0ad-02c2-493d-9920-0bbbd56b9876:v1
// insert other definitions here
// ev@3d7da0ad-02c2-493d-9920-0bbbd56b9876:v1

} // namespace main
} // namespace module

#endif // MAIN_OCPP_DEVICE_MODEL_IMPL_HPP
