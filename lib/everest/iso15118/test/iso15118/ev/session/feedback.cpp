// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include <catch2/catch_test_macros.hpp>

#include <cstdint>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include <iso15118/ev/feedback.hpp>

using namespace iso15118::ev;

TEST_CASE("EV feedback reports only the first AC PowerDelivery Start in a session") {
    int calls = 0;
    feedback::Callbacks callbacks;
    callbacks.power_delivery_start_sent = [&] { ++calls; };
    Feedback feedback(callbacks);

    feedback.power_delivery_start_sent();
    feedback.power_delivery_start_sent();
    REQUIRE(calls == 1);
}

SCENARIO("ISO15118-20 EV Feedback DC charge-loop signals") {
    feedback::Callbacks callbacks;

    GIVEN("ev_power_ready callback is set") {
        int calls = 0;
        callbacks.ev_power_ready = [&calls]() { ++calls; };
        const auto feedback = Feedback(callbacks);

        WHEN("ev_power_ready is invoked") {
            feedback.ev_power_ready();
            THEN("the callback fires exactly once") {
                REQUIRE(calls == 1);
            }
        }
    }

    GIVEN("dc_power_on callback is set") {
        int calls = 0;
        callbacks.dc_power_on = [&calls]() { ++calls; };
        const auto feedback = Feedback(callbacks);

        WHEN("dc_power_on is invoked") {
            feedback.dc_power_on();
            THEN("the callback fires exactly once") {
                REQUIRE(calls == 1);
            }
        }
    }

    GIVEN("stop_from_charger callback is set") {
        int calls = 0;
        callbacks.stop_from_charger = [&calls]() { ++calls; };
        const auto feedback = Feedback(callbacks);

        WHEN("stop_from_charger is invoked") {
            feedback.stop_from_charger();
            THEN("the callback fires exactly once") {
                REQUIRE(calls == 1);
            }
        }
    }

    GIVEN("no DC charge-loop callbacks are set") {
        const auto feedback = Feedback(callbacks);

        THEN("invoking each signal is a safe no-op") {
            REQUIRE_NOTHROW(feedback.ev_power_ready());
            REQUIRE_NOTHROW(feedback.dc_power_on());
            REQUIRE_NOTHROW(feedback.stop_from_charger());
        }
    }
}

SCENARIO("ISO15118-20 EV Feedback session-level signals") {
    feedback::Callbacks callbacks;

    GIVEN("signal, selected_protocol, evse_id and pause_from_charger callbacks are set") {
        std::vector<feedback::Signal> signals;
        std::optional<iso15118::ProtocolId> protocol;
        std::string evse_id;
        int pause_calls = 0;
        callbacks.signal = [&signals](feedback::Signal signal) { signals.push_back(signal); };
        callbacks.selected_protocol = [&protocol](iso15118::ProtocolId id) { protocol = id; };
        callbacks.evse_id = [&evse_id](const std::string& id) { evse_id = id; };
        callbacks.pause_from_charger = [&pause_calls]() { ++pause_calls; };
        const auto feedback = Feedback(callbacks);

        WHEN("each is invoked") {
            feedback.signal(feedback::Signal::DLINK_PAUSE);
            feedback.signal(feedback::Signal::DLINK_ERROR);
            feedback.selected_protocol(iso15118::ProtocolId::ISO15118_2);
            feedback.evse_id("DE*PNX*E12345");
            feedback.pause_from_charger();

            THEN("every value reaches its callback verbatim") {
                REQUIRE(signals ==
                        std::vector<feedback::Signal>{feedback::Signal::DLINK_PAUSE, feedback::Signal::DLINK_ERROR});
                REQUIRE(protocol == iso15118::ProtocolId::ISO15118_2);
                REQUIRE(evse_id == "DE*PNX*E12345");
                REQUIRE(pause_calls == 1);
            }
        }
    }

    GIVEN("the dc_evse_present_limits callback is set") {
        std::optional<feedback::DcMaximumLimits> limits;
        callbacks.dc_evse_present_limits = [&limits](const feedback::DcMaximumLimits& l) { limits = l; };
        const auto feedback = Feedback(callbacks);

        WHEN("limits are reported") {
            feedback.dc_evse_present_limits({400.0f, 125.0f, 50000.0f});

            THEN("the callback receives them unchanged") {
                REQUIRE(limits.has_value());
                REQUIRE(limits->voltage == 400.0f);
                REQUIRE(limits->current == 125.0f);
                REQUIRE(limits->power == 50000.0f);
            }
        }
    }

    GIVEN("the v2g_message callback is set") {
        std::optional<iso15118::V2gMessageType> received;
        callbacks.v2g_message = [&received](const iso15118::V2gMessageType& type) { received = type; };
        const auto feedback = Feedback(callbacks);

        WHEN("a -20 message type is reported") {
            feedback.v2g_message(iso15118::message_20::Type::SessionSetupRes);

            THEN("the variant carries the -20 type") {
                REQUIRE(received.has_value());
                REQUIRE(std::holds_alternative<iso15118::message_20::Type>(*received));
                REQUIRE(std::get<iso15118::message_20::Type>(*received) == iso15118::message_20::Type::SessionSetupRes);
            }
        }

        WHEN("an ISO 15118-2 message type is reported") {
            feedback.v2g_message(iso15118::message_2::Type::SessionSetupRes);

            THEN("the variant carries the -2 type") {
                REQUIRE(received.has_value());
                REQUIRE(std::holds_alternative<iso15118::message_2::Type>(*received));
            }
        }
    }

    GIVEN("no session-level callbacks are set") {
        const auto feedback = Feedback(callbacks);

        THEN("invoking each signal is a safe no-op") {
            REQUIRE_NOTHROW(feedback.signal(feedback::Signal::DLINK_TERMINATE));
            REQUIRE_NOTHROW(feedback.selected_protocol(iso15118::ProtocolId::ISO15118_20));
            REQUIRE_NOTHROW(feedback.evse_id("DE*PNX*E12345"));
            REQUIRE_NOTHROW(feedback.pause_from_charger());
            REQUIRE_NOTHROW(feedback.dc_evse_present_limits({}));
            REQUIRE_NOTHROW(feedback.v2g_message(iso15118::message_20::Type::SessionStopRes));
        }
    }
}

SCENARIO("ISO15118-20 EV Feedback DER signals") {
    namespace dt_sae = iso15118::message_20::datatypes::sae;
    feedback::Callbacks callbacks;

    GIVEN("the sae_cpd_limits, sae_der_control, sae_enabled_modes and iec_demanded_functions callbacks are set") {
        std::vector<dt_sae::DER_SAE_AC_CPDResEnergyTransferMode> cpd_modes;
        std::vector<d20::der::DerControlProblems> cpd_problems;
        std::vector<dt_sae::DER_Dynamic_AC_CLResControlMode> controls;
        std::vector<d20::der::DerControlProblems> control_problems;
        std::vector<std::uint32_t> enabled_modes;
        std::vector<std::uint32_t> demanded_functions;
        callbacks.sae_cpd_limits = [&](const dt_sae::DER_SAE_AC_CPDResEnergyTransferMode& mode,
                                       const d20::der::DerControlProblems& problems) {
            cpd_modes.push_back(mode);
            cpd_problems.push_back(problems);
        };
        callbacks.sae_der_control = [&](const dt_sae::DER_Dynamic_AC_CLResControlMode& control,
                                        const d20::der::DerControlProblems& problems) {
            controls.push_back(control);
            control_problems.push_back(problems);
        };
        callbacks.sae_enabled_modes = [&](std::uint32_t modes) { enabled_modes.push_back(modes); };
        callbacks.iec_demanded_functions = [&](std::uint32_t functions) { demanded_functions.push_back(functions); };
        const auto feedback = Feedback(callbacks);

        WHEN("each is invoked") {
            dt_sae::DER_SAE_AC_CPDResEnergyTransferMode mode{};
            mode.processing = iso15118::message_20::datatypes::Processing::Finished;
            dt_sae::DER_Dynamic_AC_CLResControlMode control{};
            control.target_active_power = {7400, -1};
            control.der_control_cl_res.enter_service_cl_res.permit_service = true;
            const d20::der::DerControlProblems problems{"volt_var curve carries one point"};

            feedback.sae_cpd_limits(mode, problems);
            feedback.sae_der_control(control, {});
            feedback.sae_enabled_modes(0x40U);
            feedback.iec_demanded_functions(0x3U);

            THEN("every argument reaches its callback once, the problems with their payload") {
                REQUIRE(cpd_modes.size() == 1);
                REQUIRE(cpd_modes[0].processing == iso15118::message_20::datatypes::Processing::Finished);
                REQUIRE(cpd_problems == std::vector<d20::der::DerControlProblems>{problems});
                REQUIRE(controls.size() == 1);
                REQUIRE(controls[0].target_active_power.value == 7400);
                REQUIRE(controls[0].target_active_power.exponent == -1);
                REQUIRE(controls[0].der_control_cl_res.enter_service_cl_res.permit_service == true);
                REQUIRE(control_problems == std::vector<d20::der::DerControlProblems>{d20::der::DerControlProblems{}});
                REQUIRE(enabled_modes == std::vector<std::uint32_t>{0x40U});
                REQUIRE(demanded_functions == std::vector<std::uint32_t>{0x3U});
            }
        }
    }

    GIVEN("no DER callbacks are set") {
        const auto feedback = Feedback(callbacks);

        THEN("invoking each signal is a safe no-op") {
            REQUIRE_NOTHROW(feedback.sae_cpd_limits({}, d20::der::DerControlProblems{"problem"}));
            REQUIRE_NOTHROW(feedback.sae_der_control({}, {}));
            REQUIRE_NOTHROW(feedback.sae_enabled_modes(0x40U));
            REQUIRE_NOTHROW(feedback.iec_demanded_functions(0x3U));
        }
    }
}
