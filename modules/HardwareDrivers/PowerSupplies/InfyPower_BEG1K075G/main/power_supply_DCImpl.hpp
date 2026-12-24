// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#ifndef MAIN_POWER_SUPPLY_DC_IMPL_HPP
#define MAIN_POWER_SUPPLY_DC_IMPL_HPP

//
// AUTO GENERATED - MARKED REGIONS WILL BE KEPT
// template version 3
//

#include <generated/interfaces/power_supply_DC/Implementation.hpp>

#include "../InfyPower_BEG1K075G.hpp"

// ev@75ac1216-19eb-4182-a85c-820f1fc2c091:v1
// insert your custom include headers here
#include <atomic>
#include <optional>
// ev@75ac1216-19eb-4182-a85c-820f1fc2c091:v1

namespace module {
namespace main {

struct Conf {};

class power_supply_DCImpl : public power_supply_DCImplBase {
public:
    power_supply_DCImpl() = delete;
    power_supply_DCImpl(Everest::ModuleAdapter* ev, const Everest::PtrContainer<InfyPower_BEG1K075G>& mod,
                        Conf& config) :
        power_supply_DCImplBase(ev, "main"), mod(mod), config(config){};

    // ev@8ea32d28-373f-4c90-ae5e-b4fcc74e2a61:v1
    // insert your public definitions here
    // ev@8ea32d28-373f-4c90-ae5e-b4fcc74e2a61:v1

protected:
    // command handler functions (virtual)
    virtual void handle_setMode(types::power_supply_DC::Mode& mode,
                                types::power_supply_DC::ChargingPhase& phase) override;
    virtual void handle_setExportVoltageCurrent(double& voltage, double& current) override;
    virtual void handle_setImportVoltageCurrent(double& voltage, double& current) override;

    // ev@d2d1847a-7b88-41dd-ad07-92785f06f5c4:v1
    // insert your protected definitions here
    // ev@d2d1847a-7b88-41dd-ad07-92785f06f5c4:v1

private:
    [[maybe_unused]] const Everest::PtrContainer<InfyPower_BEG1K075G>& mod;
    [[maybe_unused]] const Conf& config;

    virtual void init() override;
    virtual void ready() override;

    // ev@3370e4dd-95f4-47a9-aaec-ea76f34a66c9:v1
    std::mutex settings_mutex;
    double exportVoltage{0.};
    double exportCurrentLimit{0.};
    double minImportVoltage{0.};
    double importCurrentLimit{0.};
    types::power_supply_DC::Capabilities caps;

    types::power_supply_DC::Mode last_publish_mode{types::power_supply_DC::Mode::Off};
    std::atomic<types::power_supply_DC::Mode> commanded_mode{types::power_supply_DC::Mode::Off};
    std::optional<double> last_logged_export_voltage;
    std::optional<double> last_logged_export_current;
    std::optional<double> last_logged_import_voltage;
    std::optional<double> last_logged_import_current;
    // The modules do not regulate to 0 A, so a 0 A request switches the DC side off instead.
    bool off_for_zero_current{false};
    void apply_setpoint(double voltage, double current, types::power_supply_DC::Mode setpoint_mode);

    std::mutex communication_mutex;
    bool is_ready{false};
    bool can_connected{true};
    void update_communication_fault();
    // ev@3370e4dd-95f4-47a9-aaec-ea76f34a66c9:v1
};

// ev@3d7da0ad-02c2-493d-9920-0bbbd56b9876:v1
// insert other definitions here
// ev@3d7da0ad-02c2-493d-9920-0bbbd56b9876:v1

} // namespace main
} // namespace module

#endif // MAIN_POWER_SUPPLY_DC_IMPL_HPP
