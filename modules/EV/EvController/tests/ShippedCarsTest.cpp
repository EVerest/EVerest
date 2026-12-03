// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <everest/utils/yaml_loader.hpp>
#include <everest_api_types/ev_controller/codec.hpp>

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <string>
#include <vector>

namespace {

namespace fs = std::filesystem;
namespace api = everest::lib::API::V1_0::types::ev_controller;

const fs::path source_root{EVEREST_SOURCE_DIR};

struct ShippedCar {
    fs::path file;
    std::string module_id;
    std::string car;
};

std::string manifest_car() {
    const nlohmann::json manifest = Everest::load_yaml(source_root / "modules/EV/EvController/manifest.yaml");
    return manifest.at("config").at("car").at("default").get<std::string>();
}

std::vector<ShippedCar> cars_in(const fs::path& file) {
    std::vector<ShippedCar> cars;
    const nlohmann::json config = Everest::load_yaml(file);
    if (not config.is_object() or not config.contains("active_modules")) {
        return cars;
    }
    for (const auto& [module_id, module_config] : config.at("active_modules").items()) {
        if (module_config.value("module", "") != "EvController") {
            continue;
        }
        const auto config_module = module_config.value("config_module", nlohmann::json::object());
        cars.push_back({file, module_id,
                        config_module.contains("car") ? config_module.at("car").get<std::string>() : manifest_car()});
    }
    return cars;
}

// Every EvController in a YAML config under config/ or tests/.
std::vector<ShippedCar> shipped_cars() {
    std::vector<ShippedCar> cars;
    for (const auto* dir : {"config", "tests"}) {
        for (const auto& entry : fs::recursive_directory_iterator(source_root / dir)) {
            const auto extension = entry.path().extension();
            if (not entry.is_regular_file() or (extension != ".yaml" and extension != ".yml")) {
                continue;
            }
            for (auto& car : cars_in(entry.path())) {
                cars.push_back(std::move(car));
            }
        }
    }
    return cars;
}

} // namespace

TEST_CASE("every_shipped_car_decodes", "[evctl][profile]") {
    const auto cars = shipped_cars();
    REQUIRE_FALSE(cars.empty());
    for (const auto& shipped : cars) {
        INFO(shipped.file.string() << " " << shipped.module_id);
        CHECK_NOTHROW(api::deserialize<api::CarProfile>(shipped.car));
    }
}

TEST_CASE("cb_eval_cars_offer_iso20_first", "[evctl][profile]") {
    for (const auto* name : {"config/config-CB-EVAL-EV.yaml", "config/config-CB-EVAL-MCS-EV.yaml"}) {
        const auto cars = cars_in(source_root / name);
        INFO(name);
        REQUIRE_FALSE(cars.empty());
        for (const auto& shipped : cars) {
            INFO(shipped.module_id);
            CHECK(api::deserialize<api::CarProfile>(shipped.car).protocols.front() == api::CarProtocol::ISO15118_20);
        }
    }
}
