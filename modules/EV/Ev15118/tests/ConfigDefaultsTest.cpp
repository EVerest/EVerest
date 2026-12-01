// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include <gtest/gtest.h>

#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <everest/utils/yaml_loader.hpp>
#include <everest_api_types/ev_controller/codec.hpp>
#include <framework/ModuleAdapter.hpp>
#include <utils/config.hpp>

#include <iso15118/ev/session/sap_offer.hpp>

#include "ISO15118_evImpl.hpp"
#include "module_driver.hpp"
#include <everest/iso15118_ev_session/fake_controller.hpp>

namespace {

namespace fs = std::filesystem;

const fs::path source_root{EVEREST_SOURCE_DIR};

using module_driver::Driver;
using module_driver::TestImpl;

// The manager finds a manifest at <modules_dir>/<name>/manifest.yaml; the source tree groups
// modules by category, so this links every module of the tree into one flat directory.
class ConfigValidation {
public:
    ConfigValidation() {
        modules_dir = fs::temp_directory_path() / ("ev15118-config-defaults-" + std::to_string(::getpid()));
        fs::remove_all(modules_dir);
        fs::create_directories(modules_dir);
        // Modules sit at modules/<category>/<name> or modules/<category>/<group>/<name>.
        for (auto it = fs::recursive_directory_iterator(source_root / "modules");
             it != fs::recursive_directory_iterator(); ++it) {
            if (it.depth() == 3 and it->is_directory()) {
                it.disable_recursion_pending();
            } else if (it->path().filename() == "manifest.yaml") {
                const auto module_dir = it->path().parent_path();
                fs::create_directory_symlink(module_dir, modules_dir / module_dir.filename());
            }
        }
    }

    ~ConfigValidation() {
        fs::remove_all(modules_dir);
    }

    Everest::ValidatedModuleConfigurations validate(const nlohmann::json& config) const {
        Everest::ConfigParseSettings settings;
        settings.schemas_dir = source_root / "lib/everest/framework/schemas";
        settings.interfaces_dir = source_root / "interfaces";
        settings.types_dir = source_root / "types";
        settings.errors_dir = source_root / "errors";
        settings.modules_dir = modules_dir;
        settings.configs_dir = source_root / "config";
        return Everest::validate_module_configs(settings, config);
    }

private:
    fs::path modules_dir;
};

std::string resolved_string(const Everest::ValidatedModuleConfigurations& validated, const std::string& module_id,
                            const std::string& name) {
    for (const auto& parameter : validated.module_configs.at(module_id).configuration_parameters.at("!module")) {
        if (parameter.name == name) {
            return std::get<std::string>(parameter.value);
        }
    }
    throw std::out_of_range("no resolved config parameter " + name);
}

// The SAP offer of the first session a module with these protocol settings starts.
std::vector<iso15118::ProtocolId> offered_protocols(const Everest::ValidatedModuleConfigurations& validated) {
    fake_controller::reset();
    module::Conf conf{};
    conf.device = "lo";
    conf.evcc_id = "EVTESTID01";
    conf.control_mode = "Dynamic";
    conf.cpd_rounds = 1;
    conf.supported_protocols = resolved_string(validated, "car", "supported_protocols");

    Everest::ModuleAdapter adapter{};
    adapter.publish = [](const std::string&, const std::string&, const Value&) {};
    module_driver::stub_lookups(adapter);
    ModuleInfo info{};
    module::ev::Conf impl_conf{};
    Everest::PtrContainer<module::Ev15118> mod;
    auto owned = std::make_unique<TestImpl>(&adapter, mod, impl_conf);
    auto* impl = owned.get();
    auto module = std::make_unique<module::Ev15118>(info, std::move(owned), conf);
    mod.set(module.get());
    Driver{info}.ready(*impl);
    module_driver::set_sane_dc_params(*impl);

    auto mode = types::iso15118::EnergyTransferMode::DC;
    types::iso15118::SelectedPaymentOption payment{};
    double departure_time = 0;
    double e_amount = 0;
    EXPECT_TRUE(impl->handle_start_charging(mode, payment, departure_time, e_amount));
    EXPECT_TRUE(module_driver::eventually([] { return not fake_controller::constructions().empty(); }));
    module.reset();
    const auto constructions = fake_controller::constructions();
    EXPECT_EQ(constructions.size(), 1u);
    return constructions.empty() ? std::vector<iso15118::ProtocolId>{} : constructions.front().protocols;
}

nlohmann::json ev15118_config(const nlohmann::json& config_module) {
    return {{"active_modules", {{"car", {{"module", "Ev15118"}, {"config_module", config_module}}}}}};
}

TEST(ConfigDefaults, NothingIsOfferedByDefault) {
    const ConfigValidation validation;
    const auto validated = validation.validate(ev15118_config(nlohmann::json::object()));
    EXPECT_EQ(resolved_string(validated, "car", "supported_protocols"), "");
}

TEST(ConfigDefaults, ConfigListingOnlyIso2OffersIso2Alone) {
    const ConfigValidation validation;
    const auto validated = validation.validate(ev15118_config({{"supported_protocols", "ISO15118_2"}}));
    EXPECT_EQ(offered_protocols(validated), std::vector<iso15118::ProtocolId>{iso15118::ProtocolId::ISO15118_2});
}

TEST(ConfigDefaults, ListOrderIsTheSapPriority) {
    const ConfigValidation validation;
    const auto validated = validation.validate(ev15118_config({{"supported_protocols", "ISO15118_2,ISO15118_20"}}));
    const auto protocols = offered_protocols(validated);
    EXPECT_EQ(protocols,
              (std::vector<iso15118::ProtocolId>{iso15118::ProtocolId::ISO15118_2, iso15118::ProtocolId::ISO15118_20}));

    iso15118::ev::session::SapOfferInput input;
    input.preferences.protocols = protocols;
    const auto offer = iso15118::ev::session::build_sap_offer(input);
    ASSERT_EQ(offer.size(), 2u);
    EXPECT_EQ(offer[0].entry.protocol_namespace, iso15118::ISO2_NAMESPACE);
    EXPECT_EQ(offer[0].entry.priority, 1);
    EXPECT_EQ(offer[1].protocol, iso15118::ProtocolId::ISO15118_20);
    EXPECT_EQ(offer[1].entry.priority, 2);
}

TEST(ConfigDefaults, SpacesAroundEntriesAreIgnored) {
    const ConfigValidation validation;
    const auto validated = validation.validate(ev15118_config({{"supported_protocols", " ISO15118_20 , DIN70121"}}));
    EXPECT_EQ(offered_protocols(validated),
              (std::vector<iso15118::ProtocolId>{iso15118::ProtocolId::ISO15118_20, iso15118::ProtocolId::DIN70121}));
}

struct PaymentCase {
    bool enable_pnc;
    std::optional<types::iso15118::PaymentOption> explicit_payment;
    std::vector<iso15118::ev::config::Payment> expected;
};

class PaymentPreferences : public ::testing::TestWithParam<PaymentCase> {};

TEST_P(PaymentPreferences, StartChargingPassesOrderedPreferences) {
    fake_controller::reset();
    module::Conf conf{};
    conf.device = "lo";
    conf.evcc_id = "EVTESTID01";
    conf.control_mode = "Dynamic";
    conf.cpd_rounds = 1;
    conf.supported_protocols = "ISO15118_2,ISO15118_20";
    conf.enable_pnc = GetParam().enable_pnc;
    conf.allow_pnc_without_tls = true;
    Everest::ModuleAdapter adapter{};
    adapter.publish = [](const std::string&, const std::string&, const Value&) {};
    module_driver::stub_lookups(adapter);
    ModuleInfo info{};
    module::ev::Conf impl_conf{};
    Everest::PtrContainer<module::Ev15118> mod;
    auto owned = std::make_unique<TestImpl>(&adapter, mod, impl_conf);
    auto* impl = owned.get();
    auto module = std::make_unique<module::Ev15118>(info, std::move(owned), conf);
    mod.set(module.get());
    Driver{info}.ready(*impl);
    module_driver::set_sane_dc_params(*impl);
    auto mode = types::iso15118::EnergyTransferMode::DC;
    types::iso15118::SelectedPaymentOption payment{};
    payment.payment_option = GetParam().explicit_payment;
    double departure_time = 0;
    double e_amount = 0;
    ASSERT_TRUE(impl->handle_start_charging(mode, payment, departure_time, e_amount));
    ASSERT_TRUE(module_driver::eventually([] { return !fake_controller::constructions().empty(); }));
    module.reset();
    const auto constructions = fake_controller::constructions();
    ASSERT_EQ(constructions.size(), 1u);
    const auto& preferences = constructions.front().config.preferences;
    EXPECT_EQ(preferences.protocols,
              (std::vector<iso15118::ProtocolId>{iso15118::ProtocolId::ISO15118_2, iso15118::ProtocolId::ISO15118_20}));
    EXPECT_EQ(preferences.services, (std::vector<iso15118::ev::config::Service>{iso15118::ev::config::Service::DC}));
    EXPECT_EQ(preferences.transfer_modes,
              (std::vector<iso15118::ev::config::TransferMode>{iso15118::ev::config::TransferMode::DC_extended}));
    EXPECT_EQ(preferences.payment, GetParam().expected);
}

using Payment = iso15118::ev::config::Payment;
using ApiPayment = types::iso15118::PaymentOption;
INSTANTIATE_TEST_SUITE_P(Choices, PaymentPreferences,
                         ::testing::Values(PaymentCase{true, ApiPayment::Contract, {Payment::Contract}},
                                           PaymentCase{true, ApiPayment::ExternalPayment, {Payment::ExternalPayment}},
                                           PaymentCase{
                                               true, std::nullopt, {Payment::Contract, Payment::ExternalPayment}},
                                           PaymentCase{false, std::nullopt, {Payment::ExternalPayment}},
                                           PaymentCase{false, ApiPayment::Contract, {Payment::ExternalPayment}}));

namespace ev_controller = everest::lib::API::V1_0::types::ev_controller;

// The decoded car of every EvController entry in the file, by module id.
std::vector<std::pair<std::string, ev_controller::CarProfile>> ev_controller_cars(const fs::path& path) {
    std::vector<std::pair<std::string, ev_controller::CarProfile>> cars;
    const nlohmann::json config = Everest::load_yaml(path);
    for (const auto& [module_id, module_config] : config.at("active_modules").items()) {
        if (module_config.value("module", "") == "EvController") {
            const auto car = module_config.at("config_module").at("car").get<std::string>();
            cars.emplace_back(module_id, ev_controller::deserialize<ev_controller::CarProfile>(car));
        }
    }
    return cars;
}

// The CB-EVAL EV configs run EvController, and its car offers -20 first.
class ShippedIso20Config : public ::testing::TestWithParam<fs::path> {};

TEST_P(ShippedIso20Config, CarOffersIso20First) {
    const ConfigValidation validation;
    EXPECT_NO_THROW(validation.validate(nlohmann::json(Everest::load_yaml(GetParam()))));
    const auto cars = ev_controller_cars(GetParam());
    ASSERT_FALSE(cars.empty()) << GetParam();
    for (const auto& [module_id, car] : cars) {
        EXPECT_EQ(car.protocols.front(), ev_controller::CarProtocol::ISO15118_20) << GetParam() << " " << module_id;
    }
}

INSTANTIATE_TEST_SUITE_P(Pinned, ShippedIso20Config,
                         ::testing::Values(source_root / "config/config-CB-EVAL-EV.yaml",
                                           source_root / "config/config-CB-EVAL-MCS-EV.yaml"));

class SaeJ2847SilConfig : public ::testing::TestWithParam<std::string> {};

TEST_P(SaeJ2847SilConfig, IsMarkedUnsupportedAndStillValidates) {
    const auto path = source_root / "config" / GetParam();
    std::ifstream file(path);
    std::string first_line;
    ASSERT_TRUE(std::getline(file, first_line)) << path;
    EXPECT_EQ(first_line.rfind("# UNSUPPORTED:", 0), 0u) << first_line;

    const ConfigValidation validation;
    EXPECT_NO_THROW(validation.validate(nlohmann::json(Everest::load_yaml(path))));
}

INSTANTIATE_TEST_SUITE_P(BothModes, SaeJ2847SilConfig,
                         ::testing::Values("config-sil-dc-sae-v2g.yaml", "config-sil-dc-sae-v2h.yaml"));

} // namespace
