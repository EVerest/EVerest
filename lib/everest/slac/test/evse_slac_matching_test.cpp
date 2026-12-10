// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <net/ethernet.h>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

#include <everest/slac/HomeplugMessage.hpp>
#include <everest/slac/fsm/evse/context.hpp>
#include <everest/slac/slac_fsm.hpp>

#include "mock_clock.hpp"

using namespace everest::lib::slac;
using namespace everest::lib::slac::fsm::evse;
using namespace std::chrono_literals;

namespace {

using RunId = std::array<uint8_t, defs::RUN_ID_LEN>;
using EvMac = messages::HomeplugMessage::MacAddress;
using Nmk = std::array<uint8_t, defs::NMK_LEN>;

struct SentMessage {
    std::size_t sequence;
    messages::HomeplugMessage hp_message;
};

messages::HomeplugMessage create_cm_set_key_cnf(std::uint8_t result) {
    messages::cm_set_key_cnf cnf{};
    cnf.result = result;

    messages::HomeplugMessage message;
    message.setup_payload(&cnf, sizeof(cnf), defs::MMTYPE_CM_SET_KEY | defs::MMTYPE_MODE_CNF, defs::MMV::AV_1_1);
    return message;
}

messages::cm_slac_match_req create_cm_slac_match_req_payload(EvMac const& ev_mac, RunId const& run_id,
                                                             EvMac const& evse_mac) {
    messages::cm_slac_match_req msg{};
    msg.application_type = defs::COMMON_APPLICATION_TYPE;
    msg.security_type = defs::COMMON_SECURITY_TYPE;
    msg.mvf_length = defs::CM_SLAC_MATCH_REQ_MVF_LENGTH;
    std::copy(ev_mac.begin(), ev_mac.end(), msg.pev_mac);
    std::copy(evse_mac.begin(), evse_mac.end(), msg.evse_mac);
    std::copy(run_id.begin(), run_id.end(), msg.run_id);
    return msg;
}

messages::HomeplugMessage wrap_cm_slac_match_req(EvMac const& source_mac, messages::cm_slac_match_req const& msg) {
    messages::HomeplugMessage message;
    message.set_source(source_mac);
    message.setup_payload(&msg, sizeof(msg), defs::MMTYPE_CM_SLAC_MATCH | defs::MMTYPE_MODE_REQ, defs::MMV::AV_1_1);
    return message;
}

messages::HomeplugMessage create_cm_slac_parm_req(EvMac const& ev_mac, RunId const& run_id, bool valid = true) {
    messages::cm_slac_parm_req req{};
    if (valid) {
        req.application_type = defs::COMMON_APPLICATION_TYPE;
        req.security_type = defs::COMMON_SECURITY_TYPE;
    }
    std::copy(run_id.begin(), run_id.end(), req.run_id);
    if (!valid) {
        req.application_type = 0x80;
        req.security_type = 0x80;
    }

    messages::HomeplugMessage message;
    message.set_source(ev_mac);
    message.setup_payload(&req, sizeof(req), defs::MMTYPE_CM_SLAC_PARAM | defs::MMTYPE_MODE_REQ, defs::MMV::AV_1_1);
    return message;
}

messages::HomeplugMessage create_short_cm_slac_parm_req(EvMac const& ev_mac, RunId const& run_id, bool valid = true) {
    auto message = create_cm_slac_parm_req(ev_mac, run_id, valid);
    message.mark_received_length(messages::HOMEPLUG_PAYLOAD_OFFSET + sizeof(messages::homeplug_fragmentation_part) +
                                 sizeof(messages::cm_slac_parm_req));
    return message;
}

messages::HomeplugMessage create_cm_start_atten_char_ind(EvMac const& ev_mac, RunId const& run_id) {
    messages::cm_start_atten_char_ind msg{};
    msg.application_type = defs::COMMON_APPLICATION_TYPE;
    msg.security_type = defs::COMMON_SECURITY_TYPE;
    msg.num_sounds = defs::CM_SLAC_PARM_CNF_NUM_SOUNDS;
    msg.timeout = defs::CM_SLAC_PARM_CNF_TIMEOUT;
    msg.resp_type = defs::CM_SLAC_PARM_CNF_RESP_TYPE;
    std::copy(ev_mac.begin(), ev_mac.end(), msg.forwarding_sta);
    std::copy(run_id.begin(), run_id.end(), msg.run_id);

    messages::HomeplugMessage message;
    message.set_source(ev_mac);
    message.setup_payload(&msg, sizeof(msg), defs::MMTYPE_CM_START_ATTEN_CHAR | defs::MMTYPE_MODE_IND,
                          defs::MMV::AV_1_1);
    return message;
}

messages::HomeplugMessage create_cm_atten_profile_ind(EvMac const& ev_mac, uint8_t seed = 0x00) {
    messages::cm_atten_profile_ind msg{};
    std::copy(ev_mac.begin(), ev_mac.end(), msg.pev_mac);
    msg.num_groups = defs::AAG_LIST_LEN;
    for (int i = 0; i < defs::AAG_LIST_LEN; ++i) {
        msg.aag[i] = static_cast<uint8_t>(seed + i);
    }

    messages::HomeplugMessage message;
    message.set_source(ev_mac);
    message.setup_payload(&msg, sizeof(msg), defs::MMTYPE_CM_ATTEN_PROFILE | defs::MMTYPE_MODE_IND, defs::MMV::AV_1_1);
    return message;
}

messages::HomeplugMessage create_cm_atten_char_rsp(EvMac const& ev_mac, RunId const& run_id,
                                                   uint8_t result = defs::CM_ATTEN_CHAR_RSP_RESULT) {
    messages::cm_atten_char_rsp msg{};
    msg.application_type = defs::COMMON_APPLICATION_TYPE;
    msg.security_type = defs::COMMON_SECURITY_TYPE;
    msg.result = result;
    std::copy(ev_mac.begin(), ev_mac.end(), msg.source_address);
    std::copy(run_id.begin(), run_id.end(), msg.run_id);

    messages::HomeplugMessage message;
    message.set_source(ev_mac);
    message.setup_payload(&msg, sizeof(msg), defs::MMTYPE_CM_ATTEN_CHAR | defs::MMTYPE_MODE_RSP, defs::MMV::AV_1_1);
    return message;
}

messages::HomeplugMessage create_cm_slac_match_req(EvMac const& ev_mac, RunId const& run_id, EvMac const& evse_mac) {
    return wrap_cm_slac_match_req(ev_mac, create_cm_slac_match_req_payload(ev_mac, run_id, evse_mac));
}

messages::HomeplugMessage create_short_cm_slac_match_req(EvMac const& ev_mac, RunId const& run_id,
                                                         EvMac const& evse_mac) {
    auto message = create_cm_slac_match_req(ev_mac, run_id, evse_mac);
    message.mark_received_length(messages::HOMEPLUG_PAYLOAD_OFFSET);
    return message;
}

messages::HomeplugMessage create_cm_validate_req(EvMac const& ev_mac, std::uint8_t pilot_timer = 0) {
    messages::cm_validate_req msg{};
    msg.signal_type = defs::CM_VALIDATE_REQ_SIGNAL_TYPE;
    msg.timer = pilot_timer; // 0 = step 1 (ready); != 0 = step 2 (toggle-observation window)
    msg.result = defs::CM_VALIDATE_REQ_RESULT_READY;

    messages::HomeplugMessage message;
    message.set_source(ev_mac);
    message.setup_payload(&msg, sizeof(msg), defs::MMTYPE_CM_VALIDATE | defs::MMTYPE_MODE_REQ, defs::MMV::AV_1_1);
    return message;
}

messages::HomeplugMessage create_lumissil_link_status_cnf(EvMac const& source_mac, uint8_t link_status) {
    messages::lumissil::nscm_get_d_link_status_cnf msg{};
    msg.link_status = link_status;

    messages::HomeplugMessage message;
    message.set_source(source_mac);
    message.setup_payload(&msg, sizeof(msg), defs::lumissil::MMTYPE_NSCM_GET_D_LINK_STATUS | defs::MMTYPE_MODE_CNF,
                          defs::MMV::AV_1_0);
    return message;
}

messages::HomeplugMessage create_short_lumissil_link_status_cnf(EvMac const& source_mac, uint8_t link_status) {
    auto message = create_lumissil_link_status_cnf(source_mac, link_status);
    message.mark_received_length(messages::HOMEPLUG_PAYLOAD_OFFSET +
                                 sizeof(messages::lumissil::nscm_get_d_link_status_cnf));
    return message;
}

messages::HomeplugMessage create_qualcomm_link_status_cnf(EvMac const& source_mac, uint8_t link_status) {
    messages::qualcomm::link_status_cnf msg{};
    msg.link_status = link_status;

    messages::HomeplugMessage message;
    message.set_source(source_mac);
    message.setup_payload(&msg, sizeof(msg), defs::qualcomm::MMTYPE_LINK_STATUS | defs::MMTYPE_MODE_CNF,
                          defs::MMV::AV_1_0);
    return message;
}

messages::HomeplugMessage create_short_qualcomm_link_status_cnf(EvMac const& source_mac, uint8_t link_status) {
    auto message = create_qualcomm_link_status_cnf(source_mac, link_status);
    message.mark_received_length(messages::HOMEPLUG_PAYLOAD_OFFSET + sizeof(messages::qualcomm::link_status_cnf));
    return message;
}

messages::HomeplugMessage create_cm_nw_stats_cnf(EvMac const& source_mac, uint8_t num_stas) {
    messages::cm_nw_stats_cnf msg{};
    msg.num_stas = num_stas;

    messages::HomeplugMessage message;
    message.set_source(source_mac);
    message.setup_payload(&msg, sizeof(msg), defs::MMTYPE_CM_NW_STATS | defs::MMTYPE_MODE_CNF, defs::MMV::AV_1_1);
    return message;
}

bool is_cm_nw_stats_req(messages::HomeplugMessage const& msg) {
    return msg.get_mmtype() == (defs::MMTYPE_CM_NW_STATS | defs::MMTYPE_MODE_REQ);
}

bool is_slac_parm_cnf(messages::HomeplugMessage const& msg) {
    return msg.get_mmtype() == (defs::MMTYPE_CM_SLAC_PARAM | defs::MMTYPE_MODE_CNF);
}

bool is_cm_atten_char_ind(messages::HomeplugMessage const& msg) {
    return msg.get_mmtype() == (defs::MMTYPE_CM_ATTEN_CHAR | defs::MMTYPE_MODE_IND);
}

bool is_cm_validate_cnf(messages::HomeplugMessage const& msg) {
    return msg.get_mmtype() == (defs::MMTYPE_CM_VALIDATE | defs::MMTYPE_MODE_CNF);
}

bool is_cm_slac_match_cnf(messages::HomeplugMessage const& msg) {
    return msg.get_mmtype() == (defs::MMTYPE_CM_SLAC_MATCH | defs::MMTYPE_MODE_CNF);
}

std::size_t count_slac_parm_cnf(std::vector<SentMessage> const& messages) {
    return std::count_if(messages.begin(), messages.end(),
                         [](auto const& entry) { return is_slac_parm_cnf(entry.hp_message); });
}

std::size_t count_cm_atten_char_ind(std::vector<SentMessage> const& messages) {
    return std::count_if(messages.begin(), messages.end(),
                         [](auto const& entry) { return is_cm_atten_char_ind(entry.hp_message); });
}

std::size_t count_cm_validate_cnf(std::vector<SentMessage> const& messages) {
    return std::count_if(messages.begin(), messages.end(),
                         [](auto const& entry) { return is_cm_validate_cnf(entry.hp_message); });
}

std::size_t count_cm_slac_match_cnf(std::vector<SentMessage> const& messages) {
    return std::count_if(messages.begin(), messages.end(),
                         [](auto const& entry) { return is_cm_slac_match_cnf(entry.hp_message); });
}

bool is_qualcomm_link_status_req(messages::HomeplugMessage const& msg) {
    return msg.get_mmtype() == (defs::qualcomm::MMTYPE_LINK_STATUS | defs::MMTYPE_MODE_REQ);
}

std::size_t count_qualcomm_link_status_req(std::vector<SentMessage> const& messages) {
    return std::count_if(messages.begin(), messages.end(),
                         [](auto const& entry) { return is_qualcomm_link_status_req(entry.hp_message); });
}

std::size_t count_cm_nw_stats_req(std::vector<SentMessage> const& messages) {
    return std::count_if(messages.begin(), messages.end(),
                         [](auto const& entry) { return is_cm_nw_stats_req(entry.hp_message); });
}

bool is_cm_amp_map_req(messages::HomeplugMessage const& msg) {
    return msg.get_mmtype() == (defs::MMTYPE_CM_AMP_MAP | defs::MMTYPE_MODE_REQ);
}

std::size_t count_cm_amp_map_req(std::vector<SentMessage> const& messages) {
    return std::count_if(messages.begin(), messages.end(),
                         [](auto const& entry) { return is_cm_amp_map_req(entry.hp_message); });
}

bool is_cm_slac_match_cnf_to(messages::HomeplugMessage const& msg, EvMac const& destination_mac) {
    auto const* raw = msg.get_raw_message_ptr();
    return is_cm_slac_match_cnf(msg) && std::equal(std::begin(raw->ethernet_header.ether_dhost),
                                                   std::end(raw->ethernet_header.ether_dhost), destination_mac.begin());
}

std::size_t count_cm_slac_match_cnf_to(std::vector<SentMessage> const& messages, EvMac const& destination_mac) {
    return std::count_if(messages.begin(), messages.end(), [&destination_mac](auto const& entry) {
        return is_cm_slac_match_cnf_to(entry.hp_message, destination_mac);
    });
}

bool get_last_cm_atten_char_ind(std::vector<SentMessage> const& sent_messages,
                                messages::cm_atten_char_ind& atten_char) {
    for (auto it = sent_messages.rbegin(); it != sent_messages.rend(); ++it) {
        if (not is_cm_atten_char_ind(it->hp_message)) {
            continue;
        }
        atten_char = it->hp_message.get_payload<messages::cm_atten_char_ind>();
        return true;
    }
    return false;
}

bool get_last_cm_validate_cnf(std::vector<SentMessage> const& sent_messages, messages::cm_validate_cnf& validate_cnf) {
    for (auto it = sent_messages.rbegin(); it != sent_messages.rend(); ++it) {
        if (not is_cm_validate_cnf(it->hp_message)) {
            continue;
        }
        validate_cnf = it->hp_message.get_payload<messages::cm_validate_cnf>();
        return true;
    }
    return false;
}

bool get_last_cm_slac_match_cnf(std::vector<SentMessage> const& sent_messages, messages::cm_slac_match_cnf& match_cnf) {
    for (auto it = sent_messages.rbegin(); it != sent_messages.rend(); ++it) {
        if (not is_cm_slac_match_cnf(it->hp_message)) {
            continue;
        }
        match_cnf = it->hp_message.get_payload<messages::cm_slac_match_cnf>();
        return true;
    }
    return false;
}

void fill_session_nmk(Context& ctx, uint8_t base) {
    for (std::size_t i = 0; i < defs::NMK_LEN; ++i) {
        ctx.slac_config.session_nmk[i] = static_cast<uint8_t>(base + static_cast<uint8_t>(i));
    }
}

bool expect_nmk_equal(const uint8_t* lhs, Nmk const& rhs) {
    return std::equal(lhs, lhs + defs::NMK_LEN, rhs.begin());
}

bool expect_nmk_equal(Nmk const& lhs, Nmk const& rhs) {
    return lhs == rhs;
}

Nmk expected_failed_match_nmk() {
    return Nmk{0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08, 0x09, 0x0a, 0x0b, 0x0c, 0x0d, 0x0e, 0x0f, 0x10};
}

std::array<uint8_t, defs::AAG_LIST_LEN> calc_expected_aag(uint8_t seed, std::size_t sample_count, int adjustment) {
    std::array<uint8_t, defs::AAG_LIST_LEN> aags{};
    for (std::size_t group = 0; group < defs::AAG_LIST_LEN; ++group) {
        int total = 0;
        for (std::size_t profile = 0; profile < sample_count; ++profile) {
            total += static_cast<int>(seed) + static_cast<int>(profile) + static_cast<int>(group);
        }
        aags[group] = static_cast<uint8_t>(total / static_cast<int>(sample_count) + adjustment);
    }
    return aags;
}

bool assert_true(bool cond, const char* test_name, const char* details) {
    if (not cond) {
        std::printf("[%s] FAIL: %s\n", test_name, details);
        return false;
    }
    return true;
}

// The clock every Context in this file runs on; wait_for() advances it one millisecond per update tick.
test::MockClock test_clock;

template <typename Predicate>
bool wait_for(std::chrono::milliseconds timeout, slac_fsm& machine, Predicate&& predicate) {
    auto const deadline = test_clock.now() + timeout;
    while (test_clock.now() < deadline) {
        if (predicate()) {
            return true;
        }
        machine.update();
        test_clock.advance_ms(1);
    }
    return predicate();
}

bool wait_for_match_state(Context const& ctx, SlacState expected, slac_fsm& machine, int timeout_ms) {
    const auto state_match = [&ctx, expected]() { return ctx.status.match_state == expected; };
    return wait_for(std::chrono::milliseconds(timeout_ms), machine, state_match);
}

bool wait_for_parm_cnf_count(std::vector<SentMessage> const& sent_messages, size_t expected, slac_fsm& machine,
                             int timeout_ms) {
    const auto check_count = [&sent_messages, expected]() { return count_slac_parm_cnf(sent_messages) >= expected; };
    return wait_for(std::chrono::milliseconds(timeout_ms), machine, check_count);
}

bool wait_for_atten_char_ind_count(std::vector<SentMessage> const& sent_messages, size_t expected, slac_fsm& machine,
                                   int timeout_ms) {
    const auto check_count = [&sent_messages, expected]() {
        return count_cm_atten_char_ind(sent_messages) >= expected;
    };
    return wait_for(std::chrono::milliseconds(timeout_ms), machine, check_count);
}

bool assert_stays_at_count(std::size_t expected, std::vector<SentMessage> const& sent_messages, slac_fsm& machine,
                           int timeout_ms) {
    const auto observed_count_increase = [&sent_messages, expected]() {
        return count_cm_atten_char_ind(sent_messages) > expected;
    };
    if (count_cm_atten_char_ind(sent_messages) > expected) {
        return false;
    }
    return not wait_for(std::chrono::milliseconds(timeout_ms), machine, observed_count_increase);
}

bool assert_parm_cnf_count_stays_at(std::size_t expected, std::vector<SentMessage> const& sent_messages,
                                    slac_fsm& machine, int timeout_ms) {
    const auto observed_count_increase = [&sent_messages, expected]() {
        return count_slac_parm_cnf(sent_messages) > expected;
    };
    if (count_slac_parm_cnf(sent_messages) > expected) {
        return false;
    }
    return not wait_for(std::chrono::milliseconds(timeout_ms), machine, observed_count_increase);
}

bool assert_validate_cnf_count_stays_at(std::size_t expected, std::vector<SentMessage> const& sent_messages,
                                        slac_fsm& machine, int timeout_ms) {
    const auto observed_count_increase = [&sent_messages, expected]() {
        return count_cm_validate_cnf(sent_messages) > expected;
    };
    if (count_cm_validate_cnf(sent_messages) > expected) {
        return false;
    }
    return not wait_for(std::chrono::milliseconds(timeout_ms), machine, observed_count_increase);
}

// Drive one EV through CM_SLAC_PARM.REQ, sounding and CM_ATTEN_CHAR.RSP into WaitSlacMatch.
bool reach_wait_slac_match(std::vector<SentMessage> const& sent_messages, slac_fsm& machine, EvMac const& ev_mac,
                           RunId const& run_id, const char* test_name, int timeout_ms = 2000) {
    const auto initial_parm_count = count_slac_parm_cnf(sent_messages);
    const auto initial_atten_count = count_cm_atten_char_ind(sent_messages);

    machine.message(create_cm_slac_parm_req(ev_mac, run_id));
    if (!wait_for_parm_cnf_count(sent_messages, initial_parm_count + 1, machine, timeout_ms)) {
        return assert_true(false, test_name, "did not emit CM_SLAC_PARM.CNF");
    }
    machine.message(create_cm_start_atten_char_ind(ev_mac, run_id));

    for (std::size_t i = 0; i < defs::CM_SLAC_PARM_CNF_NUM_SOUNDS; ++i) {
        machine.message(create_cm_atten_profile_ind(ev_mac, static_cast<uint8_t>(0xA0 + i)));
    }
    if (!wait_for_atten_char_ind_count(sent_messages, initial_atten_count + 1, machine, timeout_ms)) {
        return assert_true(false, test_name, "did not emit CM_ATTEN_CHAR.IND");
    }

    machine.message(create_cm_atten_char_rsp(ev_mac, run_id));
    return true;
}

bool perform_full_match_sequence(Context& ctx, std::vector<SentMessage>& sent_messages, slac_fsm& machine,
                                 EvMac const& ev_mac, RunId const& run_id, SlacState expected_state, int timeout_ms) {
    const char* test_name = "perform_full_match_sequence";
    if (!reach_wait_slac_match(sent_messages, machine, ev_mac, run_id, test_name, timeout_ms)) {
        return false;
    }
    EvMac evse_mac{};
    std::copy(std::begin(ctx.evse_mac), std::end(ctx.evse_mac), evse_mac.begin());
    machine.message(create_cm_slac_match_req(ev_mac, run_id, evse_mac));
    if (!wait_for_match_state(ctx, expected_state, machine, timeout_ms)) {
        return assert_true(false, test_name, "did not reach expected post-match state");
    }
    return true;
}

void configure_common(Context& ctx) {
    ctx.slac_config.request_info_delay = 1ms;
    ctx.slac_config.set_key_timeout = 5ms;
    ctx.slac_config.set_key_max_attempts = 3;
    ctx.slac_config.slac_init_timeout = 5000ms;
    ctx.slac_config.chip_reset.enabled = false;
    ctx.slac_config.reset_instead_of_fail = false;
    ctx.slac_config.regenerate_key_on_reset = true;
    ctx.slac_config.ac_mode_five_percent = false;
}

void configure_wait_for_link(Context& ctx) {
    ctx.modem_vendor = defs::ModemVendor::Lumissil;
    ctx.slac_config.link_status.do_detect = true;
    ctx.slac_config.link_status.retry = 20ms;
    ctx.slac_config.link_status.timeout = 300ms;
}

bool enter_matching_state(Context& ctx, slac_fsm& machine) {
    const char* test_name = "enter_matching_state";
    if (!wait_for_match_state(ctx, SlacState::Reset, machine, 200)) {
        return assert_true(false, test_name, "did not enter Reset state");
    }

    machine.message(create_cm_set_key_cnf(defs::CM_SET_KEY_CNF_RESULT_MODEM_COMPAT_SUCCESS));
    if (!wait_for_match_state(ctx, SlacState::Idle, machine, 100)) {
        return assert_true(false, test_name, "did not transition to Idle on CM_SET_KEY.CNF");
    }

    machine.enter_bcd();
    if (!wait_for_match_state(ctx, SlacState::Matching, machine, 100)) {
        return assert_true(false, test_name, "did not transition to Matching on enter_bcd");
    }

    return true;
}

RunId fill_run_id(std::uint8_t base) {
    RunId run_id{};
    for (std::size_t i = 0; i < run_id.size(); ++i) {
        run_id[i] = static_cast<uint8_t>(base + i);
    }
    return run_id;
}

bool test_duplicate_cm_slac_parm_req_restarts_same_session() {
    const char* test_name = "test_duplicate_cm_slac_parm_req_restarts_same_session";
    ContextCallbacks callbacks{};
    std::vector<SentMessage> sent_messages;
    callbacks.send_raw_slac = [&sent_messages](messages::HomeplugMessage& hp_message) {
        sent_messages.push_back({sent_messages.size(), hp_message});
        return true;
    };

    callbacks.now = test_clock.source();

    Context ctx(callbacks);
    configure_common(ctx);
    ctx.slac_config.max_matching_sessions = 1;
    EvMac evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::copy(evse_mac.begin(), evse_mac.end(), std::begin(ctx.evse_mac));

    slac_fsm machine(ctx);
    machine.restart_fsm();
    if (!enter_matching_state(ctx, machine)) {
        return false;
    }

    const auto initial_count = count_slac_parm_cnf(sent_messages);
    EvMac ev_mac = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x01};
    auto run_id = fill_run_id(0x11);

    machine.message(create_cm_slac_parm_req(ev_mac, run_id));
    if (!wait_for_parm_cnf_count(sent_messages, initial_count + 1, machine, 100)) {
        return assert_true(false, test_name, "did not emit CM_SLAC_PARM.CNF for initial request");
    }
    if (!assert_true(ctx.status.session_count == 1, test_name, "duplicate request created extra session")) {
        return false;
    }

    machine.message(create_cm_slac_parm_req(ev_mac, run_id));
    if (!wait_for_parm_cnf_count(sent_messages, initial_count + 2, machine, 100)) {
        return assert_true(false, test_name, "did not emit CM_SLAC_PARM.CNF on duplicate request");
    }
    if (!assert_true(ctx.status.session_count == 1, test_name, "same EV MAC + run_id increased session_count")) {
        return false;
    }

    return true;
}

bool test_duplicate_cm_slac_parm_req_restarts_inflight_session() {
    const char* test_name = "test_duplicate_cm_slac_parm_req_restarts_inflight_session";
    ContextCallbacks callbacks{};
    std::vector<SentMessage> sent_messages;
    callbacks.send_raw_slac = [&sent_messages](messages::HomeplugMessage& hp_message) {
        sent_messages.push_back({sent_messages.size(), hp_message});
        return true;
    };

    callbacks.now = test_clock.source();

    Context ctx(callbacks);
    configure_common(ctx);
    EvMac evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::copy(evse_mac.begin(), evse_mac.end(), std::begin(ctx.evse_mac));

    slac_fsm machine(ctx);
    machine.restart_fsm();
    if (!enter_matching_state(ctx, machine)) {
        return false;
    }

    EvMac ev_mac = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x01};
    auto run_id = fill_run_id(0x51);
    const auto initial_parm_cnf_count = count_slac_parm_cnf(sent_messages);

    machine.message(create_cm_slac_parm_req(ev_mac, run_id));
    if (!wait_for_parm_cnf_count(sent_messages, initial_parm_cnf_count + 1, machine, 100)) {
        return assert_true(false, test_name, "did not emit CM_SLAC_PARM.CNF for first request");
    }
    if (!assert_true(ctx.status.session_count == 1, test_name, "first request did not create one session")) {
        return false;
    }

    machine.message(create_cm_start_atten_char_ind(ev_mac, run_id));
    machine.message(create_cm_atten_profile_ind(ev_mac));
    if (!assert_true(ctx.status.session_count == 1, test_name, "session_count changed while in sounding")) {
        return false;
    }

    const auto atten_char_count_before_duplicate = count_cm_atten_char_ind(sent_messages);
    machine.message(create_cm_slac_parm_req(ev_mac, run_id));
    if (!wait_for_parm_cnf_count(sent_messages, initial_parm_cnf_count + 2, machine, 100)) {
        return assert_true(false, test_name, "did not emit CM_SLAC_PARM.CNF for duplicate request");
    }
    if (!assert_true(ctx.status.session_count == 1, test_name, "duplicate request did not keep session count at 1")) {
        return false;
    }

    machine.message(create_cm_start_atten_char_ind(ev_mac, run_id));
    for (int i = 0; i < 9; ++i) {
        machine.message(create_cm_atten_profile_ind(ev_mac, static_cast<uint8_t>(0xA0 + i)));
    }
    if (!assert_true(assert_stays_at_count(atten_char_count_before_duplicate, sent_messages, machine, 80), test_name,
                     "received CM_ATTEN_CHAR.IND before restart-involved profile sequence completed")) {
        return false;
    }

    machine.message(create_cm_atten_profile_ind(ev_mac, 0xA9));
    if (!wait_for_atten_char_ind_count(sent_messages, atten_char_count_before_duplicate + 1, machine, 1000)) {
        return assert_true(false, test_name, "did not emit fresh CM_ATTEN_CHAR.IND after duplicate restart");
    }

    messages::cm_atten_char_ind atten_char;
    if (!get_last_cm_atten_char_ind(sent_messages, atten_char)) {
        return assert_true(false, test_name, "could not read CM_ATTEN_CHAR.IND after duplicate restart");
    }
    if (!assert_true(atten_char.num_sounds == defs::CM_SLAC_PARM_CNF_NUM_SOUNDS, test_name,
                     "CM_ATTEN_CHAR.IND num_sounds still includes pre-duplicate profile")) {
        return false;
    }

    const auto expected_aag =
        calc_expected_aag(0xA0, defs::CM_SLAC_PARM_CNF_NUM_SOUNDS, ctx.slac_config.sounding_atten_adjustment);
    for (std::size_t i = 0; i < defs::AAG_LIST_LEN; ++i) {
        if (!assert_true(atten_char.attenuation_profile.aag[i] == expected_aag[i], test_name,
                         "CM_ATTEN_CHAR.IND attenuation profile contains pre-duplicate samples")) {
            return false;
        }
    }

    return true;
}

bool test_atten_char_ind_sent_promptly_after_last_sound() {
    // ISO 15118-3 / EvseSlac behavior: the sounding phase ends as soon as the
    // CM_SLAC_PARM_CNF_NUM_SOUNDS'th CM_ATTEN_PROFILE.IND arrives, and the
    // CM_ATTEN_CHAR.IND follows FINALIZE_SOUNDING_DELAY_MS (45 ms) later. It must
    // NOT wait out the full TT_EVSE_MATCH_MNBC (600 ms) sounding window. A
    // Sounding-internal transition used to consume every profile before the
    // exit row's guard was evaluated, so the fast path was dead code.
    const char* test_name = "test_atten_char_ind_sent_promptly_after_last_sound";
    ContextCallbacks callbacks{};
    std::vector<SentMessage> sent_messages;
    callbacks.send_raw_slac = [&sent_messages](messages::HomeplugMessage& hp_message) {
        sent_messages.push_back({sent_messages.size(), hp_message});
        return true;
    };

    callbacks.now = test_clock.source();

    Context ctx(callbacks);
    configure_common(ctx);
    EvMac evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::copy(evse_mac.begin(), evse_mac.end(), std::begin(ctx.evse_mac));

    slac_fsm machine(ctx);
    machine.restart_fsm();
    if (!enter_matching_state(ctx, machine)) {
        return false;
    }

    EvMac ev_mac = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x01};
    auto run_id = fill_run_id(0x71);

    machine.message(create_cm_slac_parm_req(ev_mac, run_id));
    if (!wait_for_parm_cnf_count(sent_messages, 1, machine, 100)) {
        return assert_true(false, test_name, "did not emit CM_SLAC_PARM.CNF");
    }

    machine.message(create_cm_start_atten_char_ind(ev_mac, run_id));
    for (std::size_t i = 0; i < defs::CM_SLAC_PARM_CNF_NUM_SOUNDS; ++i) {
        machine.message(create_cm_atten_profile_ind(ev_mac, static_cast<uint8_t>(0xA0 + i)));
    }

    // Well below TT_EVSE_MATCH_MNBC_MS (600 ms): only the last-sound fast path can make this.
    const auto last_sound_time = test_clock.now();
    if (!wait_for_atten_char_ind_count(sent_messages, 1, machine, 300)) {
        return assert_true(false, test_name,
                           "CM_ATTEN_CHAR.IND not sent within 300 ms of the last sound (fast path dead, "
                           "session waits out the full 600 ms TT_EVSE_MATCH_MNBC window)");
    }
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(test_clock.now() - last_sound_time);
    if (!assert_true(elapsed.count() < 300, test_name, "CM_ATTEN_CHAR.IND arrived too late after the last sound")) {
        return false;
    }

    messages::cm_atten_char_ind atten_char;
    if (!get_last_cm_atten_char_ind(sent_messages, atten_char)) {
        return assert_true(false, test_name, "could not read CM_ATTEN_CHAR.IND");
    }
    return assert_true(atten_char.num_sounds == defs::CM_SLAC_PARM_CNF_NUM_SOUNDS, test_name,
                       "CM_ATTEN_CHAR.IND num_sounds != CM_SLAC_PARM_CNF_NUM_SOUNDS");
}

bool test_atten_char_ind_ignores_sounds_beyond_num_sounds() {
    // EvseSlac leaves the sounding sub-state on the 10th profile and rejects any
    // further CM_ATTEN_PROFILE.IND, so num_sounds is never > CM_SLAC_PARM_CNF_NUM_SOUNDS
    // and the average covers exactly the first 10 samples. Feeding 12 profiles must
    // not produce num_sounds=12 or an average over 12 samples.
    const char* test_name = "test_atten_char_ind_ignores_sounds_beyond_num_sounds";
    ContextCallbacks callbacks{};
    std::vector<SentMessage> sent_messages;
    callbacks.send_raw_slac = [&sent_messages](messages::HomeplugMessage& hp_message) {
        sent_messages.push_back({sent_messages.size(), hp_message});
        return true;
    };

    callbacks.now = test_clock.source();

    Context ctx(callbacks);
    configure_common(ctx);
    EvMac evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::copy(evse_mac.begin(), evse_mac.end(), std::begin(ctx.evse_mac));

    slac_fsm machine(ctx);
    machine.restart_fsm();
    if (!enter_matching_state(ctx, machine)) {
        return false;
    }

    EvMac ev_mac = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x01};
    auto run_id = fill_run_id(0x81);

    machine.message(create_cm_slac_parm_req(ev_mac, run_id));
    if (!wait_for_parm_cnf_count(sent_messages, 1, machine, 100)) {
        return assert_true(false, test_name, "did not emit CM_SLAC_PARM.CNF");
    }

    machine.message(create_cm_start_atten_char_ind(ev_mac, run_id));
    constexpr std::size_t excess_profiles = defs::CM_SLAC_PARM_CNF_NUM_SOUNDS + 2;
    for (std::size_t i = 0; i < excess_profiles; ++i) {
        machine.message(create_cm_atten_profile_ind(ev_mac, static_cast<uint8_t>(0xA0 + i)));
    }

    // Generous window: this test only checks the cap, not the fast-path timing.
    if (!wait_for_atten_char_ind_count(sent_messages, 1, machine, 1000)) {
        return assert_true(false, test_name, "did not emit CM_ATTEN_CHAR.IND");
    }

    messages::cm_atten_char_ind atten_char;
    if (!get_last_cm_atten_char_ind(sent_messages, atten_char)) {
        return assert_true(false, test_name, "could not read CM_ATTEN_CHAR.IND");
    }
    if (!assert_true(atten_char.num_sounds == defs::CM_SLAC_PARM_CNF_NUM_SOUNDS, test_name,
                     "num_sounds exceeds CM_SLAC_PARM_CNF_NUM_SOUNDS (excess profiles were counted)")) {
        return false;
    }

    const auto expected_aag =
        calc_expected_aag(0xA0, defs::CM_SLAC_PARM_CNF_NUM_SOUNDS, ctx.slac_config.sounding_atten_adjustment);
    for (std::size_t i = 0; i < defs::AAG_LIST_LEN; ++i) {
        if (!assert_true(atten_char.attenuation_profile.aag[i] == expected_aag[i], test_name,
                         "attenuation average includes profiles beyond CM_SLAC_PARM_CNF_NUM_SOUNDS")) {
            return false;
        }
    }

    return true;
}

bool test_invalid_cm_slac_parm_req_is_ignored() {
    const char* test_name = "test_invalid_cm_slac_parm_req_is_ignored";
    ContextCallbacks callbacks{};
    std::vector<SentMessage> sent_messages;
    callbacks.send_raw_slac = [&sent_messages](messages::HomeplugMessage& hp_message) {
        sent_messages.push_back({sent_messages.size(), hp_message});
        return true;
    };

    callbacks.now = test_clock.source();

    Context ctx(callbacks);
    configure_common(ctx);
    EvMac evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::copy(evse_mac.begin(), evse_mac.end(), std::begin(ctx.evse_mac));

    slac_fsm machine(ctx);
    machine.restart_fsm();
    if (!enter_matching_state(ctx, machine)) {
        return false;
    }

    EvMac ev_mac = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x01};
    auto run_id = fill_run_id(0x61);
    const auto baseline_parm_cnf_count = count_slac_parm_cnf(sent_messages);

    machine.message(create_cm_slac_parm_req(ev_mac, run_id));
    if (!wait_for_parm_cnf_count(sent_messages, baseline_parm_cnf_count + 1, machine, 100)) {
        return assert_true(false, test_name, "did not emit CM_SLAC_PARM.CNF for valid request");
    }
    const auto valid_parm_cnf_count = count_slac_parm_cnf(sent_messages);
    if (!assert_true(ctx.status.session_count == 1, test_name, "valid request did not create session")) {
        return false;
    }

    machine.message(create_cm_slac_parm_req(ev_mac, run_id, false));
    if (!assert_parm_cnf_count_stays_at(valid_parm_cnf_count, sent_messages, machine, 80)) {
        return assert_true(false, test_name, "invalid duplicate request emitted CM_SLAC_PARM.CNF");
    }

    if (!assert_true(ctx.status.session_count == 1, test_name, "invalid duplicate request changed session_count")) {
        return false;
    }

    return true;
}

bool test_short_cm_slac_param_req_does_not_create_session() {
    const char* test_name = "test_short_cm_slac_param_req_does_not_create_session";
    ContextCallbacks callbacks{};
    std::vector<SentMessage> sent_messages;
    callbacks.send_raw_slac = [&sent_messages](messages::HomeplugMessage& hp_message) {
        sent_messages.push_back({sent_messages.size(), hp_message});
        return true;
    };

    callbacks.now = test_clock.source();

    Context ctx(callbacks);
    configure_common(ctx);
    EvMac evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::copy(evse_mac.begin(), evse_mac.end(), std::begin(ctx.evse_mac));

    slac_fsm machine(ctx);
    machine.restart_fsm();
    if (!enter_matching_state(ctx, machine)) {
        return false;
    }

    auto const baseline_parm_cnf_count = count_slac_parm_cnf(sent_messages);
    auto const baseline_session_count = ctx.status.session_count;

    EvMac ev_mac = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x01};
    auto run_id = fill_run_id(0x60);

    auto const short_cm_slac_parm_req = create_short_cm_slac_parm_req(ev_mac, run_id);
    if (!assert_true(short_cm_slac_parm_req.frame_size() < defs::MME_MIN_LENGTH, test_name,
                     "short CM_SLAC_PARAM.REQ is not below minimum expected-frame length")) {
        return false;
    }
    if (!assert_true(not short_cm_slac_parm_req.has_payload<std::uint8_t>(), test_name,
                     "short CM_SLAC_PARAM.REQ exposes HomePlug payload bytes")) {
        return false;
    }
    machine.message(short_cm_slac_parm_req);
    auto changed = wait_for(std::chrono::milliseconds(80), machine,
                            [&sent_messages, baseline_parm_cnf_count, &ctx, baseline_session_count]() {
                                return (count_slac_parm_cnf(sent_messages) > baseline_parm_cnf_count) ||
                                       (ctx.status.session_count != baseline_session_count);
                            });
    return assert_true(not changed, test_name, "short CM_SLAC_PARAM.REQ created session or emitted CNF");
}

bool test_different_run_id_creates_new_session() {
    const char* test_name = "test_different_run_id_creates_new_session";
    ContextCallbacks callbacks{};
    std::vector<SentMessage> sent_messages;
    callbacks.send_raw_slac = [&sent_messages](messages::HomeplugMessage& hp_message) {
        sent_messages.push_back({sent_messages.size(), hp_message});
        return true;
    };

    callbacks.now = test_clock.source();

    Context ctx(callbacks);
    configure_common(ctx);
    EvMac evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::copy(evse_mac.begin(), evse_mac.end(), std::begin(ctx.evse_mac));

    slac_fsm machine(ctx);
    machine.restart_fsm();
    if (!enter_matching_state(ctx, machine)) {
        return false;
    }

    const auto initial_count = count_slac_parm_cnf(sent_messages);
    EvMac ev_mac = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x01};
    auto run_id_1 = fill_run_id(0x21);
    auto run_id_2 = fill_run_id(0x31);

    machine.message(create_cm_slac_parm_req(ev_mac, run_id_1));
    if (!wait_for_parm_cnf_count(sent_messages, initial_count + 1, machine, 100)) {
        return assert_true(false, test_name, "did not emit CM_SLAC_PARM.CNF for first request");
    }
    if (!assert_true(ctx.status.session_count == 1, test_name, "first request did not create one session")) {
        return false;
    }

    machine.message(create_cm_slac_parm_req(ev_mac, run_id_2));
    if (!wait_for_parm_cnf_count(sent_messages, initial_count + 2, machine, 100)) {
        return assert_true(false, test_name, "did not emit CM_SLAC_PARM.CNF for second request");
    }
    if (!assert_true(ctx.status.session_count == 2, test_name, "different run_id did not create second session")) {
        return false;
    }

    return true;
}

bool test_different_ev_mac_creates_new_session() {
    const char* test_name = "test_different_ev_mac_creates_new_session";
    ContextCallbacks callbacks{};
    std::vector<SentMessage> sent_messages;
    callbacks.send_raw_slac = [&sent_messages](messages::HomeplugMessage& hp_message) {
        sent_messages.push_back({sent_messages.size(), hp_message});
        return true;
    };

    callbacks.now = test_clock.source();

    Context ctx(callbacks);
    configure_common(ctx);
    EvMac evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::copy(evse_mac.begin(), evse_mac.end(), std::begin(ctx.evse_mac));

    slac_fsm machine(ctx);
    machine.restart_fsm();
    if (!enter_matching_state(ctx, machine)) {
        return false;
    }

    const auto initial_count = count_slac_parm_cnf(sent_messages);
    auto run_id = fill_run_id(0x41);
    EvMac ev_mac_1 = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x01};
    EvMac ev_mac_2 = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x02};

    machine.message(create_cm_slac_parm_req(ev_mac_1, run_id));
    if (!wait_for_parm_cnf_count(sent_messages, initial_count + 1, machine, 100)) {
        return assert_true(false, test_name, "did not emit CM_SLAC_PARM.CNF for first request");
    }
    if (!assert_true(ctx.status.session_count == 1, test_name, "first request did not create one session")) {
        return false;
    }

    machine.message(create_cm_slac_parm_req(ev_mac_2, run_id));
    if (!wait_for_parm_cnf_count(sent_messages, initial_count + 2, machine, 100)) {
        return assert_true(false, test_name, "did not emit CM_SLAC_PARM.CNF for second request");
    }
    if (!assert_true(ctx.status.session_count == 2, test_name, "different EV MAC did not create second session")) {
        return false;
    }

    return true;
}

bool test_start_atten_char_only_advances_matching_session() {
    const char* test_name = "test_start_atten_char_only_advances_matching_session";
    ContextCallbacks callbacks{};
    std::vector<SentMessage> sent_messages;
    callbacks.send_raw_slac = [&sent_messages](messages::HomeplugMessage& hp_message) {
        sent_messages.push_back({sent_messages.size(), hp_message});
        return true;
    };

    callbacks.now = test_clock.source();

    Context ctx(callbacks);
    configure_common(ctx);
    EvMac evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::copy(evse_mac.begin(), evse_mac.end(), std::begin(ctx.evse_mac));

    slac_fsm machine(ctx);
    machine.restart_fsm();
    if (!enter_matching_state(ctx, machine)) {
        return false;
    }

    // Two concurrent matching sessions, distinct EV MAC and run_id.
    EvMac ev_mac_a = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x01};
    EvMac ev_mac_b = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x02};
    auto run_id_a = fill_run_id(0x10);
    auto run_id_b = fill_run_id(0x60);

    const auto initial_parm = count_slac_parm_cnf(sent_messages);
    machine.message(create_cm_slac_parm_req(ev_mac_a, run_id_a));
    machine.message(create_cm_slac_parm_req(ev_mac_b, run_id_b));
    if (!wait_for_parm_cnf_count(sent_messages, initial_parm + 2, machine, 200)) {
        return assert_true(false, test_name, "did not emit CM_SLAC_PARM.CNF for both requests");
    }
    if (!assert_true(ctx.status.session_count == 2, test_name, "expected two active sessions")) {
        return false;
    }

    // Deliver a single CM_START_ATTEN_CHAR.IND that identifies session A only.
    const auto initial_atten = count_cm_atten_char_ind(sent_messages);
    machine.message(create_cm_start_atten_char_ind(ev_mac_a, run_id_a));

    // Sound session A to completion: it must emit exactly one CM_ATTEN_CHAR.IND, addressed to A.
    for (std::size_t i = 0; i < defs::CM_SLAC_PARM_CNF_NUM_SOUNDS; ++i) {
        machine.message(create_cm_atten_profile_ind(ev_mac_a, static_cast<uint8_t>(0xA0 + i)));
    }
    if (!wait_for_atten_char_ind_count(sent_messages, initial_atten + 1, machine, 700)) {
        return assert_true(false, test_name, "session A did not emit CM_ATTEN_CHAR.IND");
    }
    messages::cm_atten_char_ind atten_char{};
    if (!get_last_cm_atten_char_ind(sent_messages, atten_char)) {
        return assert_true(false, test_name, "could not read CM_ATTEN_CHAR.IND");
    }
    if (!assert_true(std::equal(ev_mac_a.begin(), ev_mac_a.end(), atten_char.source_address), test_name,
                     "CM_ATTEN_CHAR.IND was not addressed to session A")) {
        return false;
    }

    // Session B never received its own START_ATTEN, so it must still be waiting and ignore sound
    // profiles: no further CM_ATTEN_CHAR.IND may be emitted. With the bug, A's START_ATTEN advanced
    // B too, and these profiles would finalize B into a second CM_ATTEN_CHAR.IND.
    for (std::size_t i = 0; i < defs::CM_SLAC_PARM_CNF_NUM_SOUNDS; ++i) {
        machine.message(create_cm_atten_profile_ind(ev_mac_b, static_cast<uint8_t>(0xB0 + i)));
    }
    return assert_true(assert_stays_at_count(initial_atten + 1, sent_messages, machine, 150), test_name,
                       "session B advanced on another session's CM_START_ATTEN_CHAR.IND");
}

bool test_matching_sessions_respect_max_matching_sessions() {
    const char* test_name = "test_matching_sessions_respect_max_matching_sessions";
    ContextCallbacks callbacks{};
    std::vector<SentMessage> sent_messages;
    std::size_t cm_parm_req_signal_count = 0;
    std::size_t warning_count = 0;
    callbacks.send_raw_slac = [&sent_messages](messages::HomeplugMessage& hp_message) {
        sent_messages.push_back({sent_messages.size(), hp_message});
        return true;
    };
    callbacks.signal_ev_mac_address_parm_req = [&cm_parm_req_signal_count](const std::string&) {
        ++cm_parm_req_signal_count;
    };
    callbacks.log_warn = [&warning_count](const std::string&) { ++warning_count; };

    callbacks.now = test_clock.source();

    Context ctx(callbacks);
    configure_common(ctx);
    ctx.slac_config.max_matching_sessions = 3;
    EvMac evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::copy(evse_mac.begin(), evse_mac.end(), std::begin(ctx.evse_mac));

    slac_fsm machine(ctx);
    machine.restart_fsm();
    if (!enter_matching_state(ctx, machine)) {
        return false;
    }

    const auto initial_count = count_slac_parm_cnf(sent_messages);
    EvMac ev_mac = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x01};
    auto run_id_1 = fill_run_id(0x21);
    auto run_id_2 = fill_run_id(0x31);
    auto run_id_3 = fill_run_id(0x41);
    auto run_id_4 = fill_run_id(0x51);

    machine.message(create_cm_slac_parm_req(ev_mac, run_id_1));
    if (!wait_for_parm_cnf_count(sent_messages, initial_count + 1, machine, 100)) {
        return assert_true(false, test_name, "did not emit CM_SLAC_PARM.CNF for first request");
    }
    if (!assert_true(ctx.status.session_count == 1, test_name, "first request did not create one session")) {
        return false;
    }
    if (!assert_true(cm_parm_req_signal_count == 1, test_name, "first request did not signal first CM_SLAC_PARM.CNF")) {
        return false;
    }

    machine.message(create_cm_slac_parm_req(ev_mac, run_id_2));
    if (!wait_for_parm_cnf_count(sent_messages, initial_count + 2, machine, 100)) {
        return assert_true(false, test_name, "did not emit CM_SLAC_PARM.CNF for second request");
    }
    if (!assert_true(ctx.status.session_count == 2, test_name, "second run_id did not create second session")) {
        return false;
    }
    if (!assert_true(cm_parm_req_signal_count == 2, test_name,
                     "second request did not signal second CM_SLAC_PARM.CNF")) {
        return false;
    }

    machine.message(create_cm_slac_parm_req(ev_mac, run_id_3));
    if (!wait_for_parm_cnf_count(sent_messages, initial_count + 3, machine, 100)) {
        return assert_true(false, test_name, "did not emit CM_SLAC_PARM.CNF for third request");
    }
    if (!assert_true(ctx.status.session_count == 3, test_name, "third run_id did not create third session")) {
        return false;
    }
    if (!assert_true(cm_parm_req_signal_count == 3, test_name, "third request did not signal third CM_SLAC_PARM.CNF")) {
        return false;
    }

    auto maxed_count = count_slac_parm_cnf(sent_messages);
    auto warning_count_before_cap = warning_count;
    machine.message(create_cm_slac_parm_req(ev_mac, run_id_4));
    if (!assert_parm_cnf_count_stays_at(maxed_count, sent_messages, machine, 100)) {
        return assert_true(false, test_name, "additional request beyond cap emitted CM_SLAC_PARM.CNF");
    }
    if (!assert_true(ctx.status.session_count == 3, test_name, "session_count increased beyond configured cap")) {
        return false;
    }
    if (!assert_true(cm_parm_req_signal_count == 3, test_name, "ignored request signaled CM_SLAC_PARM.CNF")) {
        return false;
    }
    if (!assert_true(warning_count == warning_count_before_cap + 1, test_name,
                     "ignored request did not log exactly one warning")) {
        return false;
    }

    auto duplicate_count = count_slac_parm_cnf(sent_messages);
    machine.message(create_cm_slac_parm_req(ev_mac, run_id_1));
    if (!wait_for_parm_cnf_count(sent_messages, duplicate_count + 1, machine, 100)) {
        return assert_true(false, test_name, "existing identity did not receive CM_SLAC_PARM.CNF at cap");
    }
    if (!assert_true(ctx.status.session_count == 3, test_name,
                     "session_count changed after existing identity restart")) {
        return false;
    }
    if (!assert_true(cm_parm_req_signal_count == 4, test_name,
                     "existing identity restart did not signal CM_SLAC_PARM.CNF")) {
        return false;
    }
    if (!assert_true(warning_count == warning_count_before_cap + 1, test_name,
                     "existing identity restart logged an over-cap warning")) {
        return false;
    }

    return true;
}

bool test_invalid_max_matching_sessions_is_clamped() {
    const char* test_name = "test_invalid_max_matching_sessions_is_clamped";
    ContextCallbacks callbacks{};
    std::vector<SentMessage> sent_messages;
    callbacks.send_raw_slac = [&sent_messages](messages::HomeplugMessage& hp_message) {
        sent_messages.push_back({sent_messages.size(), hp_message});
        return true;
    };

    callbacks.now = test_clock.source();

    Context ctx(callbacks);
    configure_common(ctx);
    ctx.slac_config.max_matching_sessions = 0;
    EvMac evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::copy(evse_mac.begin(), evse_mac.end(), std::begin(ctx.evse_mac));

    slac_fsm machine(ctx);
    machine.restart_fsm();
    if (!enter_matching_state(ctx, machine)) {
        return false;
    }

    const auto initial_count = count_slac_parm_cnf(sent_messages);
    EvMac ev_mac = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x01};
    auto run_id_1 = fill_run_id(0x61);
    auto run_id_2 = fill_run_id(0x71);

    machine.message(create_cm_slac_parm_req(ev_mac, run_id_1));
    if (!wait_for_parm_cnf_count(sent_messages, initial_count + 1, machine, 100)) {
        return assert_true(false, test_name, "did not emit CM_SLAC_PARM.CNF for first request");
    }
    if (!assert_true(ctx.status.session_count == 1, test_name, "invalid cap did not allow one session")) {
        return false;
    }

    auto capped_count = count_slac_parm_cnf(sent_messages);
    machine.message(create_cm_slac_parm_req(ev_mac, run_id_2));
    if (!assert_parm_cnf_count_stays_at(capped_count, sent_messages, machine, 100)) {
        return assert_true(false, test_name, "invalid cap allowed a second identity");
    }
    if (!assert_true(ctx.status.session_count == 1, test_name, "invalid cap allowed session_count above one")) {
        return false;
    }

    auto duplicate_count = count_slac_parm_cnf(sent_messages);
    machine.message(create_cm_slac_parm_req(ev_mac, run_id_1));
    if (!wait_for_parm_cnf_count(sent_messages, duplicate_count + 1, machine, 100)) {
        return assert_true(false, test_name, "existing identity did not restart with clamped cap");
    }
    return assert_true(ctx.status.session_count == 1, test_name, "existing identity changed clamped session_count");
}

bool test_debug_simulate_failed_matching_uses_wrong_nmk() {
    const char* test_name = "test_debug_simulate_failed_matching_uses_wrong_nmk";
    ContextCallbacks callbacks{};
    std::vector<SentMessage> sent_messages;
    callbacks.send_raw_slac = [&sent_messages](messages::HomeplugMessage& hp_message) {
        sent_messages.push_back({sent_messages.size(), hp_message});
        return true;
    };

    callbacks.now = test_clock.source();

    Context ctx(callbacks);
    configure_common(ctx);
    fill_session_nmk(ctx, 0x11);
    ctx.slac_config.link_status.debug_simulate_failed_matching = true;

    EvMac evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::copy(evse_mac.begin(), evse_mac.end(), std::begin(ctx.evse_mac));

    slac_fsm machine(ctx);
    machine.restart_fsm();
    if (!enter_matching_state(ctx, machine)) {
        return false;
    }

    EvMac ev_mac = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x01};
    auto run_id = fill_run_id(0x71);
    if (!perform_full_match_sequence(ctx, sent_messages, machine, ev_mac, run_id, SlacState::Matched, 700)) {
        return false;
    }

    messages::cm_slac_match_cnf match_cnf{};
    if (!get_last_cm_slac_match_cnf(sent_messages, match_cnf)) {
        return assert_true(false, test_name, "did not capture CM_SLAC_MATCH.CNF after match request");
    }

    Nmk observed_nmk{};
    Nmk configured_nmk{};
    std::copy(std::begin(match_cnf.nmk), std::end(match_cnf.nmk), observed_nmk.begin());
    std::copy(std::begin(ctx.slac_config.session_nmk), std::end(ctx.slac_config.session_nmk), configured_nmk.begin());
    auto expected_wrong_nmk = expected_failed_match_nmk();

    return assert_true(not expect_nmk_equal(observed_nmk, configured_nmk), test_name,
                       "CM_SLAC_MATCH.CNF used session NMK despite debug_simulate_failed_matching=true") and
           assert_true(expect_nmk_equal(observed_nmk, expected_wrong_nmk), test_name,
                       "CM_SLAC_MATCH.CNF did not carry debug failure NMK");
}

bool test_matching_uses_session_nmk_when_debug_disabled() {
    const char* test_name = "test_matching_uses_session_nmk_when_debug_disabled";
    ContextCallbacks callbacks{};
    std::vector<SentMessage> sent_messages;
    callbacks.send_raw_slac = [&sent_messages](messages::HomeplugMessage& hp_message) {
        sent_messages.push_back({sent_messages.size(), hp_message});
        return true;
    };

    callbacks.now = test_clock.source();

    Context ctx(callbacks);
    configure_common(ctx);
    ctx.slac_config.link_status.debug_simulate_failed_matching = false;
    fill_session_nmk(ctx, 0x22);

    EvMac evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::copy(evse_mac.begin(), evse_mac.end(), std::begin(ctx.evse_mac));

    slac_fsm machine(ctx);
    machine.restart_fsm();
    if (!enter_matching_state(ctx, machine)) {
        return false;
    }

    EvMac ev_mac = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x02};
    auto run_id = fill_run_id(0x72);
    if (!perform_full_match_sequence(ctx, sent_messages, machine, ev_mac, run_id, SlacState::Matched, 700)) {
        return false;
    }

    messages::cm_slac_match_cnf match_cnf{};
    if (!get_last_cm_slac_match_cnf(sent_messages, match_cnf)) {
        return assert_true(false, test_name, "did not capture CM_SLAC_MATCH.CNF after match request");
    }

    Nmk observed_nmk{};
    Nmk configured_nmk{};
    std::copy(std::begin(match_cnf.nmk), std::end(match_cnf.nmk), observed_nmk.begin());
    std::copy(std::begin(ctx.slac_config.session_nmk), std::end(ctx.slac_config.session_nmk), configured_nmk.begin());

    return assert_true(expect_nmk_equal(observed_nmk, configured_nmk), test_name,
                       "CM_SLAC_MATCH.CNF did not use configured session NMK");
}

bool test_signal_state_published_through_full_match() {
    const char* test_name = "test_signal_state_published_through_full_match";
    ContextCallbacks callbacks{};
    std::vector<SentMessage> sent_messages;
    std::vector<D3State> published_states;
    callbacks.send_raw_slac = [&sent_messages](messages::HomeplugMessage& hp_message) {
        sent_messages.push_back({sent_messages.size(), hp_message});
        return true;
    };
    callbacks.signal_state = [&published_states](D3State state) { published_states.push_back(state); };

    callbacks.now = test_clock.source();

    Context ctx(callbacks);
    configure_common(ctx);
    fill_session_nmk(ctx, 0x33);

    EvMac evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::copy(evse_mac.begin(), evse_mac.end(), std::begin(ctx.evse_mac));

    slac_fsm machine(ctx);
    machine.restart_fsm();
    if (!enter_matching_state(ctx, machine)) {
        return false;
    }

    EvMac ev_mac = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x03};
    auto run_id = fill_run_id(0x33);
    if (!perform_full_match_sequence(ctx, sent_messages, machine, ev_mac, run_id, SlacState::Matched, 700)) {
        return false;
    }

    // The slac/state interface variable is only observable via signal_state. Unmatched, Matching and
    // Matched must each publish, mirroring the legacy EvseSlac behavior.
    const auto first_index = [&published_states](D3State value) -> long {
        for (std::size_t i = 0; i < published_states.size(); ++i) {
            if (published_states[i] == value) {
                return static_cast<long>(i);
            }
        }
        return -1;
    };
    const auto unmatched_at = first_index(D3State::Unmatched);
    const auto matching_at = first_index(D3State::Matching);
    const auto matched_at = first_index(D3State::Matched);

    if (!assert_true(unmatched_at >= 0, test_name, "UNMATCHED was never published")) {
        return false;
    }
    if (!assert_true(matching_at >= 0, test_name, "MATCHING was never published")) {
        return false;
    }
    if (!assert_true(matched_at >= 0, test_name, "MATCHED was never published")) {
        return false;
    }
    if (!assert_true(unmatched_at < matching_at && matching_at < matched_at, test_name,
                     "published states are not ordered UNMATCHED -> MATCHING -> MATCHED")) {
        return false;
    }
    return assert_true(published_states.back() == D3State::Matched, test_name,
                       "final published state after a successful match is not MATCHED");
}

bool test_signal_state_stays_matching_during_wait_for_link() {
    const char* test_name = "test_signal_state_stays_matching_during_wait_for_link";
    ContextCallbacks callbacks{};
    std::vector<SentMessage> sent_messages;
    std::vector<D3State> published_states;
    callbacks.send_raw_slac = [&sent_messages](messages::HomeplugMessage& hp_message) {
        sent_messages.push_back({sent_messages.size(), hp_message});
        return true;
    };
    callbacks.signal_state = [&published_states](D3State state) { published_states.push_back(state); };
    callbacks.signal_ev_mac_address_match_cnf = [](const std::string&) {};

    callbacks.now = test_clock.source();

    Context ctx(callbacks);
    configure_common(ctx);
    configure_wait_for_link(ctx);
    EvMac evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::copy(evse_mac.begin(), evse_mac.end(), std::begin(ctx.evse_mac));

    slac_fsm machine(ctx);
    machine.restart_fsm();
    if (!enter_matching_state(ctx, machine)) {
        return false;
    }

    EvMac ev_mac = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x08};
    auto run_id = fill_run_id(0x88);
    // With link detection enabled the FSM goes Matching -> WaitForLink (awaiting the PLC link) before
    // Matched. WaitForLink is still part of an in-progress match, so the public state must remain
    // MATCHING and must never dip back to UNMATCHED while waiting for the link.
    if (!perform_full_match_sequence(ctx, sent_messages, machine, ev_mac, run_id, SlacState::WaitForLink, 700)) {
        return false;
    }

    if (!assert_true(not published_states.empty(), test_name, "no SLAC state was published")) {
        return false;
    }
    if (!assert_true(published_states.back() == D3State::Matching, test_name,
                     "public state is not MATCHING while waiting for link")) {
        return false;
    }
    // Once MATCHING has been published, it must not be followed by UNMATCHED during the link wait.
    bool seen_matching = false;
    for (auto const state : published_states) {
        if (state == D3State::Matching) {
            seen_matching = true;
        } else if (seen_matching && state == D3State::Unmatched) {
            return assert_true(false, test_name, "public state dipped to UNMATCHED during WaitForLink");
        }
    }
    return true;
}

bool test_waitforlink_retry_from_same_ev_and_run_id_resends_cnf() {
    const char* test_name = "test_waitforlink_retry_from_same_ev_and_run_id_resends_cnf";
    ContextCallbacks callbacks{};
    std::vector<SentMessage> sent_messages;
    callbacks.send_raw_slac = [&sent_messages](messages::HomeplugMessage& hp_message) {
        sent_messages.push_back({sent_messages.size(), hp_message});
        return true;
    };
    callbacks.signal_ev_mac_address_match_cnf = [](const std::string&) {};

    callbacks.now = test_clock.source();

    Context ctx(callbacks);
    configure_common(ctx);
    configure_wait_for_link(ctx);
    EvMac evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::copy(evse_mac.begin(), evse_mac.end(), std::begin(ctx.evse_mac));

    slac_fsm machine(ctx);
    machine.restart_fsm();
    if (!enter_matching_state(ctx, machine)) {
        return false;
    }

    EvMac ev_mac = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x07};
    auto run_id = fill_run_id(0x80);
    if (!perform_full_match_sequence(ctx, sent_messages, machine, ev_mac, run_id, SlacState::WaitForLink, 700)) {
        return false;
    }

    auto const baseline_match_cnf_count = count_cm_slac_match_cnf(sent_messages);
    auto const baseline_match_cnf_to_count = count_cm_slac_match_cnf_to(sent_messages, ev_mac);
    EvMac evse_mac_copy{};
    std::copy(std::begin(ctx.evse_mac), std::end(ctx.evse_mac), evse_mac_copy.begin());
    auto retry = create_cm_slac_match_req(ev_mac, run_id, evse_mac_copy);
    machine.message(retry);

    if (!assert_true(wait_for(std::chrono::milliseconds(120), machine,
                              [&baseline_match_cnf_count, &sent_messages]() {
                                  return count_cm_slac_match_cnf(sent_messages) > baseline_match_cnf_count;
                              }),
                     test_name, "same EV MAC retry did not resend CM_SLAC_MATCH.CNF")) {
        return false;
    }

    return assert_true(count_cm_slac_match_cnf(sent_messages) == baseline_match_cnf_count + 1, test_name,
                       "same EV MAC retry sent unexpected additional CM_SLAC_MATCH.CNF count") and
           assert_true(count_cm_slac_match_cnf_to(sent_messages, ev_mac) == baseline_match_cnf_to_count + 1, test_name,
                       "resend CM_SLAC_MATCH.CNF was not addressed to the cached EV MAC");
}

bool test_waitforlink_retry_from_different_src_does_not_resend_cnf() {
    const char* test_name = "test_waitforlink_retry_from_different_src_does_not_resend_cnf";
    ContextCallbacks callbacks{};
    std::vector<SentMessage> sent_messages;
    callbacks.send_raw_slac = [&sent_messages](messages::HomeplugMessage& hp_message) {
        sent_messages.push_back({sent_messages.size(), hp_message});
        return true;
    };
    std::size_t match_cnf_cb_count = 0;
    callbacks.signal_ev_mac_address_match_cnf = [&match_cnf_cb_count](const std::string&) { ++match_cnf_cb_count; };

    callbacks.now = test_clock.source();

    Context ctx(callbacks);
    configure_common(ctx);
    configure_wait_for_link(ctx);
    EvMac evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::copy(evse_mac.begin(), evse_mac.end(), std::begin(ctx.evse_mac));

    slac_fsm machine(ctx);
    machine.restart_fsm();
    if (!enter_matching_state(ctx, machine)) {
        return false;
    }

    EvMac ev_mac = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x08};
    auto run_id = fill_run_id(0x81);
    if (!perform_full_match_sequence(ctx, sent_messages, machine, ev_mac, run_id, SlacState::WaitForLink, 700)) {
        return false;
    }

    auto baseline_match_cnf_count = count_cm_slac_match_cnf(sent_messages);
    auto baseline_cb_count = match_cnf_cb_count;
    auto const bad_source = EvMac{0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x99};
    EvMac evse_mac_copy{};
    std::copy(std::begin(ctx.evse_mac), std::end(ctx.evse_mac), evse_mac_copy.begin());
    auto retry_msg = create_cm_slac_match_req_payload(ev_mac, run_id, evse_mac_copy);
    machine.message(wrap_cm_slac_match_req(bad_source, retry_msg));

    auto changed = wait_for(std::chrono::milliseconds(120), machine, [&baseline_match_cnf_count, &sent_messages]() {
        return count_cm_slac_match_cnf(sent_messages) > baseline_match_cnf_count;
    });
    return assert_true(not changed, test_name, "retry from different source MAC resent CM_SLAC_MATCH.CNF") and
           assert_true(match_cnf_cb_count == baseline_cb_count, test_name,
                       "invalid retry from different source triggered CM_SLAC match callback");
}

bool test_waitforlink_retry_with_different_run_id_does_not_resend_cnf() {
    const char* test_name = "test_waitforlink_retry_with_different_run_id_does_not_resend_cnf";
    ContextCallbacks callbacks{};
    std::vector<SentMessage> sent_messages;
    callbacks.send_raw_slac = [&sent_messages](messages::HomeplugMessage& hp_message) {
        sent_messages.push_back({sent_messages.size(), hp_message});
        return true;
    };

    callbacks.now = test_clock.source();

    Context ctx(callbacks);
    configure_common(ctx);
    configure_wait_for_link(ctx);
    EvMac evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::copy(evse_mac.begin(), evse_mac.end(), std::begin(ctx.evse_mac));

    slac_fsm machine(ctx);
    machine.restart_fsm();
    if (!enter_matching_state(ctx, machine)) {
        return false;
    }

    EvMac ev_mac = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x09};
    auto run_id = fill_run_id(0x82);
    if (!perform_full_match_sequence(ctx, sent_messages, machine, ev_mac, run_id, SlacState::WaitForLink, 700)) {
        return false;
    }

    auto baseline_match_cnf_count = count_cm_slac_match_cnf(sent_messages);
    auto retry_run_id = fill_run_id(0x83);
    auto retry_msg = create_cm_slac_match_req_payload(ev_mac, retry_run_id, EvMac{0x02, 0x00, 0x00, 0x00, 0x00, 0x01});
    machine.message(wrap_cm_slac_match_req(ev_mac, retry_msg));

    auto changed = wait_for(std::chrono::milliseconds(120), machine, [&baseline_match_cnf_count, &sent_messages]() {
        return count_cm_slac_match_cnf(sent_messages) > baseline_match_cnf_count;
    });
    return assert_true(not changed, test_name, "retry with different run_id resent CM_SLAC_MATCH.CNF");
}

bool test_waitforlink_retry_with_different_pev_mac_does_not_resend_cnf() {
    const char* test_name = "test_waitforlink_retry_with_different_pev_mac_does_not_resend_cnf";
    ContextCallbacks callbacks{};
    std::vector<SentMessage> sent_messages;
    callbacks.send_raw_slac = [&sent_messages](messages::HomeplugMessage& hp_message) {
        sent_messages.push_back({sent_messages.size(), hp_message});
        return true;
    };

    callbacks.now = test_clock.source();

    Context ctx(callbacks);
    configure_common(ctx);
    configure_wait_for_link(ctx);
    EvMac evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::copy(evse_mac.begin(), evse_mac.end(), std::begin(ctx.evse_mac));

    slac_fsm machine(ctx);
    machine.restart_fsm();
    if (!enter_matching_state(ctx, machine)) {
        return false;
    }

    EvMac ev_mac = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x0A};
    auto run_id = fill_run_id(0x84);
    if (!perform_full_match_sequence(ctx, sent_messages, machine, ev_mac, run_id, SlacState::WaitForLink, 700)) {
        return false;
    }

    auto baseline_match_cnf_count = count_cm_slac_match_cnf(sent_messages);
    auto retry_msg = create_cm_slac_match_req_payload(ev_mac, run_id, evse_mac);
    EvMac altered_pev_mac = {0xAA, 0xBB, 0xCC, 0xDD, 0x00, 0x00};
    std::copy(altered_pev_mac.begin(), altered_pev_mac.end(), retry_msg.pev_mac);
    machine.message(wrap_cm_slac_match_req(ev_mac, retry_msg));

    auto changed = wait_for(std::chrono::milliseconds(120), machine, [&baseline_match_cnf_count, &sent_messages]() {
        return count_cm_slac_match_cnf(sent_messages) > baseline_match_cnf_count;
    });
    return assert_true(not changed, test_name, "retry with different pev_mac resent CM_SLAC_MATCH.CNF");
}

bool test_waitforlink_retry_with_invalid_match_fields_does_not_resend_cnf() {
    const char* test_name = "test_waitforlink_retry_with_invalid_match_fields_does_not_resend_cnf";
    ContextCallbacks callbacks{};
    std::vector<SentMessage> sent_messages;
    callbacks.send_raw_slac = [&sent_messages](messages::HomeplugMessage& hp_message) {
        sent_messages.push_back({sent_messages.size(), hp_message});
        return true;
    };
    std::size_t match_cnf_cb_count = 0;
    callbacks.signal_ev_mac_address_match_cnf = [&match_cnf_cb_count](const std::string&) { ++match_cnf_cb_count; };

    callbacks.now = test_clock.source();

    Context ctx(callbacks);
    configure_common(ctx);
    configure_wait_for_link(ctx);
    EvMac evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::copy(evse_mac.begin(), evse_mac.end(), std::begin(ctx.evse_mac));

    slac_fsm machine(ctx);
    machine.restart_fsm();
    if (!enter_matching_state(ctx, machine)) {
        return false;
    }

    EvMac ev_mac = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x0C};
    auto run_id = fill_run_id(0x86);
    if (!perform_full_match_sequence(ctx, sent_messages, machine, ev_mac, run_id, SlacState::WaitForLink, 700)) {
        return false;
    }

    auto baseline_match_cnf_count = count_cm_slac_match_cnf(sent_messages);
    auto baseline_cb_count = match_cnf_cb_count;

    auto wrong_evse = create_cm_slac_match_req_payload(ev_mac, run_id, evse_mac);
    EvMac altered_evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x7F};
    std::copy(altered_evse_mac.begin(), altered_evse_mac.end(), wrong_evse.evse_mac);
    machine.message(wrap_cm_slac_match_req(ev_mac, wrong_evse));

    auto wrong_application = create_cm_slac_match_req_payload(ev_mac, run_id, evse_mac);
    wrong_application.application_type = defs::COMMON_APPLICATION_TYPE + 1;
    machine.message(wrap_cm_slac_match_req(ev_mac, wrong_application));

    auto wrong_security = create_cm_slac_match_req_payload(ev_mac, run_id, evse_mac);
    wrong_security.security_type = defs::COMMON_SECURITY_TYPE + 1;
    machine.message(wrap_cm_slac_match_req(ev_mac, wrong_security));

    auto wrong_mvf = create_cm_slac_match_req_payload(ev_mac, run_id, evse_mac);
    wrong_mvf.mvf_length = defs::CM_SLAC_MATCH_REQ_MVF_LENGTH + 1;
    machine.message(wrap_cm_slac_match_req(ev_mac, wrong_mvf));

    auto changed = wait_for(std::chrono::milliseconds(120), machine, [&baseline_match_cnf_count, &sent_messages]() {
        return count_cm_slac_match_cnf(sent_messages) > baseline_match_cnf_count;
    });
    return assert_true(not changed, test_name, "retry with invalid match fields resent CM_SLAC_MATCH.CNF") and
           assert_true(match_cnf_cb_count == baseline_cb_count, test_name,
                       "retry with invalid match fields triggered CM_SLAC match callback");
}

bool test_waitforlink_retry_after_reset_does_not_emit_cached_match_cnf() {
    const char* test_name = "test_waitforlink_retry_after_reset_does_not_emit_cached_match_cnf";
    ContextCallbacks callbacks{};
    std::vector<SentMessage> sent_messages;
    callbacks.send_raw_slac = [&sent_messages](messages::HomeplugMessage& hp_message) {
        sent_messages.push_back({sent_messages.size(), hp_message});
        return true;
    };

    callbacks.now = test_clock.source();

    Context ctx(callbacks);
    configure_common(ctx);
    configure_wait_for_link(ctx);
    EvMac evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::copy(evse_mac.begin(), evse_mac.end(), std::begin(ctx.evse_mac));

    slac_fsm machine(ctx);
    machine.restart_fsm();
    if (!enter_matching_state(ctx, machine)) {
        return false;
    }

    EvMac ev_mac = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x0B};
    auto run_id = fill_run_id(0x85);
    if (!perform_full_match_sequence(ctx, sent_messages, machine, ev_mac, run_id, SlacState::WaitForLink, 700)) {
        return false;
    }
    auto const baseline_match_cnf_count = count_cm_slac_match_cnf(sent_messages);

    machine.reset();
    if (!wait_for_match_state(ctx, SlacState::Reset, machine, 100)) {
        return assert_true(false, test_name, "did not enter Reset on reset() from WaitForLink");
    }
    if (!assert_true(not ctx.match_confirm_cache.valid, test_name, "Reset retained cached CM_SLAC_MATCH.CNF")) {
        return false;
    }
    machine.message(create_cm_set_key_cnf(defs::CM_SET_KEY_CNF_RESULT_MODEM_COMPAT_SUCCESS));
    if (!wait_for_match_state(ctx, SlacState::Idle, machine, 120)) {
        return assert_true(false, test_name, "did not return to Idle after CM_SET_KEY.CNF");
    }
    if (!assert_true(not ctx.match_confirm_cache.valid, test_name, "Idle retained cached CM_SLAC_MATCH.CNF")) {
        return false;
    }

    auto retry = create_cm_slac_match_req(ev_mac, run_id, EvMac{0x02, 0x00, 0x00, 0x00, 0x00, 0x01});
    machine.message(retry);
    auto changed = wait_for(std::chrono::milliseconds(120), machine, [&baseline_match_cnf_count, &sent_messages]() {
        return count_cm_slac_match_cnf(sent_messages) > baseline_match_cnf_count;
    });
    return assert_true(not changed, test_name, "retry after reset emitted stale cached CM_SLAC_MATCH.CNF");
}

bool test_short_cm_slac_match_req_does_not_emit_match_cnf() {
    const char* test_name = "test_short_cm_slac_match_req_does_not_emit_match_cnf";
    ContextCallbacks callbacks{};
    std::vector<SentMessage> sent_messages;
    callbacks.send_raw_slac = [&sent_messages](messages::HomeplugMessage& hp_message) {
        sent_messages.push_back({sent_messages.size(), hp_message});
        return true;
    };

    callbacks.now = test_clock.source();

    Context ctx(callbacks);
    configure_common(ctx);
    configure_wait_for_link(ctx);
    EvMac evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::copy(evse_mac.begin(), evse_mac.end(), std::begin(ctx.evse_mac));

    slac_fsm machine(ctx);
    machine.restart_fsm();
    if (!enter_matching_state(ctx, machine)) {
        return false;
    }

    EvMac ev_mac = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x07};
    auto run_id = fill_run_id(0x73);
    EvMac evse_mac_copy{};
    std::copy(std::begin(ctx.evse_mac), std::end(ctx.evse_mac), evse_mac_copy.begin());
    if (!perform_full_match_sequence(ctx, sent_messages, machine, ev_mac, run_id, SlacState::WaitForLink, 700)) {
        return false;
    }
    if (!assert_true(ctx.status.match_state == SlacState::WaitForLink, test_name, "did not enter WaitForLink state")) {
        return false;
    }

    auto baseline_match_cnf_count = count_cm_slac_match_cnf(sent_messages);
    auto const short_cm_slac_match_req = create_short_cm_slac_match_req(ev_mac, run_id, evse_mac_copy);
    if (!assert_true(short_cm_slac_match_req.frame_size() == messages::HOMEPLUG_PAYLOAD_OFFSET, test_name,
                     "short CM_SLAC_MATCH.REQ length is not header-only")) {
        return false;
    }
    if (!assert_true(not short_cm_slac_match_req.has_payload<std::uint8_t>(), test_name,
                     "short CM_SLAC_MATCH.REQ exposes HomePlug payload bytes")) {
        return false;
    }
    machine.message(short_cm_slac_match_req);
    auto changed =
        wait_for(std::chrono::milliseconds(120), machine, [&ctx, &sent_messages, baseline_match_cnf_count]() {
            return ctx.status.match_state != SlacState::WaitForLink ||
                   count_cm_slac_match_cnf(sent_messages) > baseline_match_cnf_count;
        });
    return assert_true(not changed, test_name, "short CM_SLAC_MATCH.REQ emitted CM_SLAC_MATCH.CNF or changed state");
}

bool test_short_link_status_cnf_does_not_leave_matched_or_failed() {
    const char* test_name = "test_short_link_status_cnf_does_not_leave_matched_or_failed";
    ContextCallbacks callbacks{};
    std::vector<SentMessage> sent_messages;
    callbacks.send_raw_slac = [&sent_messages](messages::HomeplugMessage& hp_message) {
        sent_messages.push_back({sent_messages.size(), hp_message});
        return true;
    };

    callbacks.now = test_clock.source();

    Context ctx(callbacks);
    configure_common(ctx);
    ctx.modem_vendor = defs::ModemVendor::Lumissil;
    ctx.slac_config.link_status.do_detect = true;
    ctx.slac_config.link_status.retry = 20ms;
    ctx.slac_config.link_status.poll_in_matched_state = 120ms;
    ctx.slac_config.link_status.timeout = 350ms;
    EvMac evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::copy(evse_mac.begin(), evse_mac.end(), std::begin(ctx.evse_mac));

    slac_fsm machine(ctx);
    machine.restart_fsm();
    if (!enter_matching_state(ctx, machine)) {
        return false;
    }

    EvMac ev_mac = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x08};
    auto run_id = fill_run_id(0x74);
    if (!perform_full_match_sequence(ctx, sent_messages, machine, ev_mac, run_id, SlacState::WaitForLink, 700)) {
        return false;
    }

    EvMac modem_source = {0x00, 0x00, 0x00, 0x00, 0x00, 0x02};
    machine.message(create_lumissil_link_status_cnf(modem_source, defs::D_LINK_STATUS_LINKED));
    if (!wait_for_match_state(ctx, SlacState::Matched, machine, 200)) {
        return assert_true(false, test_name, "did not transition to Matched on positive link-status CNF");
    }
    if (!assert_true(not ctx.match_confirm_cache.valid, test_name, "Matched retained cached CM_SLAC_MATCH.CNF")) {
        return false;
    }

    auto const short_link_status_cnf = create_short_lumissil_link_status_cnf(modem_source, 0x00);
    if (!assert_true(short_link_status_cnf.frame_size() < defs::MME_MIN_LENGTH, test_name,
                     "short link-status CNF is not below minimum expected-frame length")) {
        return false;
    }
    if (!assert_true(not short_link_status_cnf.has_payload<std::uint8_t>(), test_name,
                     "short link-status CNF exposes HomePlug payload bytes")) {
        return false;
    }
    machine.message(short_link_status_cnf);
    auto changed_state = wait_for(std::chrono::milliseconds(120), machine,
                                  [&ctx]() { return ctx.status.match_state != SlacState::Matched; });
    if (!assert_true(not changed_state, test_name, "short link-status CNF changed matched state")) {
        return false;
    }

    // A full-length negative link-status CNF is a connection loss: the SECC must leave the AVLN, i.e.
    // go to Reset (re-key with a fresh NMK), not linger in Matched (ISO 15118-5 PLCLinkStatus_005).
    machine.message(create_lumissil_link_status_cnf(modem_source, 0x00));
    auto left_matched = wait_for(std::chrono::milliseconds(200), machine, [&ctx]() {
        return ctx.status.match_state == SlacState::Reset || ctx.status.match_state == SlacState::Idle;
    });
    if (!assert_true(left_matched, test_name, "did not transition to Reset on negative full-length link-status CNF")) {
        return false;
    }

    return true;
}

bool test_reset_instead_of_fail_waits_for_new_parm_request() {
    const char* test_name = "test_reset_instead_of_fail_waits_for_new_parm_request";
    ContextCallbacks callbacks{};
    std::vector<SentMessage> sent_messages;
    callbacks.send_raw_slac = [&sent_messages](messages::HomeplugMessage& hp_message) {
        sent_messages.push_back({sent_messages.size(), hp_message});
        return true;
    };

    callbacks.now = test_clock.source();

    Context ctx(callbacks);
    configure_common(ctx);
    ctx.slac_config.reset_instead_of_fail = true;
    fill_session_nmk(ctx, 0x33);

    EvMac evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::copy(evse_mac.begin(), evse_mac.end(), std::begin(ctx.evse_mac));

    slac_fsm machine(ctx);
    machine.restart_fsm();
    if (!enter_matching_state(ctx, machine)) {
        return false;
    }

    EvMac ev_mac = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x03};
    auto run_id = fill_run_id(0x73);

    const auto initial_parm_count = count_slac_parm_cnf(sent_messages);
    machine.message(create_cm_slac_parm_req(ev_mac, run_id));
    if (!wait_for_parm_cnf_count(sent_messages, initial_parm_count + 1, machine, 150)) {
        return assert_true(false, test_name, "did not emit CM_SLAC_PARM.CNF for first request");
    }
    const auto first_failure_reset = wait_for(std::chrono::milliseconds(1700), machine, [&ctx]() {
        return ctx.status.match_state == SlacState::Matching && ctx.status.session_count == 0;
    });
    if (!first_failure_reset) {
        return assert_true(false, test_name,
                           "first matching failure did not reset and return to Matching without failing");
    }
    // The EV retries: the matching process is still running for the consumer.
    if (!assert_true(ctx.status.d3_state == D3State::Matching, test_name,
                     "the matching reset dropped the published state to UNMATCHED before the EV's retry")) {
        return false;
    }

    machine.message(create_cm_slac_parm_req(ev_mac, run_id));
    if (!wait_for_parm_cnf_count(sent_messages, initial_parm_count + 2, machine, 200)) {
        return assert_true(false, test_name, "did not emit CM_SLAC_PARM.CNF for second request");
    }
    if (!assert_true(ctx.status.match_state == SlacState::Matching, test_name,
                     "reset_instead_of_fail should keep Matching on first failure")) {
        return false;
    }
    if (!assert_true(ctx.status.session_count == 1, test_name,
                     "second parm request did not start a new matching session")) {
        return false;
    }
    if (!wait_for_match_state(ctx, SlacState::Failed, machine, 1900)) {
        return assert_true(false, test_name, "second matching failure did not transition to Failed");
    }

    return true;
}

bool test_cm_validate_bcb_toggle_detection() {
    const char* test_name = "test_cm_validate_bcb_toggle_detection";
    ContextCallbacks callbacks{};
    std::vector<SentMessage> sent_messages;
    callbacks.send_raw_slac = [&sent_messages](messages::HomeplugMessage& hp_message) {
        sent_messages.push_back({sent_messages.size(), hp_message});
        return true;
    };

    callbacks.now = test_clock.source();

    Context ctx(callbacks);
    configure_common(ctx);

    EvMac evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::copy(evse_mac.begin(), evse_mac.end(), std::begin(ctx.evse_mac));

    slac_fsm machine(ctx);
    machine.restart_fsm();
    if (!enter_matching_state(ctx, machine)) {
        return false;
    }

    EvMac ev_mac = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x04};
    if (!reach_wait_slac_match(sent_messages, machine, ev_mac, fill_run_id(0x90), test_name)) {
        return false;
    }

    // Some B/C transitions may already have happened before validation starts; the handler must count
    // only the toggles that occur between the two exchanges (relative to the first-exchange baseline).
    ctx.bc_transition_count.store(7);

    // --- First exchange: EVSE arms counting and answers READY, toggle_num 0 ------------------------
    auto expected_cnf_count = count_cm_validate_cnf(sent_messages) + 1;
    machine.message(create_cm_validate_req(ev_mac));
    if (!wait_for(std::chrono::milliseconds(200), machine, [&sent_messages, expected_cnf_count]() {
            return count_cm_validate_cnf(sent_messages) == expected_cnf_count;
        })) {
        return assert_true(false, test_name, "did not emit first CM_VALIDATE.CNF");
    }
    messages::cm_validate_cnf first_cnf{};
    if (!get_last_cm_validate_cnf(sent_messages, first_cnf)) {
        return assert_true(false, test_name, "could not parse first CM_VALIDATE.CNF");
    }
    if (!assert_true(first_cnf.result == defs::CM_VALIDATE_REQ_RESULT_READY, test_name,
                     "first CM_VALIDATE.CNF is not READY") or
        !assert_true(first_cnf.toggle_num == 0, test_name, "first CM_VALIDATE.CNF toggle_num is not 0")) {
        return false;
    }

    // --- EV toggles its CP (B->C->B ...): EvseManager counts one B->C edge per toggle and pushes the
    //     growing count in. Simulate three BCB toggles = 3 counted edges on top of the baseline of 7. --
    ctx.bc_transition_count.store(7 + 3);

    // --- Second exchange (step 2): a REQ with a non-zero pilotTimer opens the toggle-observation
    //     window (pilotTimer 1 = 200 ms). The EVSE does not answer until the window elapses, then
    //     reports the number of BCB toggles = 3 counted B->C edges, result SUCCESS. -----------------
    expected_cnf_count = count_cm_validate_cnf(sent_messages) + 1;
    machine.message(create_cm_validate_req(ev_mac, /*pilot_timer=*/1));
    if (!wait_for(std::chrono::milliseconds(600), machine, [&sent_messages, expected_cnf_count]() {
            return count_cm_validate_cnf(sent_messages) == expected_cnf_count;
        })) {
        return assert_true(false, test_name, "did not emit second CM_VALIDATE.CNF");
    }
    messages::cm_validate_cnf second_cnf{};
    if (!get_last_cm_validate_cnf(sent_messages, second_cnf)) {
        return assert_true(false, test_name, "could not parse second CM_VALIDATE.CNF");
    }
    return assert_true(second_cnf.signal_type == defs::CM_VALIDATE_REQ_SIGNAL_TYPE, test_name,
                       "second CM_VALIDATE.CNF has unexpected signal_type") and
           assert_true(second_cnf.toggle_num == 3, test_name,
                       "second CM_VALIDATE.CNF toggle_num does not match the detected BCB toggles "
                       "(3 counted B->C edges = 3 toggles)") and
           assert_true(second_cnf.result == defs::CM_VALIDATE_REQ_RESULT_SUCCESS, test_name,
                       "second CM_VALIDATE.CNF result is not SUCCESS");
}

bool test_no_cm_slac_parm_timeout_resets_then_fails() {
    const char* test_name = "test_no_cm_slac_parm_timeout_resets_then_fails";
    ContextCallbacks callbacks{};
    std::vector<SentMessage> sent_messages;
    callbacks.send_raw_slac = [&sent_messages](messages::HomeplugMessage& hp_message) {
        sent_messages.push_back({sent_messages.size(), hp_message});
        return true;
    };

    callbacks.now = test_clock.source();

    Context ctx(callbacks);
    configure_common(ctx);
    ctx.slac_config.reset_instead_of_fail = true;
    ctx.slac_config.slac_init_timeout = 120ms;

    EvMac evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::copy(evse_mac.begin(), evse_mac.end(), std::begin(ctx.evse_mac));

    slac_fsm machine(ctx);
    machine.restart_fsm();
    if (!enter_matching_state(ctx, machine)) {
        return false;
    }

    auto const timeout = ctx.slac_config.slac_init_timeout;
    auto const first_timeout_deadline = test_clock.now() + timeout + 30ms;
    while (test_clock.now() < first_timeout_deadline) {
        machine.update();
        if (ctx.status.match_state == SlacState::Failed) {
            return assert_true(false, test_name, "state transitioned to Failed before first matching timeout reset");
        }
        test_clock.advance_ms(1);
    }
    if (!assert_true(ctx.status.match_state == SlacState::Matching, test_name,
                     "first matching timeout did not remain in Matching after reset")) {
        return false;
    }
    if (!assert_true(ctx.status.session_count == 0, test_name, "session_count should remain zero after reset")) {
        return false;
    }
    if (!wait_for_match_state(ctx, SlacState::Failed, machine, static_cast<int>((timeout * 2 + 60ms).count()))) {
        return assert_true(false, test_name, "second matching timeout did not transition to Failed");
    }

    return true;
}

bool test_no_cm_slac_parm_timeout_fails_when_reset_disabled() {
    const char* test_name = "test_no_cm_slac_parm_timeout_fails_when_reset_disabled";
    ContextCallbacks callbacks{};
    std::vector<SentMessage> sent_messages;
    callbacks.send_raw_slac = [&sent_messages](messages::HomeplugMessage& hp_message) {
        sent_messages.push_back({sent_messages.size(), hp_message});
        return true;
    };

    callbacks.now = test_clock.source();

    Context ctx(callbacks);
    configure_common(ctx);
    ctx.slac_config.reset_instead_of_fail = false;
    ctx.slac_config.slac_init_timeout = 80ms;

    EvMac evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::copy(evse_mac.begin(), evse_mac.end(), std::begin(ctx.evse_mac));

    slac_fsm machine(ctx);
    machine.restart_fsm();
    if (!enter_matching_state(ctx, machine)) {
        return false;
    }

    if (!wait_for_match_state(ctx, SlacState::Failed, machine, 200)) {
        return assert_true(false, test_name, "matching timeout did not transition to Failed when reset disabled");
    }

    return true;
}

bool test_matched_link_status_rejects_only_negative_cnf() {
    const char* test_name = "test_matched_link_status_rejects_only_negative_cnf";
    ContextCallbacks callbacks{};
    std::vector<SentMessage> sent_messages;
    callbacks.send_raw_slac = [&sent_messages](messages::HomeplugMessage& hp_message) {
        sent_messages.push_back({sent_messages.size(), hp_message});
        return true;
    };

    callbacks.now = test_clock.source();

    Context ctx(callbacks);
    configure_common(ctx);
    ctx.slac_config.link_status.do_detect = true;
    ctx.slac_config.link_status.retry = 20ms;
    ctx.slac_config.link_status.poll_in_matched_state = 120ms;
    ctx.slac_config.link_status.timeout = 300ms;
    ctx.modem_vendor = defs::ModemVendor::Lumissil;

    EvMac evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::copy(evse_mac.begin(), evse_mac.end(), std::begin(ctx.evse_mac));

    slac_fsm machine(ctx);
    machine.restart_fsm();
    if (!enter_matching_state(ctx, machine)) {
        return false;
    }

    EvMac ev_mac = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x05};
    auto run_id = fill_run_id(0x74);
    if (!perform_full_match_sequence(ctx, sent_messages, machine, ev_mac, run_id, SlacState::WaitForLink, 700)) {
        return false;
    }

    EvMac modem_source = {0x00, 0x00, 0x00, 0x00, 0x00, 0x02};
    machine.message(create_lumissil_link_status_cnf(modem_source, defs::D_LINK_STATUS_LINKED));
    if (!wait_for_match_state(ctx, SlacState::Matched, machine, 200)) {
        return assert_true(false, test_name, "did not transition to Matched on positive link-status CNF");
    }

    machine.message(create_lumissil_link_status_cnf(modem_source, defs::D_LINK_STATUS_LINKED));
    if (!assert_true(not wait_for(std::chrono::milliseconds(60), machine,
                                  [&ctx]() { return ctx.status.match_state != SlacState::Matched; }),
                     test_name, "positive link-status CNF changed state")) {
        return false;
    }

    machine.message(create_cm_validate_req(ev_mac));
    if (!assert_true(not wait_for(std::chrono::milliseconds(60), machine,
                                  [&ctx]() { return ctx.status.match_state != SlacState::Matched; }),
                     test_name, "unrelated message changed state in Matched")) {
        return false;
    }

    // Lumissil keeps its D_LINK_STATUS: the station list is neither asked for nor used.
    machine.message(create_cm_nw_stats_cnf(modem_source, 0));
    if (!assert_true(not wait_for(std::chrono::milliseconds(60), machine,
                                  [&ctx]() { return ctx.status.match_state != SlacState::Matched; }),
                     test_name, "an empty CM_NW_STATS.CNF changed state on a Lumissil modem")) {
        return false;
    }
    if (!assert_true(count_cm_nw_stats_req(sent_messages) == 0, test_name,
                     "a Lumissil modem was asked for CM_NW_STATS")) {
        return false;
    }

    // Connection loss while matched: leave the AVLN via Reset (fresh NMK re-key), not Failed
    // (ISO 15118-5 PLCLinkStatus_005; commit "leave AVLN on matched-state connection loss").
    machine.message(create_lumissil_link_status_cnf(modem_source, 0x00));
    auto left_matched = wait_for(std::chrono::milliseconds(200), machine, [&ctx]() {
        return ctx.status.match_state == SlacState::Reset || ctx.status.match_state == SlacState::Idle;
    });
    if (!assert_true(left_matched, test_name, "did not transition to Reset on negative link-status CNF")) {
        return false;
    }

    return assert_true(not ctx.match_confirm_cache.valid, test_name, "Reset retained cached CM_SLAC_MATCH.CNF");
}

bool test_matched_qualcomm_link_status_rejects_only_negative_cnf() {
    const char* test_name = "test_matched_qualcomm_link_status_rejects_only_negative_cnf";
    ContextCallbacks callbacks{};
    std::vector<SentMessage> sent_messages;
    callbacks.send_raw_slac = [&sent_messages](messages::HomeplugMessage& hp_message) {
        sent_messages.push_back({sent_messages.size(), hp_message});
        return true;
    };

    callbacks.now = test_clock.source();

    Context ctx(callbacks);
    configure_common(ctx);
    ctx.slac_config.link_status.do_detect = true;
    ctx.slac_config.link_status.retry = 20ms;
    ctx.slac_config.link_status.poll_in_matched_state = 120ms;
    ctx.slac_config.link_status.timeout = 300ms;
    ctx.modem_vendor = defs::ModemVendor::Qualcomm;

    EvMac evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::copy(evse_mac.begin(), evse_mac.end(), std::begin(ctx.evse_mac));

    slac_fsm machine(ctx);
    machine.restart_fsm();
    if (!enter_matching_state(ctx, machine)) {
        return false;
    }

    EvMac ev_mac = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x06};
    auto run_id = fill_run_id(0x75);
    if (!perform_full_match_sequence(ctx, sent_messages, machine, ev_mac, run_id, SlacState::WaitForLink, 700)) {
        return false;
    }

    EvMac modem_source = {0x00, 0xB0, 0x52, 0x00, 0x00, 0x02};
    machine.message(create_cm_nw_stats_cnf(modem_source, 1));
    if (!wait_for_match_state(ctx, SlacState::Matched, machine, 200)) {
        return assert_true(false, test_name, "did not transition to Matched on positive link-status CNF");
    }

    machine.message(create_cm_validate_req(ev_mac));
    if (!assert_true(not wait_for(std::chrono::milliseconds(60), machine,
                                  [&ctx]() { return ctx.status.match_state != SlacState::Matched; }),
                     test_name, "unrelated message changed state in Matched")) {
        return false;
    }

    // Connection loss while matched: leave the AVLN via Reset (fresh NMK re-key), not Failed
    // (ISO 15118-5 PLCLinkStatus_005; commit "leave AVLN on matched-state connection loss").
    machine.message(create_cm_nw_stats_cnf(modem_source, 0));
    auto left_matched = wait_for(std::chrono::milliseconds(200), machine, [&ctx]() {
        return ctx.status.match_state == SlacState::Reset || ctx.status.match_state == SlacState::Idle;
    });
    if (!assert_true(left_matched, test_name, "did not transition to Reset on negative link-status CNF")) {
        return false;
    }

    return true;
}

bool test_qualcomm_link_follows_the_station_list() {
    const char* test_name = "test_qualcomm_link_follows_the_station_list";
    ContextCallbacks callbacks{};
    std::vector<SentMessage> sent_messages;
    callbacks.send_raw_slac = [&sent_messages](messages::HomeplugMessage& hp_message) {
        sent_messages.push_back({sent_messages.size(), hp_message});
        return true;
    };

    callbacks.now = test_clock.source();

    Context ctx(callbacks);
    configure_common(ctx);
    ctx.slac_config.link_status.do_detect = true;
    ctx.slac_config.link_status.retry = 20ms;
    ctx.slac_config.link_status.poll_in_matched_state = 120ms;
    ctx.slac_config.link_status.timeout = 300ms;
    ctx.modem_vendor = defs::ModemVendor::Qualcomm;

    EvMac evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::copy(evse_mac.begin(), evse_mac.end(), std::begin(ctx.evse_mac));

    slac_fsm machine(ctx);
    machine.restart_fsm();
    if (!enter_matching_state(ctx, machine)) {
        return false;
    }

    EvMac ev_mac = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x07};
    auto run_id = fill_run_id(0x76);
    if (!perform_full_match_sequence(ctx, sent_messages, machine, ev_mac, run_id, SlacState::WaitForLink, 700)) {
        return false;
    }

    auto const nw_stats_requests = std::count_if(sent_messages.begin(), sent_messages.end(), [](auto const& entry) {
        return is_cm_nw_stats_req(entry.hp_message);
    });
    if (!assert_true(nw_stats_requests > 0, test_name, "WaitForLink sent no CM_NW_STATS.REQ")) {
        return false;
    }
    if (!assert_true(count_qualcomm_link_status_req(sent_messages) == 0, test_name,
                     "WaitForLink polled the vendor LINK_STATUS")) {
        return false;
    }

    // The modem's own link flag and an empty station list do not count as a link.
    EvMac modem_source = {0x00, 0xB0, 0x52, 0x00, 0x00, 0x02};
    machine.message(create_qualcomm_link_status_cnf(modem_source, defs::D_LINK_STATUS_LINKED));
    machine.message(create_cm_nw_stats_cnf(modem_source, 0));
    if (!assert_true(not wait_for(std::chrono::milliseconds(60), machine,
                                  [&ctx]() { return ctx.status.match_state == SlacState::Matched; }),
                     test_name, "reached Matched without another station in the AVLN")) {
        return false;
    }

    machine.message(create_cm_nw_stats_cnf(modem_source, 1));
    if (!wait_for_match_state(ctx, SlacState::Matched, machine, 200)) {
        return assert_true(false, test_name, "did not transition to Matched once the EV's station was listed");
    }

    // The EV's station left the AVLN ([V2G3-M07-03]): leave through Reset, which re-keys the modem.
    machine.message(create_cm_nw_stats_cnf(modem_source, 0));
    auto left_matched = wait_for(std::chrono::milliseconds(200), machine, [&ctx]() {
        return ctx.status.match_state == SlacState::Reset || ctx.status.match_state == SlacState::Idle;
    });
    return assert_true(left_matched, test_name, "did not leave Matched when the station list became empty");
}

bool test_qualcomm_wait_for_link_times_out_without_the_ev() {
    const char* test_name = "test_qualcomm_wait_for_link_times_out_without_the_ev";
    ContextCallbacks callbacks{};
    std::vector<SentMessage> sent_messages;
    callbacks.send_raw_slac = [&sent_messages](messages::HomeplugMessage& hp_message) {
        sent_messages.push_back({sent_messages.size(), hp_message});
        return true;
    };

    callbacks.now = test_clock.source();

    Context ctx(callbacks);
    configure_common(ctx);
    ctx.slac_config.link_status.do_detect = true;
    ctx.slac_config.link_status.retry = 20ms;
    ctx.slac_config.link_status.timeout = 150ms;
    ctx.modem_vendor = defs::ModemVendor::Qualcomm;

    EvMac evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::copy(evse_mac.begin(), evse_mac.end(), std::begin(ctx.evse_mac));

    slac_fsm machine(ctx);
    machine.restart_fsm();
    if (!enter_matching_state(ctx, machine)) {
        return false;
    }

    EvMac ev_mac = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x08};
    auto run_id = fill_run_id(0x77);
    if (!perform_full_match_sequence(ctx, sent_messages, machine, ev_mac, run_id, SlacState::WaitForLink, 700)) {
        return false;
    }

    // CM_SLAC_MATCH.CNF never reached the EV: the modem keeps its link flag but lists no station.
    // TT_match_join ([V2G3-A09-104]) ends the matching process as FAILED.
    EvMac modem_source = {0x00, 0xB0, 0x52, 0x00, 0x00, 0x02};
    machine.message(create_qualcomm_link_status_cnf(modem_source, defs::D_LINK_STATUS_LINKED));
    machine.message(create_cm_nw_stats_cnf(modem_source, 0));
    if (!wait_for_match_state(ctx, SlacState::Failed, machine, 300)) {
        return assert_true(false, test_name, "WaitForLink did not fail after link_status.timeout without a peer");
    }
    return true;
}

bool test_matched_link_status_neg_debounce_tolerates_transient_flaps() {
    const char* test_name = "test_matched_link_status_neg_debounce_tolerates_transient_flaps";
    ContextCallbacks callbacks{};
    std::vector<SentMessage> sent_messages;
    callbacks.send_raw_slac = [&sent_messages](messages::HomeplugMessage& hp_message) {
        sent_messages.push_back({sent_messages.size(), hp_message});
        return true;
    };

    callbacks.now = test_clock.source();

    Context ctx(callbacks);
    configure_common(ctx);
    ctx.slac_config.link_status.do_detect = true;
    ctx.slac_config.link_status.retry = 20ms;
    ctx.slac_config.link_status.poll_in_matched_state = 120ms;
    ctx.slac_config.link_status.timeout = 300ms;
    ctx.slac_config.link_status.debounce_count = 3;
    ctx.modem_vendor = defs::ModemVendor::Qualcomm;

    EvMac evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::copy(evse_mac.begin(), evse_mac.end(), std::begin(ctx.evse_mac));

    slac_fsm machine(ctx);
    machine.restart_fsm();
    if (!enter_matching_state(ctx, machine)) {
        return false;
    }

    EvMac ev_mac = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x09};
    auto run_id = fill_run_id(0x76);
    if (!perform_full_match_sequence(ctx, sent_messages, machine, ev_mac, run_id, SlacState::WaitForLink, 700)) {
        return false;
    }

    EvMac modem_source = {0x00, 0xB0, 0x52, 0x00, 0x00, 0x02};
    machine.message(create_cm_nw_stats_cnf(modem_source, 1));
    if (!wait_for_match_state(ctx, SlacState::Matched, machine, 200)) {
        return assert_true(false, test_name, "did not transition to Matched on positive link-status CNF");
    }

    auto const stays_matched = [&ctx, &machine]() {
        return not wait_for(std::chrono::milliseconds(60), machine,
                            [&ctx]() { return ctx.status.match_state != SlacState::Matched; });
    };

    machine.message(create_cm_nw_stats_cnf(modem_source, 0));
    if (!assert_true(stays_matched(), test_name, "1st negative link-status CNF left Matched despite debounce")) {
        return false;
    }
    machine.message(create_cm_nw_stats_cnf(modem_source, 0));
    if (!assert_true(stays_matched(), test_name, "2nd negative link-status CNF left Matched despite debounce")) {
        return false;
    }

    machine.message(create_cm_nw_stats_cnf(modem_source, 1));
    if (!assert_true(stays_matched(), test_name, "positive link-status CNF changed matched state")) {
        return false;
    }
    machine.message(create_cm_nw_stats_cnf(modem_source, 0));
    if (!assert_true(stays_matched(), test_name,
                     "1st negative after recovery left Matched (positive CNF did not reset the count)")) {
        return false;
    }
    machine.message(create_cm_nw_stats_cnf(modem_source, 0));
    if (!assert_true(stays_matched(), test_name,
                     "2nd negative after recovery left Matched (positive CNF did not reset the count)")) {
        return false;
    }

    machine.message(create_cm_nw_stats_cnf(modem_source, 0));
    auto left_matched = wait_for(std::chrono::milliseconds(200), machine, [&ctx]() {
        return ctx.status.match_state == SlacState::Reset || ctx.status.match_state == SlacState::Idle;
    });
    return assert_true(left_matched, test_name,
                       "did not transition to Reset on the 3rd consecutive negative link-status CNF");
}

// TC_SECC_CMN_VTB_PLCLinkStatus_003: once CM_SLAC_MATCH.CNF is out, a fresh CM_SLAC_PARM.REQ must
// get no CNF and must not restart the completed session. Matching ends within the event that
// delivered CM_SLAC_MATCH.REQ, so no later PARM.REQ can reach the Listen region.
bool test_parm_req_after_match_cnf_gets_no_cnf() {
    const char* test_name = "test_parm_req_after_match_cnf_gets_no_cnf";
    ContextCallbacks callbacks{};
    std::vector<SentMessage> sent_messages;
    callbacks.send_raw_slac = [&sent_messages](messages::HomeplugMessage& hp_message) {
        sent_messages.push_back({sent_messages.size(), hp_message});
        return true;
    };

    callbacks.now = test_clock.source();

    Context ctx(callbacks);
    configure_common(ctx);

    EvMac evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::copy(evse_mac.begin(), evse_mac.end(), std::begin(ctx.evse_mac));

    slac_fsm machine(ctx);
    machine.restart_fsm();
    if (!enter_matching_state(ctx, machine)) {
        return false;
    }

    EvMac ev_mac = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x0B};
    auto run_id = fill_run_id(0x78);

    const auto initial_parm_count = count_slac_parm_cnf(sent_messages);
    const auto initial_atten_count = count_cm_atten_char_ind(sent_messages);
    machine.message(create_cm_slac_parm_req(ev_mac, run_id));
    if (!wait_for_parm_cnf_count(sent_messages, initial_parm_count + 1, machine, 700)) {
        return assert_true(false, test_name, "did not emit CM_SLAC_PARM.CNF");
    }
    machine.message(create_cm_start_atten_char_ind(ev_mac, run_id));
    for (std::size_t i = 0; i < defs::CM_SLAC_PARM_CNF_NUM_SOUNDS; ++i) {
        machine.message(create_cm_atten_profile_ind(ev_mac, static_cast<uint8_t>(0xA0 + i)));
    }
    if (!wait_for_atten_char_ind_count(sent_messages, initial_atten_count + 1, machine, 700)) {
        return assert_true(false, test_name, "did not emit CM_ATTEN_CHAR.IND");
    }
    machine.message(create_cm_atten_char_rsp(ev_mac, run_id));
    machine.message(create_cm_slac_match_req(ev_mac, run_id, evse_mac));

    if (!assert_true(ctx.status.match_state != SlacState::Matching, test_name,
                     "expected the FSM to leave Matching within the CM_SLAC_MATCH.REQ event")) {
        return false;
    }
    const auto parm_cnf_after_match = count_slac_parm_cnf(sent_messages);

    machine.message(create_cm_slac_parm_req(ev_mac, fill_run_id(0x79)));
    if (!assert_true(count_slac_parm_cnf(sent_messages) == parm_cnf_after_match, test_name,
                     "CM_SLAC_PARM.REQ with a new run_id after match completion was answered")) {
        return false;
    }
    machine.message(create_cm_slac_parm_req(ev_mac, run_id));
    if (!assert_true(count_slac_parm_cnf(sent_messages) == parm_cnf_after_match, test_name,
                     "CM_SLAC_PARM.REQ with the matched run_id after match completion was answered")) {
        return false;
    }

    // The ignored requests must not have unwound the completed match.
    if (!wait_for_match_state(ctx, SlacState::Matched, machine, 700)) {
        return assert_true(false, test_name, "did not reach Matched after ignored CM_SLAC_PARM.REQs");
    }

    machine.message(create_cm_slac_parm_req(ev_mac, fill_run_id(0x7A)));
    if (!assert_parm_cnf_count_stays_at(parm_cnf_after_match, sent_messages, machine, 100)) {
        return assert_true(false, test_name, "CM_SLAC_PARM.REQ in Matched state was answered");
    }

    return true;
}

// The matched-state LINK_STATUS poll cadence must follow link_status.poll_in_matched_state_ms:
// detection of a connection loss is bounded by debounce_count * poll interval, and the SECC must
// leave the AVLN within TP_match_leave (1 s) of the loss (TC_SECC_CMN_VTB_PLCLinkStatus_005) — a
// 1 s cadence races the requirement, which is why the default is 200 ms.
bool test_matched_link_status_poll_interval_is_configurable() {
    const char* test_name = "test_matched_link_status_poll_interval_is_configurable";
    ContextCallbacks callbacks{};
    std::vector<SentMessage> sent_messages;
    callbacks.send_raw_slac = [&sent_messages](messages::HomeplugMessage& hp_message) {
        sent_messages.push_back({sent_messages.size(), hp_message});
        return true;
    };

    callbacks.now = test_clock.source();

    Context ctx(callbacks);
    configure_common(ctx);
    ctx.slac_config.link_status.do_detect = true;
    ctx.slac_config.link_status.retry = 20ms;
    ctx.slac_config.link_status.poll_in_matched_state = 100ms;
    ctx.slac_config.link_status.timeout = 300ms;
    ctx.modem_vendor = defs::ModemVendor::Qualcomm;

    EvMac evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::copy(evse_mac.begin(), evse_mac.end(), std::begin(ctx.evse_mac));

    slac_fsm machine(ctx);
    machine.restart_fsm();
    if (!enter_matching_state(ctx, machine)) {
        return false;
    }

    EvMac ev_mac = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x0C};
    auto run_id = fill_run_id(0x7B);
    if (!perform_full_match_sequence(ctx, sent_messages, machine, ev_mac, run_id, SlacState::WaitForLink, 700)) {
        return false;
    }

    EvMac modem_source = {0x00, 0xB0, 0x52, 0x00, 0x00, 0x02};
    machine.message(create_cm_nw_stats_cnf(modem_source, 1));
    if (!wait_for_match_state(ctx, SlacState::Matched, machine, 200)) {
        return assert_true(false, test_name, "did not transition to Matched on positive link-status CNF");
    }

    const auto polls_at_matched = count_cm_nw_stats_req(sent_messages);
    wait_for(std::chrono::milliseconds(550), machine, []() { return false; });
    const auto polls = count_cm_nw_stats_req(sent_messages) - polls_at_matched;

    // 550 ms at a 100 ms cadence: 5 polls. At the former 1000 ms default there would be none in
    // this window; the bounds are kept loose so the assertion is about the cadence, not the tick.
    if (!assert_true(polls >= 3, test_name, "matched-state poll cadence did not follow the configured interval")) {
        return false;
    }
    return assert_true(polls <= 9, test_name, "matched-state polling runs faster than the configured interval");
}

bool test_matched_link_status_neg_debounce_clamps_invalid_to_one() {
    const char* test_name = "test_matched_link_status_neg_debounce_clamps_invalid_to_one";
    ContextCallbacks callbacks{};
    std::vector<SentMessage> sent_messages;
    callbacks.send_raw_slac = [&sent_messages](messages::HomeplugMessage& hp_message) {
        sent_messages.push_back({sent_messages.size(), hp_message});
        return true;
    };

    callbacks.now = test_clock.source();

    Context ctx(callbacks);
    configure_common(ctx);
    ctx.slac_config.link_status.do_detect = true;
    ctx.slac_config.link_status.retry = 20ms;
    ctx.slac_config.link_status.poll_in_matched_state = 120ms;
    ctx.slac_config.link_status.timeout = 300ms;
    ctx.slac_config.link_status.debounce_count = 0;
    ctx.modem_vendor = defs::ModemVendor::Lumissil;

    EvMac evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::copy(evse_mac.begin(), evse_mac.end(), std::begin(ctx.evse_mac));

    slac_fsm machine(ctx);
    machine.restart_fsm();
    if (!enter_matching_state(ctx, machine)) {
        return false;
    }

    EvMac ev_mac = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x0A};
    auto run_id = fill_run_id(0x77);
    if (!perform_full_match_sequence(ctx, sent_messages, machine, ev_mac, run_id, SlacState::WaitForLink, 700)) {
        return false;
    }

    EvMac modem_source = {0x00, 0x00, 0x00, 0x00, 0x00, 0x02};
    machine.message(create_lumissil_link_status_cnf(modem_source, defs::D_LINK_STATUS_LINKED));
    if (!wait_for_match_state(ctx, SlacState::Matched, machine, 200)) {
        return assert_true(false, test_name, "did not transition to Matched on positive link-status CNF");
    }

    machine.message(create_lumissil_link_status_cnf(modem_source, 0x00));
    auto left_matched = wait_for(std::chrono::milliseconds(200), machine, [&ctx]() {
        return ctx.status.match_state == SlacState::Reset || ctx.status.match_state == SlacState::Idle;
    });
    return assert_true(left_matched, test_name,
                       "clamped debounce_count=0 did not tear down on the first negative link-status CNF");
}

// The machine names how long until its earliest deadline, one tick past it, and nothing while it
// only waits for input, so the module can sleep until then instead of polling.
bool test_next_wakeup_tracks_the_active_timers() {
    const char* test_name = "test_next_wakeup_tracks_the_active_timers";
    ContextCallbacks callbacks{};
    std::vector<SentMessage> sent_messages;
    callbacks.send_raw_slac = [&sent_messages](messages::HomeplugMessage& hp_message) {
        sent_messages.push_back({sent_messages.size(), hp_message});
        return true;
    };
    callbacks.now = test_clock.source();

    Context ctx(callbacks);
    configure_common(ctx);
    slac_fsm machine(ctx);
    auto const just_after = [](auto deadline) { return std::chrono::ceil<timer::tick>(deadline) + timer::tick{1}; };
    auto const waits = [&](auto deadline, const char* what) {
        return assert_true(machine.next_wakeup() == just_after(deadline), test_name, what);
    };
    auto const idles = [&](const char* what) {
        return assert_true(not machine.next_wakeup().has_value(), test_name, what);
    };

    machine.restart_fsm();
    if (!waits(ctx.slac_config.request_info_delay, "Init does not wait for the request_info_delay")) {
        return false;
    }
    if (!wait_for_match_state(ctx, SlacState::Reset, machine, 200) ||
        !waits(ctx.slac_config.set_key_timeout, "Reset does not wait for the set_key_timeout")) {
        return false;
    }
    machine.message(create_cm_set_key_cnf(defs::CM_SET_KEY_CNF_RESULT_MODEM_COMPAT_SUCCESS));
    if (ctx.status.match_state != SlacState::Idle ||
        !idles("Idle reports a wake-up although it only waits for input")) {
        return false;
    }
    machine.enter_bcd();
    if (!waits(ctx.slac_config.slac_init_timeout,
               "Matching without a session does not wait for the slac_init_timeout")) {
        return false;
    }
    EvMac ev_mac = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x0C};
    machine.message(create_cm_slac_parm_req(ev_mac, fill_run_id(0x80)));
    if (!waits(std::chrono::milliseconds(defs::TT_MATCH_SEQUENCE_MS),
               "a session's TT_match_sequence is not the earliest deadline")) {
        return false;
    }

    machine.leave_bcd();
    machine.enter_bcd();
    if (!reach_wait_slac_match(sent_messages, machine, ev_mac, fill_run_id(0x81), test_name)) {
        return false;
    }
    machine.message(create_cm_validate_req(ev_mac));
    if (!waits(std::chrono::milliseconds(defs::TT_MATCH_SEQUENCE_MS),
               "an armed CM_VALIDATE step 1 does not wait for its repetition")) {
        return false;
    }
    machine.message(create_cm_validate_req(ev_mac, /*pilot_timer=*/2));
    if (!waits(300ms, "a CM_VALIDATE step 2 does not wait for the toggle window")) {
        return false;
    }

    machine.leave_bcd();
    machine.enter_bcd();
    test_clock.advance(ctx.slac_config.slac_init_timeout + 1ms);
    machine.update();
    return ctx.status.match_state == SlacState::Failed &&
           idles("Failed reports a wake-up although it only waits for input");
}

// Matched keeps a wake-up only for the CM_AMP_MAP exchange (or the link poll); without either it
// sleeps until a frame or a command arrives.
bool test_next_wakeup_in_matched_follows_the_amp_map() {
    const char* test_name = "test_next_wakeup_in_matched_follows_the_amp_map";
    auto const matched_wait = [&](bool initiate_amp_map) -> std::optional<std::optional<timer::tick>> {
        ContextCallbacks callbacks{};
        std::vector<SentMessage> sent_messages;
        callbacks.send_raw_slac = [&sent_messages](messages::HomeplugMessage& hp_message) {
            sent_messages.push_back({sent_messages.size(), hp_message});
            return true;
        };
        callbacks.now = test_clock.source();
        Context ctx(callbacks);
        configure_common(ctx);
        ctx.slac_config.link_status.do_detect = false;
        ctx.slac_config.initiate_amp_map = initiate_amp_map;
        ctx.slac_config.amp_map_len = 4;
        ctx.slac_config.amp_map_data = {0xFF, 0xFF};
        EvMac evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
        std::copy(evse_mac.begin(), evse_mac.end(), std::begin(ctx.evse_mac));

        slac_fsm machine(ctx);
        machine.restart_fsm();
        EvMac ev_mac = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x0D};
        if (!enter_matching_state(ctx, machine) ||
            !perform_full_match_sequence(ctx, sent_messages, machine, ev_mac, fill_run_id(0x81), SlacState::Matched,
                                         700)) {
            return std::nullopt;
        }
        return machine.next_wakeup();
    };

    auto const with_amp_map = matched_wait(true);
    if (!assert_true(with_amp_map.has_value(), test_name, "did not reach Matched with the amp map on")) {
        return false;
    }
    if (!assert_true(*with_amp_map == std::chrono::milliseconds(defs::TT_MATCH_RESPONSE_MS) + timer::tick{1}, test_name,
                     "Matched does not wait for the CM_AMP_MAP retransmission")) {
        return false;
    }
    auto const without = matched_wait(false);
    if (!assert_true(without.has_value(), test_name, "did not reach Matched with the amp map off")) {
        return false;
    }
    return assert_true(not without->has_value(), test_name,
                       "Matched without link poll or amp map reports a wake-up although it only waits for input");
}

// An unplug is signalled by leave_bcd alone: EvseManager only follows up with reset(false) when
// the last published SLAC state is not UNMATCHED, which Failed publishes. So leave_bcd on its own
// must fully restore the SECC, otherwise the first matching failure wedges it for good and every
// later CM_SLAC_PARM.REQ goes unanswered.
bool test_leave_bcd_recovers_from_failed_state() {
    const char* test_name = "test_leave_bcd_recovers_from_failed_state";
    ContextCallbacks callbacks{};
    std::vector<SentMessage> sent_messages;
    callbacks.send_raw_slac = [&sent_messages](messages::HomeplugMessage& hp_message) {
        sent_messages.push_back({sent_messages.size(), hp_message});
        return true;
    };

    callbacks.now = test_clock.source();

    Context ctx(callbacks);
    configure_common(ctx);
    // Reach the matching timeout quickly; reset_instead_of_fail is already false in
    // configure_common, so the first expiry goes straight to Failed (conformance config).
    ctx.slac_config.slac_init_timeout = 60ms;
    fill_session_nmk(ctx, 0x41);

    EvMac evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::copy(evse_mac.begin(), evse_mac.end(), std::begin(ctx.evse_mac));

    slac_fsm machine(ctx);
    machine.restart_fsm();
    if (!enter_matching_state(ctx, machine)) {
        return false;
    }

    if (!wait_for_match_state(ctx, SlacState::Failed, machine, 600)) {
        return assert_true(false, test_name, "matching timeout did not transition to Failed");
    }

    // The unplug: leave_bcd only, exactly what EvseManager sends when SLAC is UNMATCHED.
    machine.leave_bcd();
    if (!wait_for_match_state(ctx, SlacState::Reset, machine, 200)) {
        return assert_true(false, test_name, "leave_bcd in Failed did not transition to Reset");
    }

    machine.message(create_cm_set_key_cnf(defs::CM_SET_KEY_CNF_RESULT_MODEM_COMPAT_SUCCESS));
    if (!wait_for_match_state(ctx, SlacState::Idle, machine, 200)) {
        return assert_true(false, test_name, "did not re-key and return to Idle after the unplug");
    }

    // Re-plug: matching must work again and the SECC must answer CM_SLAC_PARM.REQ.
    ctx.slac_config.slac_init_timeout = 5000ms;
    machine.enter_bcd();
    if (!wait_for_match_state(ctx, SlacState::Matching, machine, 200)) {
        return assert_true(false, test_name, "did not re-enter Matching on the next enter_bcd");
    }

    EvMac ev_mac = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x09};
    auto run_id = fill_run_id(0x91);
    const auto initial_parm_count = count_slac_parm_cnf(sent_messages);
    machine.message(create_cm_slac_parm_req(ev_mac, run_id));
    if (!wait_for_parm_cnf_count(sent_messages, initial_parm_count + 1, machine, 300)) {
        return assert_true(false, test_name, "did not answer CM_SLAC_PARM.REQ after recovering from Failed");
    }

    return true;
}

// Same requirement from Matched: the unplug must leave the logical network and re-key even when
// EvseManager's conditional reset(false) does arrive first-or-not-at-all.
bool test_restart_fsm_from_matched_emits_dlink_ready_false() {
    // PLC I/O recovery restarts the FSM via restart_fsm(). A bare msm::start() re-enters the
    // initial state WITHOUT running on_exit of the active states, so a restart while Matched
    // skipped Matched_def::on_exit — the only producer of dlink_ready(false) — and consumers
    // kept a stale dlink_ready=true forever while state flipped to UNMATCHED.
    const char* test_name = "test_restart_fsm_from_matched_emits_dlink_ready_false";
    ContextCallbacks callbacks{};
    std::vector<SentMessage> sent_messages;
    std::vector<bool> dlink_events;
    callbacks.send_raw_slac = [&sent_messages](messages::HomeplugMessage& hp_message) {
        sent_messages.push_back({sent_messages.size(), hp_message});
        return true;
    };
    callbacks.signal_dlink_ready = [&dlink_events](bool value) { dlink_events.push_back(value); };

    callbacks.now = test_clock.source();

    Context ctx(callbacks);
    configure_common(ctx);
    fill_session_nmk(ctx, 0x42);

    EvMac evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::copy(evse_mac.begin(), evse_mac.end(), std::begin(ctx.evse_mac));

    slac_fsm machine(ctx);
    machine.restart_fsm();
    if (!enter_matching_state(ctx, machine)) {
        return false;
    }

    EvMac ev_mac = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x0B};
    auto run_id = fill_run_id(0xB1);
    if (!perform_full_match_sequence(ctx, sent_messages, machine, ev_mac, run_id, SlacState::Matched, 700)) {
        return false;
    }
    if (!assert_true(!dlink_events.empty() && dlink_events.back(), test_name,
                     "expected d_link_ready after a full match")) {
        return false;
    }

    machine.restart_fsm();
    if (!assert_true(!dlink_events.empty() && !dlink_events.back(), test_name,
                     "restart_fsm from Matched did not emit dlink_ready(false) — stale dlink_ready "
                     "would tell the HLC stack the data link is still up")) {
        return false;
    }
    if (!assert_true(ctx.status.modem_link_ready == false, test_name,
                     "modem_link_ready not cleared by the Matched exit on restart")) {
        return false;
    }

    return true;
}

bool test_reset_from_matched_emits_dlink_ready_false() {
    // The module's PLC I/O error handler tears the FSM down with a synchronous reset event before
    // stopping the controller (FSMController::teardown). That must leave Matched through the
    // regular transition so Matched_def::on_exit publishes dlink_ready(false).
    const char* test_name = "test_reset_from_matched_emits_dlink_ready_false";
    ContextCallbacks callbacks{};
    std::vector<SentMessage> sent_messages;
    std::vector<bool> dlink_events;
    callbacks.send_raw_slac = [&sent_messages](messages::HomeplugMessage& hp_message) {
        sent_messages.push_back({sent_messages.size(), hp_message});
        return true;
    };
    callbacks.signal_dlink_ready = [&dlink_events](bool value) { dlink_events.push_back(value); };

    callbacks.now = test_clock.source();

    Context ctx(callbacks);
    configure_common(ctx);
    fill_session_nmk(ctx, 0x42);

    EvMac evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::copy(evse_mac.begin(), evse_mac.end(), std::begin(ctx.evse_mac));

    slac_fsm machine(ctx);
    machine.restart_fsm();
    if (!enter_matching_state(ctx, machine)) {
        return false;
    }

    EvMac ev_mac = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x0C};
    auto run_id = fill_run_id(0xC1);
    if (!perform_full_match_sequence(ctx, sent_messages, machine, ev_mac, run_id, SlacState::Matched, 700)) {
        return false;
    }
    if (!assert_true(!dlink_events.empty() && dlink_events.back(), test_name,
                     "expected d_link_ready after a full match")) {
        return false;
    }

    machine.reset();
    if (!assert_true(!dlink_events.empty() && !dlink_events.back(), test_name,
                     "reset from Matched did not emit dlink_ready(false)")) {
        return false;
    }
    if (!wait_for_match_state(ctx, SlacState::Reset, machine, 200)) {
        return assert_true(false, test_name, "reset in Matched did not transition to Reset");
    }

    return true;
}

bool test_leave_bcd_leaves_matched_state() {
    const char* test_name = "test_leave_bcd_leaves_matched_state";
    ContextCallbacks callbacks{};
    std::vector<SentMessage> sent_messages;
    bool dlink_ready = false;
    callbacks.send_raw_slac = [&sent_messages](messages::HomeplugMessage& hp_message) {
        sent_messages.push_back({sent_messages.size(), hp_message});
        return true;
    };
    callbacks.signal_dlink_ready = [&dlink_ready](bool value) { dlink_ready = value; };

    callbacks.now = test_clock.source();

    Context ctx(callbacks);
    configure_common(ctx);
    fill_session_nmk(ctx, 0x42);

    EvMac evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::copy(evse_mac.begin(), evse_mac.end(), std::begin(ctx.evse_mac));

    slac_fsm machine(ctx);
    machine.restart_fsm();
    if (!enter_matching_state(ctx, machine)) {
        return false;
    }

    EvMac ev_mac = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x0A};
    auto run_id = fill_run_id(0xA1);
    if (!perform_full_match_sequence(ctx, sent_messages, machine, ev_mac, run_id, SlacState::Matched, 700)) {
        return false;
    }
    if (!assert_true(dlink_ready, test_name, "expected d_link_ready after a full match")) {
        return false;
    }

    machine.leave_bcd();
    if (!wait_for_match_state(ctx, SlacState::Reset, machine, 200)) {
        return assert_true(false, test_name, "leave_bcd in Matched did not transition to Reset");
    }
    if (!assert_true(not dlink_ready, test_name, "d_link_ready was not withdrawn on the unplug")) {
        return false;
    }

    return true;
}

} // namespace

// Guard pairs on one source/event must be exclusive; these two pin the behaviour the pairs encode.

bool test_atten_char_rsp_retransmitted_twice_then_session_fails() {
    const char* test_name = "test_atten_char_rsp_retransmitted_twice_then_session_fails";
    ContextCallbacks callbacks{};
    std::vector<SentMessage> sent_messages;
    callbacks.send_raw_slac = [&sent_messages](messages::HomeplugMessage& hp_message) {
        sent_messages.push_back({sent_messages.size(), hp_message});
        return true;
    };
    callbacks.now = test_clock.source();

    Context ctx(callbacks);
    configure_common(ctx);
    EvMac evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::copy(evse_mac.begin(), evse_mac.end(), std::begin(ctx.evse_mac));

    slac_fsm machine(ctx);
    machine.restart_fsm();
    if (!enter_matching_state(ctx, machine)) {
        return false;
    }

    EvMac ev_mac = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x21};
    auto run_id = fill_run_id(0x21);
    machine.message(create_cm_slac_parm_req(ev_mac, run_id));
    if (!wait_for_parm_cnf_count(sent_messages, 1, machine, 100)) {
        return assert_true(false, test_name, "did not emit CM_SLAC_PARM.CNF");
    }
    machine.message(create_cm_start_atten_char_ind(ev_mac, run_id));
    for (std::size_t i = 0; i < defs::CM_SLAC_PARM_CNF_NUM_SOUNDS; ++i) {
        machine.message(create_cm_atten_profile_ind(ev_mac, static_cast<uint8_t>(0xA0 + i)));
    }
    if (!wait_for_atten_char_ind_count(sent_messages, 1, machine, 300)) {
        return assert_true(false, test_name, "did not emit the first CM_ATTEN_CHAR.IND");
    }

    // No CM_ATTEN_CHAR.RSP ever arrives: C_EV_match_retry (2) retransmissions, TT_match_response apart.
    if (!wait_for_atten_char_ind_count(sent_messages, 2, machine, defs::TT_MATCH_RESPONSE_MS + 50)) {
        return assert_true(false, test_name, "first CM_ATTEN_CHAR.IND retransmission missing");
    }
    if (!wait_for_atten_char_ind_count(sent_messages, 3, machine, defs::TT_MATCH_RESPONSE_MS + 50)) {
        return assert_true(false, test_name, "second CM_ATTEN_CHAR.IND retransmission missing");
    }
    // Then the session gives up and, being the only one, takes Matching to Failed.
    if (!wait_for_match_state(ctx, SlacState::Failed, machine, defs::TT_MATCH_RESPONSE_MS + 100)) {
        return assert_true(false, test_name, "did not fail after the retransmissions were exhausted");
    }
    return assert_true(count_cm_atten_char_ind(sent_messages) == 3, test_name,
                       "CM_ATTEN_CHAR.IND count is not initial + C_EV_match_retry");
}

bool test_matched_poll_and_amp_map_retransmit_run_in_the_same_tick() {
    const char* test_name = "test_matched_poll_and_amp_map_retransmit_run_in_the_same_tick";
    ContextCallbacks callbacks{};
    std::vector<SentMessage> sent_messages;
    callbacks.send_raw_slac = [&sent_messages](messages::HomeplugMessage& hp_message) {
        sent_messages.push_back({sent_messages.size(), hp_message});
        return true;
    };
    callbacks.now = test_clock.source();

    Context ctx(callbacks);
    configure_common(ctx);
    ctx.slac_config.link_status.do_detect = true;
    ctx.slac_config.link_status.retry = 20ms;
    // Same cadence as the CM_AMP_MAP retransmission (TT_match_response), so both fall due together.
    ctx.slac_config.link_status.poll_in_matched_state = std::chrono::milliseconds(defs::TT_MATCH_RESPONSE_MS);
    ctx.slac_config.link_status.timeout = 300ms;
    ctx.slac_config.initiate_amp_map = true;
    ctx.slac_config.amp_map_len = 4;
    ctx.slac_config.amp_map_data = {0xFF, 0xFF};
    ctx.modem_vendor = defs::ModemVendor::Qualcomm;
    EvMac evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::copy(evse_mac.begin(), evse_mac.end(), std::begin(ctx.evse_mac));

    slac_fsm machine(ctx);
    machine.restart_fsm();
    if (!enter_matching_state(ctx, machine)) {
        return false;
    }
    EvMac ev_mac = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x22};
    auto run_id = fill_run_id(0x22);
    if (!perform_full_match_sequence(ctx, sent_messages, machine, ev_mac, run_id, SlacState::WaitForLink, 700)) {
        return false;
    }
    EvMac modem_source = {0x00, 0xB0, 0x52, 0x00, 0x00, 0x02};
    machine.message(create_cm_nw_stats_cnf(modem_source, 1));
    if (!wait_for_match_state(ctx, SlacState::Matched, machine, 200)) {
        return assert_true(false, test_name, "did not transition to Matched on positive link-status CNF");
    }
    if (!assert_true(count_cm_amp_map_req(sent_messages) == 1, test_name,
                     "entering Matched did not send the first CM_AMP_MAP.REQ")) {
        return false;
    }

    // Tick until the poll fires. The amp-map retransmission is due on the same tick and must go out in
    // that very update; one tick earlier or later means the two rows competed instead of being served together.
    const auto polls_before = count_cm_nw_stats_req(sent_messages);
    const auto amp_before = count_cm_amp_map_req(sent_messages);
    auto amp_before_this_tick = amp_before;
    bool poll_fired = false;
    const auto deadline = test_clock.now() + std::chrono::milliseconds(defs::TT_MATCH_RESPONSE_MS + 50);
    while (test_clock.now() < deadline) {
        amp_before_this_tick = count_cm_amp_map_req(sent_messages);
        machine.update();
        if (count_cm_nw_stats_req(sent_messages) > polls_before) {
            poll_fired = true;
            break;
        }
        test_clock.advance_ms(1);
    }
    if (!assert_true(poll_fired, test_name, "matched-state CM_NW_STATS.REQ poll did not fire")) {
        return false;
    }
    if (!assert_true(amp_before_this_tick == amp_before, test_name,
                     "CM_AMP_MAP.REQ retransmission went out on an earlier tick than the poll")) {
        return false;
    }
    return assert_true(count_cm_amp_map_req(sent_messages) == amp_before_this_tick + 1, test_name,
                       "CM_AMP_MAP.REQ retransmission did not go out in the same tick as the poll");
}

// The wait reported for a deadline measured from the last event: one tick past it (timer::expired
// is strictly after).
std::optional<timer::tick> just_after(std::chrono::milliseconds deadline) {
    return std::chrono::ceil<timer::tick>(deadline) + timer::tick{1};
}

// Shared setup for the validation-window and failure tests: a machine with send_raw_slac recording
// into `sent`, a send or the dlink publisher failing on demand.
struct MachineRig {
    ContextCallbacks callbacks{};
    std::vector<SentMessage> sent;
    std::optional<std::uint16_t> throw_on_send_mmtype;
    bool throw_on_dlink{false};
    Context ctx;
    slac_fsm machine;
    MachineRig() : ctx(callbacks), machine(ctx) {
        callbacks.send_raw_slac = [this](messages::HomeplugMessage& hp_message) {
            if (throw_on_send_mmtype and hp_message.get_mmtype() == *throw_on_send_mmtype) {
                throw std::runtime_error("send exploded");
            }
            sent.push_back({sent.size(), hp_message});
            return true;
        };
        callbacks.signal_dlink_ready = [this](bool) {
            if (throw_on_dlink) {
                throw std::runtime_error("dlink exploded");
            }
        };
        callbacks.now = test_clock.source();
        configure_common(ctx);
        EvMac evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
        std::copy(evse_mac.begin(), evse_mac.end(), std::begin(ctx.evse_mac));
    }
    bool reach_wait_slac_match(EvMac const& ev_mac, RunId const& run_id, char const* test_name) {
        return ::reach_wait_slac_match(sent, machine, ev_mac, run_id, test_name);
    }
    // CM_VALIDATE step 1 and step 2 (pilot timer 1 = 200 ms) for ev_mac with one BCB toggle, waited
    // out to the SUCCESS CNF.
    bool validate(EvMac const& ev_mac, char const* test_name) {
        auto expected = count_cm_validate_cnf(sent) + 1;
        machine.message(create_cm_validate_req(ev_mac));
        if (!wait_for(200ms, machine, [&] { return count_cm_validate_cnf(sent) == expected; })) {
            return assert_true(false, test_name, "no step-1 CM_VALIDATE.CNF");
        }
        ctx.bc_transition_count.fetch_add(1);
        expected = count_cm_validate_cnf(sent) + 1;
        machine.message(create_cm_validate_req(ev_mac, /*pilot_timer=*/1));
        if (!wait_for(600ms, machine, [&] { return count_cm_validate_cnf(sent) == expected; })) {
            return assert_true(false, test_name, "no step-2 CM_VALIDATE.CNF");
        }
        return assert_true(machine.next_wakeup() == just_after(std::chrono::milliseconds(defs::TT_MATCH_SEQUENCE_MS)),
                           test_name, "the post-validation match window is not reported as the next deadline");
    }
    bool match(EvMac const& ev_mac, RunId const& run_id, char const* test_name) {
        EvMac evse_mac{};
        std::copy(std::begin(ctx.evse_mac), std::end(ctx.evse_mac), evse_mac.begin());
        machine.message(create_cm_slac_match_req(ev_mac, run_id, evse_mac));
        return assert_true(wait_for_match_state(ctx, SlacState::Matched, machine, 2000), test_name,
                           "the CM_SLAC_MATCH.REQ did not lead to Matched");
    }
};

// A validated session that gets no CM_SLAC_MATCH.REQ fails after TT_match_sequence; with
// reset_instead_of_fail the Matching sub-machine resets once. The validation must go with the
// sessions it belonged to: left armed, its expired window would fail the EV's retry the moment it
// reached WaitSlacMatch, so a CM_VALIDATE-using EV could never complete a retry on that plug-in.
bool test_validation_window_is_dropped_by_the_matching_reset() {
    const char* test_name = "test_validation_window_is_dropped_by_the_matching_reset";
    MachineRig rig;
    rig.ctx.slac_config.reset_instead_of_fail = true;
    rig.machine.restart_fsm();
    if (!enter_matching_state(rig.ctx, rig.machine)) {
        return false;
    }
    EvMac const ev_mac = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x11};
    RunId first_run{};
    RunId second_run{};
    for (std::size_t i = 0; i < first_run.size(); ++i) {
        first_run[i] = static_cast<std::uint8_t>(0x10 + i);
        second_run[i] = static_cast<std::uint8_t>(0x20 + i);
    }
    if (!rig.reach_wait_slac_match(ev_mac, first_run, test_name) or !rig.validate(ev_mac, test_name)) {
        return false;
    }
    // No CM_SLAC_MATCH.REQ: the window expires, the session fails, Matching resets once.
    if (!wait_for(1000ms, rig.machine, [&] { return rig.ctx.status.session_count == 0; })) {
        return assert_true(false, test_name, "the validated session did not fail and reset Matching");
    }
    bool ok = assert_true(rig.ctx.status.match_state == SlacState::Matching, test_name,
                          "the Matching reset did not keep the machine in Matching");
    // The EV's retry, this time without CM_VALIDATE, must run to Matched.
    return ok and rig.reach_wait_slac_match(ev_mac, second_run, test_name) and rig.match(ev_mac, second_run, test_name);
}

// Two EVs in parallel sessions. Only the EV that was validated is held to the post-validation
// match window; the other keeps the full match session timeout and must still complete.
bool test_validation_window_binds_only_the_validated_ev() {
    const char* test_name = "test_validation_window_binds_only_the_validated_ev";
    MachineRig rig;
    rig.machine.restart_fsm();
    if (!enter_matching_state(rig.ctx, rig.machine)) {
        return false;
    }
    EvMac const validated_ev = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x21};
    EvMac const other_ev = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x22};
    RunId validated_run{};
    RunId other_run{};
    for (std::size_t i = 0; i < validated_run.size(); ++i) {
        validated_run[i] = static_cast<std::uint8_t>(0x30 + i);
        other_run[i] = static_cast<std::uint8_t>(0x40 + i);
    }
    if (!rig.reach_wait_slac_match(validated_ev, validated_run, test_name) or !rig.validate(validated_ev, test_name) or
        !rig.reach_wait_slac_match(other_ev, other_run, test_name)) {
        return false;
    }
    if (!assert_true(rig.ctx.status.session_count == 2, test_name, "expected two parallel sessions")) {
        return false;
    }
    // The validated EV's window has run out by now (the other EV's sounding alone took longer);
    // give it a further TT_match_sequence to be sure. Its session fails, the other one must
    // survive: a failed session stays in the vector, so the state and the match tell the story.
    (void)wait_for(std::chrono::milliseconds(defs::TT_MATCH_SEQUENCE_MS + 1), rig.machine, [] { return false; });
    bool ok = assert_true(rig.ctx.status.match_state == SlacState::Matching, test_name,
                          "the other EV's session was failed along with the validated one");
    return ok and rig.match(other_ev, other_run, test_name);
}

// A CM_VALIDATE exchange is only run for an EV whose session waits for its CM_SLAC_MATCH.REQ. Frames
// carrying the MAC of an EV that is still sounding, or of no EV at all, get no CNF and arm nothing,
// so they cannot hold that EV's session to the post-validation window.
bool test_cm_validate_without_a_waiting_session_is_ignored() {
    const char* test_name = "test_cm_validate_without_a_waiting_session_is_ignored";
    MachineRig rig;
    rig.machine.restart_fsm();
    if (!enter_matching_state(rig.ctx, rig.machine)) {
        return false;
    }
    EvMac const victim = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x31};
    EvMac const unknown = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x32};
    RunId const run_id = fill_run_id(0x50);

    rig.machine.message(create_cm_validate_req(unknown));
    rig.machine.message(create_cm_validate_req(unknown, /*pilot_timer=*/1));
    rig.machine.message(create_cm_slac_parm_req(victim, run_id));
    rig.machine.message(create_cm_validate_req(victim));
    rig.machine.message(create_cm_validate_req(victim, /*pilot_timer=*/1));
    if (!assert_validate_cnf_count_stays_at(0, rig.sent, rig.machine, 300)) {
        return assert_true(false, test_name, "a CM_VALIDATE.REQ without a waiting session was answered");
    }

    rig.machine.message(create_cm_start_atten_char_ind(victim, run_id));
    for (std::size_t i = 0; i < defs::CM_SLAC_PARM_CNF_NUM_SOUNDS; ++i) {
        rig.machine.message(create_cm_atten_profile_ind(victim, static_cast<uint8_t>(0xA0 + i)));
    }
    if (!wait_for_atten_char_ind_count(rig.sent, 1, rig.machine, 2000)) {
        return assert_true(false, test_name, "no CM_ATTEN_CHAR.IND");
    }
    rig.machine.message(create_cm_atten_char_rsp(victim, run_id));
    // Past TT_match_sequence: only the full match session timeout may bound the victim's session.
    (void)wait_for(std::chrono::milliseconds(defs::TT_MATCH_SEQUENCE_MS + 1), rig.machine, [] { return false; });
    return rig.match(victim, run_id, test_name);
}

// Frames that carry a waiting EV's MAC can run a CM_VALIDATE exchange for it, but without a BCB
// toggle on this CP they must not hold its session to the post-validation window: the EV, which
// never asked to be validated, still completes after TT_match_sequence has passed.
bool test_cm_validate_without_toggles_keeps_the_match_session_timeout() {
    const char* test_name = "test_cm_validate_without_toggles_keeps_the_match_session_timeout";
    MachineRig rig;
    rig.machine.restart_fsm();
    if (!enter_matching_state(rig.ctx, rig.machine)) {
        return false;
    }
    EvMac const victim = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x41};
    RunId const run_id = fill_run_id(0x60);
    if (!rig.reach_wait_slac_match(victim, run_id, test_name)) {
        return false;
    }

    rig.machine.message(create_cm_validate_req(victim));
    rig.machine.message(create_cm_validate_req(victim, /*pilot_timer=*/1));
    if (!wait_for(600ms, rig.machine, [&] { return count_cm_validate_cnf(rig.sent) == 2; })) {
        return assert_true(false, test_name, "the exchange did not run to the step-2 CM_VALIDATE.CNF");
    }
    messages::cm_validate_cnf step2_cnf{};
    if (!get_last_cm_validate_cnf(rig.sent, step2_cnf) or
        !assert_true(step2_cnf.toggle_num == 0, test_name, "the step-2 CM_VALIDATE.CNF reports toggles")) {
        return false;
    }

    (void)wait_for(std::chrono::milliseconds(defs::TT_MATCH_SEQUENCE_MS + 1), rig.machine, [] { return false; });
    return rig.match(victim, run_id, test_name);
}

// With link detection on, a vendor the machine cannot query for its link status has no way out of
// WaitForLink but Failed, and takes it in the event that enters WaitForLink. The three Init rows
// share source and completion event, so this row must be chosen by its guard, not by MSM's row order.
bool test_wait_for_link_fails_at_once_for_a_vendor_without_link_status() {
    const char* test_name = "test_wait_for_link_fails_at_once_for_a_vendor_without_link_status";
    ContextCallbacks callbacks{};
    std::vector<SentMessage> sent_messages;
    callbacks.send_raw_slac = [&sent_messages](messages::HomeplugMessage& hp_message) {
        sent_messages.push_back({sent_messages.size(), hp_message});
        return true;
    };
    callbacks.now = test_clock.source();
    Context ctx(callbacks);
    configure_common(ctx);
    configure_wait_for_link(ctx);
    ctx.modem_vendor = defs::ModemVendor::Unknown;
    EvMac evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::copy(evse_mac.begin(), evse_mac.end(), std::begin(ctx.evse_mac));
    slac_fsm machine(ctx);
    machine.restart_fsm();
    if (!enter_matching_state(ctx, machine)) {
        return false;
    }
    EvMac const ev_mac = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x31};
    RunId run_id{};
    for (std::size_t i = 0; i < run_id.size(); ++i) {
        run_id[i] = static_cast<std::uint8_t>(0x50 + i);
    }
    auto const link_requests_before = count_cm_nw_stats_req(sent_messages);
    if (!perform_full_match_sequence(ctx, sent_messages, machine, ev_mac, run_id, SlacState::Failed, 700)) {
        return false;
    }
    return assert_true(count_cm_nw_stats_req(sent_messages) == link_requests_before, test_name,
                       "a link status request went out for a vendor that has none");
}

// A publisher that throws inside a transition, on the receive path: dlink_ready(true) is published
// from Matched's on_entry, which the CM_SLAC_MATCH.REQ reaches. The failure surfaces from message(),
// the transition has completed (Matched), and a reset still runs the machine into Reset.
bool test_throwing_dlink_ready_on_matched_entry_surfaces_from_the_match_req() {
    const char* test_name = "test_throwing_dlink_ready_on_matched_entry_surfaces_from_the_match_req";
    MachineRig rig;
    rig.machine.restart_fsm();
    if (!enter_matching_state(rig.ctx, rig.machine)) {
        return false;
    }
    EvMac const ev_mac = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x41};
    RunId run_id{};
    for (std::size_t i = 0; i < run_id.size(); ++i) {
        run_id[i] = static_cast<std::uint8_t>(0x60 + i);
    }
    if (!rig.reach_wait_slac_match(ev_mac, run_id, test_name)) {
        return false;
    }
    rig.throw_on_dlink = true;
    EvMac evse_mac{};
    std::copy(std::begin(rig.ctx.evse_mac), std::end(rig.ctx.evse_mac), evse_mac.begin());
    bool threw = false;
    try {
        rig.machine.message(create_cm_slac_match_req(ev_mac, run_id, evse_mac));
    } catch (std::runtime_error const& e) {
        threw = std::string(e.what()) == "dlink exploded";
    }
    bool ok = assert_true(threw, test_name, "the dlink_ready throw from Matched's on_entry did not surface");
    ok &= assert_true(rig.ctx.status.match_state == SlacState::Matched, test_name,
                      "the transition whose publisher threw did not complete");
    ok &= assert_true(not rig.ctx.caught_exception, test_name, "the exception stayed parked");
    rig.throw_on_dlink = false;
    try {
        rig.machine.reset();
    } catch (...) {
        return assert_true(false, test_name, "the reset after the failure threw");
    }
    return ok and assert_true(rig.ctx.status.match_state == SlacState::Reset, test_name,
                              "the reset after the failure did not reach Reset");
}

// A send that throws inside a Session back-end (the dynamic sub-machine): CM_ATTEN_CHAR.IND goes out
// from a session action on the update that closes the sounding window. The failure surfaces from
// update(), the session has moved on as if the frame were lost, and its retry sends the IND.
bool test_throwing_send_inside_a_session_surfaces_and_the_session_retries() {
    const char* test_name = "test_throwing_send_inside_a_session_surfaces_and_the_session_retries";
    MachineRig rig;
    rig.machine.restart_fsm();
    if (!enter_matching_state(rig.ctx, rig.machine)) {
        return false;
    }
    EvMac const ev_mac = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x42};
    RunId run_id{};
    for (std::size_t i = 0; i < run_id.size(); ++i) {
        run_id[i] = static_cast<std::uint8_t>(0x70 + i);
    }
    rig.machine.message(create_cm_slac_parm_req(ev_mac, run_id));
    if (!wait_for_parm_cnf_count(rig.sent, 1, rig.machine, 200)) {
        return assert_true(false, test_name, "no CM_SLAC_PARM.CNF");
    }
    rig.machine.message(create_cm_start_atten_char_ind(ev_mac, run_id));
    for (std::size_t i = 0; i < defs::CM_SLAC_PARM_CNF_NUM_SOUNDS; ++i) {
        rig.machine.message(create_cm_atten_profile_ind(ev_mac, static_cast<uint8_t>(0xA0 + i)));
    }
    rig.throw_on_send_mmtype = defs::MMTYPE_CM_ATTEN_CHAR | defs::MMTYPE_MODE_IND;
    bool threw = false;
    for (int round = 0; round < 2000 and not threw; ++round) {
        test_clock.advance_ms(1);
        try {
            rig.machine.update();
        } catch (std::runtime_error const& e) {
            threw = std::string(e.what()) == "send exploded";
        }
    }
    bool ok = assert_true(threw, test_name, "the send throw from inside the session did not surface from update()");
    ok &= assert_true(not rig.ctx.caught_exception, test_name, "the exception stayed parked");
    ok &= assert_true(count_cm_atten_char_ind(rig.sent) == 0, test_name, "an IND was recorded although the send threw");
    rig.throw_on_send_mmtype.reset();
    return ok and assert_true(wait_for_atten_char_ind_count(rig.sent, 1, rig.machine, 1000), test_name,
                              "the session did not retry the CM_ATTEN_CHAR.IND after the failed send");
}

// WaitForLink's own timeout is a hand-written deadline hook. With the link poll slower than the
// timeout, the timeout is the earliest deadline and must be the reported wake-up.
bool test_wait_for_link_timeout_is_reported_as_the_next_deadline() {
    const char* test_name = "test_wait_for_link_timeout_is_reported_as_the_next_deadline";
    ContextCallbacks callbacks{};
    std::vector<SentMessage> sent_messages;
    callbacks.send_raw_slac = [&sent_messages](messages::HomeplugMessage& hp_message) {
        sent_messages.push_back({sent_messages.size(), hp_message});
        return true;
    };
    callbacks.now = test_clock.source();
    Context ctx(callbacks);
    configure_common(ctx);
    configure_wait_for_link(ctx);
    ctx.slac_config.link_status.retry = 500ms;
    ctx.slac_config.link_status.timeout = 300ms;
    EvMac evse_mac = {0x02, 0x00, 0x00, 0x00, 0x00, 0x01};
    std::copy(evse_mac.begin(), evse_mac.end(), std::begin(ctx.evse_mac));
    slac_fsm machine(ctx);
    machine.restart_fsm();
    if (!enter_matching_state(ctx, machine)) {
        return false;
    }
    EvMac const ev_mac = {0xAA, 0xBB, 0xCC, 0xDD, 0xEE, 0x43};
    RunId run_id{};
    for (std::size_t i = 0; i < run_id.size(); ++i) {
        run_id[i] = static_cast<std::uint8_t>(0x80 + i);
    }
    if (!perform_full_match_sequence(ctx, sent_messages, machine, ev_mac, run_id, SlacState::WaitForLink, 700)) {
        return false;
    }
    return assert_true(machine.next_wakeup() == just_after(ctx.slac_config.link_status.timeout), test_name,
                       "WaitForLink's timeout is not reported as the next deadline");
}

int main() {
    const auto tests = std::array<std::pair<const char*, bool (*)()>, 51>{
        std::make_pair("test_duplicate_cm_slac_parm_req_restarts_same_session",
                       test_duplicate_cm_slac_parm_req_restarts_same_session),
        std::make_pair("test_duplicate_cm_slac_parm_req_restarts_inflight_session",
                       test_duplicate_cm_slac_parm_req_restarts_inflight_session),
        std::make_pair("test_atten_char_ind_sent_promptly_after_last_sound",
                       test_atten_char_ind_sent_promptly_after_last_sound),
        std::make_pair("test_atten_char_ind_ignores_sounds_beyond_num_sounds",
                       test_atten_char_ind_ignores_sounds_beyond_num_sounds),
        std::make_pair("test_invalid_cm_slac_parm_req_is_ignored", test_invalid_cm_slac_parm_req_is_ignored),
        std::make_pair("test_short_cm_slac_param_req_does_not_create_session",
                       test_short_cm_slac_param_req_does_not_create_session),
        std::make_pair("test_different_run_id_creates_new_session", test_different_run_id_creates_new_session),
        std::make_pair("test_different_ev_mac_creates_new_session", test_different_ev_mac_creates_new_session),
        std::make_pair("test_start_atten_char_only_advances_matching_session",
                       test_start_atten_char_only_advances_matching_session),
        std::make_pair("test_matching_sessions_respect_max_matching_sessions",
                       test_matching_sessions_respect_max_matching_sessions),
        std::make_pair("test_invalid_max_matching_sessions_is_clamped", test_invalid_max_matching_sessions_is_clamped),
        std::make_pair("test_debug_simulate_failed_matching_uses_wrong_nmk",
                       test_debug_simulate_failed_matching_uses_wrong_nmk),
        std::make_pair("test_matching_uses_session_nmk_when_debug_disabled",
                       test_matching_uses_session_nmk_when_debug_disabled),
        std::make_pair("test_signal_state_published_through_full_match",
                       test_signal_state_published_through_full_match),
        std::make_pair("test_signal_state_stays_matching_during_wait_for_link",
                       test_signal_state_stays_matching_during_wait_for_link),
        std::make_pair("test_waitforlink_retry_from_same_ev_and_run_id_resends_cnf",
                       test_waitforlink_retry_from_same_ev_and_run_id_resends_cnf),
        std::make_pair("test_waitforlink_retry_from_different_src_does_not_resend_cnf",
                       test_waitforlink_retry_from_different_src_does_not_resend_cnf),
        std::make_pair("test_waitforlink_retry_with_different_pev_mac_does_not_resend_cnf",
                       test_waitforlink_retry_with_different_pev_mac_does_not_resend_cnf),
        std::make_pair("test_waitforlink_retry_with_different_run_id_does_not_resend_cnf",
                       test_waitforlink_retry_with_different_run_id_does_not_resend_cnf),
        std::make_pair("test_waitforlink_retry_with_invalid_match_fields_does_not_resend_cnf",
                       test_waitforlink_retry_with_invalid_match_fields_does_not_resend_cnf),
        std::make_pair("test_waitforlink_retry_after_reset_does_not_emit_cached_match_cnf",
                       test_waitforlink_retry_after_reset_does_not_emit_cached_match_cnf),
        std::make_pair("test_short_cm_slac_match_req_does_not_emit_match_cnf",
                       test_short_cm_slac_match_req_does_not_emit_match_cnf),
        std::make_pair("test_short_link_status_cnf_does_not_leave_matched_or_failed",
                       test_short_link_status_cnf_does_not_leave_matched_or_failed),
        std::make_pair("test_reset_instead_of_fail_waits_for_new_parm_request",
                       test_reset_instead_of_fail_waits_for_new_parm_request),
        std::make_pair("test_no_cm_slac_parm_timeout_resets_then_fails",
                       test_no_cm_slac_parm_timeout_resets_then_fails),
        std::make_pair("test_no_cm_slac_parm_timeout_fails_when_reset_disabled",
                       test_no_cm_slac_parm_timeout_fails_when_reset_disabled),
        std::make_pair("test_cm_validate_bcb_toggle_detection", test_cm_validate_bcb_toggle_detection),
        std::make_pair("test_matched_link_status_rejects_only_negative_cnf",
                       test_matched_link_status_rejects_only_negative_cnf),
        std::make_pair("test_matched_qualcomm_link_status_rejects_only_negative_cnf",
                       test_matched_qualcomm_link_status_rejects_only_negative_cnf),
        std::make_pair("test_qualcomm_link_follows_the_station_list", test_qualcomm_link_follows_the_station_list),
        std::make_pair("test_qualcomm_wait_for_link_times_out_without_the_ev",
                       test_qualcomm_wait_for_link_times_out_without_the_ev),
        std::make_pair("test_matched_link_status_neg_debounce_tolerates_transient_flaps",
                       test_matched_link_status_neg_debounce_tolerates_transient_flaps),
        std::make_pair("test_parm_req_after_match_cnf_gets_no_cnf", test_parm_req_after_match_cnf_gets_no_cnf),
        std::make_pair("test_matched_link_status_poll_interval_is_configurable",
                       test_matched_link_status_poll_interval_is_configurable),
        std::make_pair("test_matched_link_status_neg_debounce_clamps_invalid_to_one",
                       test_matched_link_status_neg_debounce_clamps_invalid_to_one),
        std::make_pair("test_next_wakeup_tracks_the_active_timers", test_next_wakeup_tracks_the_active_timers),
        std::make_pair("test_next_wakeup_in_matched_follows_the_amp_map",
                       test_next_wakeup_in_matched_follows_the_amp_map),
        std::make_pair("test_leave_bcd_recovers_from_failed_state", test_leave_bcd_recovers_from_failed_state),
        std::make_pair("test_restart_fsm_from_matched_emits_dlink_ready_false",
                       test_restart_fsm_from_matched_emits_dlink_ready_false),
        std::make_pair("test_reset_from_matched_emits_dlink_ready_false",
                       test_reset_from_matched_emits_dlink_ready_false),
        std::make_pair("test_leave_bcd_leaves_matched_state", test_leave_bcd_leaves_matched_state),
        std::make_pair("test_atten_char_rsp_retransmitted_twice_then_session_fails",
                       test_atten_char_rsp_retransmitted_twice_then_session_fails),
        std::make_pair("test_matched_poll_and_amp_map_retransmit_run_in_the_same_tick",
                       test_matched_poll_and_amp_map_retransmit_run_in_the_same_tick),
        std::make_pair("test_validation_window_is_dropped_by_the_matching_reset",
                       test_validation_window_is_dropped_by_the_matching_reset),
        std::make_pair("test_validation_window_binds_only_the_validated_ev",
                       test_validation_window_binds_only_the_validated_ev),
        std::make_pair("test_cm_validate_without_a_waiting_session_is_ignored",
                       test_cm_validate_without_a_waiting_session_is_ignored),
        std::make_pair("test_cm_validate_without_toggles_keeps_the_match_session_timeout",
                       test_cm_validate_without_toggles_keeps_the_match_session_timeout),
        std::make_pair("test_wait_for_link_fails_at_once_for_a_vendor_without_link_status",
                       test_wait_for_link_fails_at_once_for_a_vendor_without_link_status),
        std::make_pair("test_throwing_dlink_ready_on_matched_entry_surfaces_from_the_match_req",
                       test_throwing_dlink_ready_on_matched_entry_surfaces_from_the_match_req),
        std::make_pair("test_throwing_send_inside_a_session_surfaces_and_the_session_retries",
                       test_throwing_send_inside_a_session_surfaces_and_the_session_retries),
        std::make_pair("test_wait_for_link_timeout_is_reported_as_the_next_deadline",
                       test_wait_for_link_timeout_is_reported_as_the_next_deadline),
    };

    int failed_count = 0;
    for (auto const& test : tests) {
        if (not test.second()) {
            std::printf("[FAIL] %s\n", test.first);
            ++failed_count;
        } else {
            std::printf("[PASS] %s\n", test.first);
        }
    }

    if (failed_count > 0) {
        std::printf("FAILED (%d)\n", failed_count);
        return EXIT_FAILURE;
    }

    std::printf("PASSED\n");
    return EXIT_SUCCESS;
}
