// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#ifndef EVSE_SECURITY_HPP
#define EVSE_SECURITY_HPP

//
// AUTO GENERATED - MARKED REGIONS WILL BE KEPT
// template version 3
//

#include "ld-ev.hpp"

// headers for provided interface implementations
#include <generated/interfaces/evse_security/Implementation.hpp>

// ev@4bf81b14-a215-475c-a1d3-0a484ae48918:v1
// insert your custom include headers here
// ev@4bf81b14-a215-475c-a1d3-0a484ae48918:v1

namespace module {

struct Conf {
    std::string csms_ca_bundle;
    std::string mf_ca_bundle;
    std::string mo_ca_bundle;
    std::string v2g_ca_bundle;
    std::string csms_leaf_cert_directory;
    std::string csms_leaf_key_directory;
    std::string secc_leaf_cert_directory;
    std::string secc_leaf_key_directory;
    std::string private_key_password;
    int max_fs_usage_bytes;
    int max_fs_certificate_store_entries;
    int csr_expiry_s;
    int garbage_collect_time_s;
    std::string cert_profiles_dir;
    std::string cert_profiles_mode;
};

class EvseSecurity : public Everest::ModuleBase {
public:
    EvseSecurity() = delete;
    EvseSecurity(const ModuleInfo& info, Everest::TelemetryProvider& telemetry,
                 std::unique_ptr<evse_securityImplBase> p_main, Conf& config) :
        ModuleBase(info), telemetry(telemetry), p_main(std::move(p_main)), config(config){};

    Everest::TelemetryProvider& telemetry;
    const std::unique_ptr<evse_securityImplBase> p_main;
    const Conf& config;

    // ev@1fce4c5e-0ab8-41bb-90f7-14277703d2ac:v1
    // insert your public definitions here
    // ev@1fce4c5e-0ab8-41bb-90f7-14277703d2ac:v1

protected:
    // ev@4714b2ab-a24f-4b95-ab81-36439e1478de:v1
    // insert your protected definitions here
    // ev@4714b2ab-a24f-4b95-ab81-36439e1478de:v1

private:
    friend class LdEverest;
    void init();
    void ready();
    void shutdown();

    // ev@211cfdbe-f69a-4cd6-a4ec-f8aaa3d1b6c8:v1
    // insert your private definitions here
    // ev@211cfdbe-f69a-4cd6-a4ec-f8aaa3d1b6c8:v1
};

// ev@087e516b-124c-48df-94fb-109508c7cda9:v1
// insert other definitions here
// ev@087e516b-124c-48df-94fb-109508c7cda9:v1

} // namespace module

#endif // EVSE_SECURITY_HPP
