// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
//
// IsoSession on the fake Controller (everest::iso15118_ev_fake_controller): what each start builds,
// what the session's feedback becomes, and how a pause carries to the next start. No session
// touches a network.

#include "../main/IsoSession.hpp"
#include "SelectionCar.hpp"

#include <everest/iso15118_ev_session/fake_controller.hpp>
#include <everest/iso15118_ev_session/test_contract.hpp>
#include <everest/util/queue/thread_safe_queue.hpp>
#include <iso15118/ev/d20/state/dc_charge_loop.hpp>

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <chrono>
#include <optional>
#include <stdexcept>
#include <string>
#include <variant>
#include <vector>

using namespace module;
using module::test::start_of;

namespace {

using CM = everest::lib::API::V1_0::types::ev_controller::ChargeMode;
using everest::lib::API::V1_0::types::ev_controller::BptParams;
using everest::lib::API::V1_0::types::ev_controller::PaymentOption;
using iso15118::ProtocolId;
using Service = iso15118::message_20::datatypes::ServiceCategory;
using Iso2Mode = iso15118::shared_datatypes::EnergyTransferMode;

bool start(IsoSession& iso, const CarProfile& car) {
    return iso.start_charging(car, {});
}

IsoSession::Settings test_settings() {
    IsoSession::Settings settings;
    settings.device = "eth1";
    auto& vehicle = settings.vehicle;
    vehicle.evcc_id = "AA:BB:CC:DD:EE:01";
    vehicle.tls = "off";
    vehicle.tls_version = "auto";
    vehicle.control_mode = "Dynamic";
    vehicle.iso2_ac_ev_max_voltage_v = 230;
    vehicle.iso2_ac_ev_max_current_a = 16;
    vehicle.iso2_ac_ev_min_current_a = 6;
    vehicle.ac_max_charge_power_w = 11040;
    vehicle.ac_min_charge_power_w = 4140;
    vehicle.ac_max_discharge_power_w = 11040;
    vehicle.ac_min_discharge_power_w = 4140;
    vehicle.dc_max_discharge_power_w = 150000;
    vehicle.dc_max_discharge_current_a = 300;
    vehicle.der_functions.dso_q_setpoint_provision = true;
    return settings;
}

::types::iso15118::DcEvParameters dc_params() {
    ::types::iso15118::DcEvParameters params{};
    params.max_current_limit = 300.0f;
    params.max_power_limit = 150000.0f;
    params.max_voltage_limit = 900.0f;
    params.min_voltage_limit = 150.0f;
    params.energy_capacity = 60000.0f;
    params.target_current = 20.0f;
    params.target_voltage = 400.0f;
    return params;
}

iso15118::ev::config::PausedSession paused_session(std::uint8_t id) {
    return {{id, 0, 0, 0, 0, 0, 0, 0}, ProtocolId::ISO15118_20, iso15118::v2gtp::Security::NO_TRANSPORT_SECURITY, {}};
}

// One IsoSession on a freshly reset fake, with the events its sessions enqueue.
struct Fixture {
    everest::lib::util::thread_safe_queue<Event> queue;
    IsoSession iso;

    Fixture() : iso((fake_controller::reset(), test_settings()), [this](Event ev) { queue.push(std::move(ev)); }) {
        iso.set_dc_params(dc_params());
    }
    ~Fixture() {
        fake_controller::reset();
    }

    // The events of the running session up to and including its finish, which the loop admits.
    std::vector<Event> finish() {
        std::vector<Event> events;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (std::chrono::steady_clock::now() < deadline) {
            auto ev = queue.try_pop(std::chrono::milliseconds(50));
            if (not ev) {
                continue;
            }
            events.push_back(*ev);
            if (std::holds_alternative<IsoV2GFinishedEvt>(ev->payload)) {
                REQUIRE(iso.admit(ev->iso_session, true));
                return events;
            }
        }
        FAIL("no IsoV2GFinished");
        return events;
    }

    // Starts `start`, lets the fake run `body` as its loop, and returns the session's events.
    std::vector<Event> run(const CarProfile& start, fake_controller::LoopBody body = nullptr,
                           IsoStartBehaviors behaviors = {}) {
        fake_controller::set_loop_body(std::move(body));
        REQUIRE(iso.start_charging(start, behaviors));
        return finish();
    }

    iso15118::ev::config::EvConfig last_config() {
        const auto built = fake_controller::constructions();
        REQUIRE_FALSE(built.empty());
        return built.back().config;
    }
};

template <class T> std::vector<T> payloads(const std::vector<Event>& events) {
    std::vector<T> found;
    for (const auto& ev : events) {
        if (const auto* payload = std::get_if<T>(&ev.payload)) {
            found.push_back(*payload);
        }
    }
    return found;
}

} // namespace

TEST_CASE("Each listed ISO service reaches the controller", "[state_machine_iso_selection]") {
    using S = car_api::CarService;
    const auto service = GENERATE(S::AC, S::DC, S::AC_BPT, S::DC_BPT, S::MCS, S::MCS_BPT, S::AC_DER_IEC, S::AC_DER_SAE);
    auto car = start_of(CM::DcIsoD20);
    car.services = {service};
    car.inlet = (service == S::MCS || service == S::MCS_BPT) ? car_api::CarInlet::MCS : car_api::CarInlet::Combo;
    Fixture f;
    f.run(car);
    const auto config = f.last_config();
    REQUIRE(config.preferences.services.size() == 1);
    CHECK(config.preferences.services.front() == everest::lib::iso15118_ev::energy_service(transfer_mode(service, 3)));
    CHECK(config.params.energy_request.energy_wh == 25500.0f);
}

TEST_CASE("a session gets the vehicle's parameters for its mode", "[evctl][iso_session_fake]") {
    Fixture f;

    SECTION("DC BPT asks for the session's discharge limits") {
        auto start = start_of(CM::DcIsoD20);
        start.services = {car_api::CarService::DC_BPT};
        start.dc.max_discharge_power_w = 7400;
        start.dc.max_discharge_current_a = 16;
        f.run(start);
        const auto dc = fake_controller::constructions().back().dc_params;
        CHECK(dc.max_discharge_power == 7400.0f);
        CHECK(dc.max_discharge_current == 16.0f);
    }

    SECTION("a single-phase AC session asks for one line and its share") {
        auto start = start_of(CM::AcIsoD20);
        const auto service = GENERATE(car_api::CarService::AC, car_api::CarService::AC_BPT);
        start.services = {service};
        start.ac.phases = 1;
        f.run(start);
        const auto ac = fake_controller::constructions().back().ac_params;
        CHECK(ac.phase_count == 1);
        CHECK(ac.max_charge_power == 3680.0f);
        CHECK(ac.min_charge_power == start.ac.min_charge_power_w / 3);
        if (service == car_api::CarService::AC_BPT) {
            CHECK(ac.max_discharge_power == start.ac.max_discharge_power_w);
            CHECK(ac.min_discharge_power == start.ac.min_discharge_power_w);
        }
    }

    SECTION("an ISO 15118-2 AC session carries the configured line limits") {
        f.run(start_of(CM::AcIso2));
        const auto ac = f.last_config().params.ac;
        CHECK(ac.ev_max_voltage == 230.0f);
        CHECK(ac.ev_max_current == 16.0f);
        CHECK(ac.ev_min_current == 6.0f);
    }

    SECTION("an IEC DER session declares the configured functions") {
        f.run(start_of(CM::AcIsoD20DerIec));
        CHECK(f.last_config().d20.der_control_functions.dso_q_setpoint_provision);
        CHECK_FALSE(f.last_config().d20.der_control_functions.volt_var_mode);
    }

    SECTION("a rejected start leaves no parameters behind") {
        auto bad = start_of(CM::DcIsoD20);
        bad.services = {car_api::CarService::DC_BPT};
        bad.dc.max_discharge_power_w = -1;
        CHECK_FALSE(start(f.iso, bad));
        f.run(start_of(CM::DcIsoD20));
        CHECK(fake_controller::constructions().size() == 1);
    }
}

TEST_CASE("The first dynamic DC request honors a battery at target", "[evctl][first-dc]") {
    Fixture f;
    f.iso.update_soc(100);
    f.iso.update_dc_current_limits(0, 0, 0);
    f.run(start_of(CM::DcIsoD20));
    namespace dt = iso15118::message_20::datatypes;
    const auto params = fake_controller::constructions().back().dc_params;
    const auto request =
        iso15118::ev::d20::state::DC_ChargeLoop::make_request(params, Service::DC, dt::ControlMode::Dynamic, {});
    const auto& mode = std::get<dt::Dynamic_DC_CLReqControlMode>(request.control_mode);
    CHECK(dt::from_RationalNumber(mode.max_charge_current) == 0);
}

TEST_CASE("An IEC-only car cannot start ISO", "[state_machine_iso_selection]") {
    Fixture f;
    CHECK_FALSE(start(f.iso, start_of(CM::AcIec)));
    CHECK(fake_controller::constructions().empty());
}

TEST_CASE("a start without the HLC interface or a Controller is rejected", "[evctl][iso_session_fake]") {
    Fixture f;

    SECTION("no interface") {
        fake_controller::set_interface_present(false);
        CHECK_FALSE(start(f.iso, start_of(CM::DcIsoD20)));
    }

    SECTION("the Controller throws") {
        fake_controller::set_throw_on_construct(true);
        CHECK_FALSE(start(f.iso, start_of(CM::DcIsoD20)));
        fake_controller::set_throw_on_construct(false);
        CHECK(f.run(start_of(CM::DcIsoD20)).size() == 1);
    }
}

TEST_CASE("ISO 15118-2 single-phase selection feedback reaches the board loop", "[selected-phases]") {
    Fixture f;
    const auto events = f.run(start_of(CM::AcIso2), [] {
        fake_controller::select(
            {ProtocolId::ISO15118_2, Service::AC, iso15118::ev::config::Payment::ExternalPayment, 1});
    });
    const auto progress = payloads<IsoNegotiationEvt>(events);
    REQUIRE(progress.size() == 1);
    REQUIRE(std::get<car_api::Selected>(progress.front().value).service == car_api::CarService::AC);
    CHECK(progress.front().ac_phases == 1);
}

TEST_CASE("the session's feedback reaches the loop as its tagged events", "[evctl][iso_session_fake]") {
    Fixture f;
    const auto events = f.run(start_of(CM::AcIsoD20), [] {
        fake_controller::offer_ac_evse_max_current(16.0f);
        fake_controller::stop_power_delivery();
        fake_controller::establish_session(ProtocolId::ISO15118_20);
        fake_controller::fail_welding_detection(120.5f, 3);
        fake_controller::acknowledge_session_stop();
    });

    const auto session = events.back().iso_session;
    CHECK(session != 0);
    for (const auto& ev : events) {
        CHECK(ev.iso_session == session);
    }
    const auto progress = payloads<IsoNegotiationEvt>(events);
    REQUIRE(progress.size() == 3);
    CHECK(std::get<car_api::Substate>(progress[0].value) == car_api::Substate::Auth20);
    CHECK(std::get<IsoMilestone>(progress[1].value) == IsoMilestone::SessionEstablished);
    CHECK(std::get<IsoMilestone>(progress.back().value) == IsoMilestone::SessionStopAcknowledged);
    CHECK(std::holds_alternative<IsoV2GFinishedEvt>(events.back().payload));
    const auto max_current = payloads<IsoAcMaxCurrentEvt>(events);
    REQUIRE(max_current.size() == 1);
    CHECK(max_current.front().max_current_a == 16.0f);
    CHECK(payloads<IsoPowerDeliveryStoppedEvt>(events).size() == 1);
    const auto welding = payloads<IsoWeldingDetectionFailedEvt>(events);
    REQUIRE(welding.size() == 1);
    CHECK(welding.front().failure.cycles == 3);
    CHECK(welding.front().failure.last_voltage_V == 120.5f);
}

// [V2G2-848] [V2G20-848]: an AC car releases CP B once PowerDelivery(Stop) is written, whatever the answer.
TEST_CASE("a written AC PowerDelivery(Stop) reaches the loop as the stop that releases CP",
          "[evctl][iso_session_fake]") {
    Fixture f;
    const auto events = f.run(start_of(CM::AcIsoD20), [] { fake_controller::write_power_delivery_stop(); });
    CHECK(payloads<IsoPowerDeliveryStoppedEvt>(events).size() == 1);
}

TEST_CASE("EvController reports DIN establishment before service selection on a mixed offer", "[evctl][din-setup]") {
    Fixture f;
    auto car = start_of(CM::DcIso2);
    car.protocols = {car_api::CarProtocol::DIN70121, car_api::CarProtocol::ISO15118_2};
    car.services = {car_api::CarService::DC, car_api::CarService::AC};
    for (const auto protocol : {ProtocolId::DIN70121, ProtocolId::ISO15118_2}) {
        const auto events = f.run(car, [protocol] { fake_controller::establish_session(protocol); });
        const auto progress = payloads<IsoNegotiationEvt>(events);
        REQUIRE(progress.size() == 2);
        CHECK(std::get<car_api::Substate>(progress[0].value) == car_api::Substate::Discovery2);
        CHECK(
            std::get<IsoMilestone>(progress[1].value) ==
            (protocol == ProtocolId::DIN70121 ? IsoMilestone::DcSessionEstablished : IsoMilestone::SessionEstablished));
    }
}

TEST_CASE("DER blocks reach the loop", "[evctl][iso_session_fake]") {
    Fixture f;
    iso15118::message_20::datatypes::DER_Dynamic_AC_CLResControlMode control{};
    control.dso_q_setpoint = iso15118::message_20::datatypes::DsoQSetpoint{};
    control.dso_q_setpoint->dso_q_setpoint_value = {500, 0};
    const auto events = f.run(start_of(CM::AcIsoD20DerIec), [control] {
        fake_controller::report_iec_demanded_functions(0b1);
        fake_controller::receive_der_control(control);
    });

    const auto negotiated = payloads<IsoDerNegotiatedEvt>(events);
    REQUIRE(negotiated.size() == 1);
    CHECK(negotiated.front().value.flavor == ::types::iso15118::DerFlavor::AC_DER_IEC);
    const auto received = payloads<IsoDerControlEvt>(events);
    REQUIRE(received.size() == 1);
    CHECK(received.front().value.dso_q_setpoint == 500.0f);
}

TEST_CASE("stop, pause and resume", "[evctl][iso_session_fake]") {
    Fixture f;

    SECTION("stop and pause reach the running Controller") {
        bool stop_seen = false;
        fake_controller::set_loop_body([&] {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (not stop_seen and std::chrono::steady_clock::now() < deadline) {
                stop_seen = fake_controller::stop_requests() > 0;
            }
        });
        REQUIRE(start(f.iso, start_of(CM::DcIsoD20)));
        f.iso.pause_charging();
        f.iso.stop_charging();
        f.finish();
        CHECK(stop_seen);
        CHECK(fake_controller::pause_requests() == 1);
    }

    SECTION("an emergency shutdown reaches the running Controller and drops its pause") {
        fake_controller::set_paused_session(paused_session(7));
        bool emergency_seen = false;
        fake_controller::set_loop_body([&] {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (not emergency_seen and std::chrono::steady_clock::now() < deadline) {
                emergency_seen = fake_controller::emergency_shutdowns() > 0;
            }
        });
        REQUIRE(start(f.iso, start_of(CM::DcIso2)));
        f.iso.emergency_shutdown();
        f.finish();
        CHECK(emergency_seen);
        fake_controller::set_paused_session(std::nullopt);

        f.run(start_of(CM::DcIso2));
        const auto built = fake_controller::constructions();
        REQUIRE(built.size() == 2);
        CHECK_FALSE(built[1].resume.has_value());
    }

    SECTION("a session that ended paused is resumed by the next start") {
        fake_controller::set_paused_session(paused_session(7));
        f.run(start_of(CM::DcIsoD20));
        fake_controller::set_paused_session(std::nullopt);

        f.run(start_of(CM::DcIsoD20));

        const auto built = fake_controller::constructions();
        REQUIRE(built.size() == 2);
        CHECK_FALSE(built[0].resume.has_value());
        if (const auto& resume = built[1].resume) {
            CHECK(resume->session_id[0] == 7);
        } else {
            FAIL("the second start resumed no session");
        }

        f.run(start_of(CM::DcIsoD20));
        CHECK_FALSE(fake_controller::constructions().back().resume.has_value());
    }

    SECTION("a resume started while the loop handles the finish releases the paused session itself") {
        fake_controller::set_paused_session(paused_session(7));
        fake_controller::set_loop_body(nullptr);
        REQUIRE(start(f.iso, start_of(CM::DcIsoD20)));
        std::optional<Event> finish;
        while (not finish) {
            auto ev = f.queue.try_pop(std::chrono::seconds(10));
            REQUIRE(ev);
            if (std::holds_alternative<IsoV2GFinishedEvt>(ev->payload)) {
                finish = ev;
            }
        }
        CHECK(f.iso.admit(finish->iso_session, false));
        bool stopped = false;
        fake_controller::set_loop_body([&] {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (not stopped and std::chrono::steady_clock::now() < deadline) {
                stopped = fake_controller::stop_requests() > 0;
            }
        });

        REQUIRE(start(f.iso, start_of(CM::DcIsoD20)));
        fake_controller::set_paused_session(std::nullopt);

        const auto built = fake_controller::constructions();
        REQUIRE(built.size() == 2);
        if (const auto& resume = built[1].resume) {
            CHECK(resume->session_id[0] == 7);
        } else {
            FAIL("the second start resumed no session");
        }
        CHECK_FALSE(f.iso.admit(finish->iso_session, true));
        f.iso.stop_charging();
        f.finish();
        CHECK(stopped);
        CHECK(fake_controller::stop_requests() == 1);
    }

    SECTION("a session that failed leaves nothing to resume") {
        fake_controller::set_paused_session(paused_session(7));
        f.run(start_of(CM::DcIsoD20), [] { throw std::runtime_error("session failed"); });
        fake_controller::set_paused_session(std::nullopt);

        f.run(start_of(CM::DcIsoD20));
        CHECK_FALSE(fake_controller::constructions().back().resume.has_value());
    }

    SECTION("a stop discards the pause, even one the running session ends with") {
        fake_controller::set_paused_session(paused_session(7));
        bool stopped = false;
        fake_controller::set_loop_body([&] {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (not stopped and std::chrono::steady_clock::now() < deadline) {
                stopped = fake_controller::stop_requests() > 0;
            }
        });
        REQUIRE(start(f.iso, start_of(CM::DcIsoD20)));
        f.iso.stop_charging();
        f.finish();

        f.run(start_of(CM::DcIsoD20));
        CHECK_FALSE(fake_controller::constructions().back().resume.has_value());
    }

    SECTION("a stop between sessions discards the kept pause") {
        fake_controller::set_paused_session(paused_session(7));
        f.run(start_of(CM::DcIsoD20));
        fake_controller::set_paused_session(std::nullopt);

        f.iso.stop_charging();
        f.run(start_of(CM::DcIsoD20));

        CHECK_FALSE(fake_controller::constructions().back().resume.has_value());
    }

    SECTION("a pilot E or F terminates the running session and discards its pause") {
        fake_controller::set_paused_session(paused_session(7));
        bool terminated = false;
        fake_controller::set_loop_body([&] {
            const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
            while (not terminated and std::chrono::steady_clock::now() < deadline) {
                terminated = fake_controller::terminations() > 0;
            }
        });
        REQUIRE(start(f.iso, start_of(CM::DcIsoD20)));
        f.iso.cp_state_changed(::types::iso15118::CpState::E);
        f.finish();
        CHECK(terminated);

        f.run(start_of(CM::DcIsoD20));
        CHECK_FALSE(fake_controller::constructions().back().resume.has_value());
    }
}

TEST_CASE("Plug&Charge follows the session's payment", "[evctl][iso_session_fake]") {
    auto settings = test_settings();
    settings.vehicle.allow_pnc_without_tls = true;
    fake_controller::reset();
    everest::lib::util::thread_safe_queue<Event> queue;
    IsoSession iso{settings, [&queue](Event ev) { queue.push(std::move(ev)); }};
    const auto finish = [&] {
        while (true) {
            auto ev = queue.try_pop(std::chrono::seconds(10));
            REQUIRE(ev);
            if (std::holds_alternative<IsoV2GFinishedEvt>(ev->payload)) {
                REQUIRE(iso.admit(ev->iso_session, true));
                return;
            }
        }
    };
    auto contract = start_of(CM::AcIso2);
    contract.payment = {car_api::CarPayment::Contract, car_api::CarPayment::EIM};

    SECTION("ExternalPayment offers EIM only, Contract prefers the contract, a forced one enforces it") {
        REQUIRE(start(iso, start_of(CM::AcIso2)));
        finish();
        CHECK(fake_controller::constructions().back().config.preferences.payment ==
              std::vector<iso15118::ev::config::Payment>{iso15118::ev::config::Payment::ExternalPayment});

        REQUIRE(start(iso, contract));
        finish();
        CHECK(fake_controller::constructions().back().config.preferences.payment ==
              std::vector<iso15118::ev::config::Payment>{iso15118::ev::config::Payment::Contract,
                                                         iso15118::ev::config::Payment::ExternalPayment});
        CHECK_FALSE(fake_controller::constructions().back().pnc.enforce_contract);
    }

    SECTION("a resume presents the contract its paused session installed") {
        const auto installed = test_contract::generate("DE-EVT-C00000002-B");
        fake_controller::set_loop_body([installed] {
            fake_controller::install_contract(installed.chain_pem, installed.key_pem, "DEEVTC00000002B");
        });
        fake_controller::set_paused_session(iso15118::ev::config::PausedSession{
            {1}, ProtocolId::ISO15118_2, iso15118::v2gtp::Security::NO_TRANSPORT_SECURITY});
        REQUIRE(start(iso, contract));
        finish();
        fake_controller::set_loop_body(nullptr);
        fake_controller::set_paused_session(std::nullopt);

        REQUIRE(start(iso, contract));
        finish();
        const auto resumed = fake_controller::constructions().back().pnc.contract;
        if (resumed) {
            CHECK(resumed->emaid == "DEEVTC00000002B");
        } else {
            FAIL("the resumed session presented no contract");
        }

        REQUIRE(start(iso, contract));
        finish();
        CHECK_FALSE(fake_controller::constructions().back().pnc.contract.has_value());
    }
    fake_controller::reset();
}

TEST_CASE("the loop's calls reach the running Controller and seed the next one", "[evctl][iso_session_fake]") {
    Fixture f;
    bool done = false;
    fake_controller::set_loop_body([&] {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
        while (not done and std::chrono::steady_clock::now() < deadline) {
            done = fake_controller::terminations() > 0;
        }
    });
    REQUIRE(start(f.iso, start_of(CM::AcIsoD20)));
    ::types::iso15118::EvPresentValues values;
    values.present_voltage = 231.0f;
    values.present_frequency = 50.1f;
    values.der_alarm_status = 2;
    f.iso.update_present_values(values);
    f.iso.update_soc(42.0f);
    f.iso.abort_charging();
    f.finish();

    const auto calls = fake_controller::channel_calls();
    CHECK(calls.present_voltage == std::vector<float>{231.0f});
    CHECK(calls.present_frequency == std::vector<float>{50.1f});
    CHECK(calls.der_alarm_status == std::vector<std::uint32_t>{2});
    CHECK(calls.present_soc == std::vector<double>{42.0});
}

TEST_CASE("One ISO session carries the car's ordered offer", "[state_machine_iso_selection]") {
    namespace api = API_types::ev_controller;
    Fixture f;
    api::CarProfile car;
    car.inlet = api::CarInlet::Combo;
    car.protocols = {api::CarProtocol::ISO15118_2, api::CarProtocol::DIN70121, api::CarProtocol::ISO15118_20,
                     api::CarProtocol::IEC61851};
    car.services = {api::CarService::DC, api::CarService::AC};
    car.payment = {api::CarPayment::EIM, api::CarPayment::Contract};
    car.ac.nominal_voltage = 230;
    car.ac.max_current_a = 16;
    car.ac.voltage_min = 207;
    car.ac.voltage_max = 253;
    car.ac.phases = 3;
    f.run(car);
    const auto config = f.last_config();
    CHECK(config.preferences.protocols ==
          std::vector<ProtocolId>{ProtocolId::ISO15118_2, ProtocolId::DIN70121, ProtocolId::ISO15118_20});
    CHECK(config.preferences.services == std::vector<Service>{Service::DC, Service::AC});
    CHECK(config.preferences.payment ==
          std::vector<iso15118::ev::config::Payment>{iso15118::ev::config::Payment::ExternalPayment,
                                                     iso15118::ev::config::Payment::Contract});
    REQUIRE(config.ac_voltage);
    CHECK(config.ac_voltage->min_v == 207);
    CHECK(config.ac_voltage->max_v == 253);
}

TEST_CASE("Only the protocol_fault behavior forces a rejected offer", "[state_machine_iso_15118_2_and_din_selection]") {
    using Fault = car_api::ProtocolFault;
    const auto fault = GENERATE(Fault::Off, Fault::UnofferedEnergyService, Fault::UnofferedPayment);
    Fixture f;
    auto car = start_of(CM::DcIso2);
    car.payment = {car_api::CarPayment::Contract};
    f.run(car, nullptr, {fault});
    CHECK(f.last_config().params.test_ac_cpd_on_dc_offer == (fault == Fault::UnofferedEnergyService));
    CHECK(f.last_config().params.test_contract_on_eim_offer == (fault == Fault::UnofferedPayment));
    CHECK_FALSE(f.last_config().params.pnc.enforce_contract);
    CHECK(f.last_config().preferences.payment ==
          std::vector<iso15118::ev::config::Payment>{iso15118::ev::config::Payment::Contract});
}

TEST_CASE("The lock_fault_report behavior moves the lock fault report to CableCheck",
          "[state_machine_iso_15118_2_and_din_selection]") {
    using Report = car_api::LockFaultReport;
    const auto report = GENERATE(Report::SessionStop, Report::CableCheck);
    Fixture f;
    f.run(start_of(CM::DcIso2), nullptr, {car_api::ProtocolFault::Off, report});
    CHECK(f.last_config().params.test_lock_fault_in_cable_check == (report == Report::CableCheck));
}
