// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#ifndef REMOTE_START_VALIDATOR_OCPP_REMOTE_START_VALIDATOR_IMPL_HPP
#define REMOTE_START_VALIDATOR_OCPP_REMOTE_START_VALIDATOR_IMPL_HPP

//
// AUTO GENERATED - MARKED REGIONS WILL BE KEPT
// template version 7
//

#include <generated/interfaces/ocpp_remote_start_validator/Implementation.hpp>

#include "../ocpp_consumer_API.hpp"

// ev@75ac1216-19eb-4182-a85c-820f1fc2c091:v1
// insert your custom include headers here
// ev@75ac1216-19eb-4182-a85c-820f1fc2c091:v1

namespace module {
namespace remote_start_validator {

struct Conf {};

class ocpp_remote_start_validatorImpl : public ocpp_remote_start_validatorImplBase {
public:
    ocpp_remote_start_validatorImpl() = delete;
    ocpp_remote_start_validatorImpl(Everest::ModuleAdapter* ev, const Everest::PtrContainer<ocpp_consumer_API>& mod,
                                    Conf& config) :
        ocpp_remote_start_validatorImplBase(ev, "remote_start_validator"), mod(mod), config(config){};

    // ev@8ea32d28-373f-4c90-ae5e-b4fcc74e2a61:v1
    // insert your public definitions here
    // ev@8ea32d28-373f-4c90-ae5e-b4fcc74e2a61:v1

protected:
    // command handler functions (virtual)
    virtual types::ocpp::RemoteStartValidationResponse
    handle_validate_remote_start(types::ocpp::RemoteStartValidationRequest& request) override;
    virtual void handle_remote_start_result(types::ocpp::RemoteStartResult& result) override;

    // ev@d2d1847a-7b88-41dd-ad07-92785f06f5c4:v1
    // insert your protected definitions here
    // ev@d2d1847a-7b88-41dd-ad07-92785f06f5c4:v1

private:
    const Everest::PtrContainer<ocpp_consumer_API>& mod;
    const Conf& config;

    virtual void init() override;
    virtual void ready() override;
    void shutdown() override;

    // ev@3370e4dd-95f4-47a9-aaec-ea76f34a66c9:v1
    // insert your private definitions here
    // ev@3370e4dd-95f4-47a9-aaec-ea76f34a66c9:v1
};

// ev@3d7da0ad-02c2-493d-9920-0bbbd56b9876:v1
// insert other definitions here
// ev@3d7da0ad-02c2-493d-9920-0bbbd56b9876:v1

} // namespace remote_start_validator
} // namespace module

#endif // REMOTE_START_VALIDATOR_OCPP_REMOTE_START_VALIDATOR_IMPL_HPP
