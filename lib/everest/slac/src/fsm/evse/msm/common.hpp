// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

// Shared building blocks of the EVSE SLAC state machine: includes, namespace setup, the session
// flags and the vendor-specific link-status check states used by Matched and WaitForLink.
//
// Where behaviour lives:
// - on_entry / on_exit of a state hold what holds for that state regardless of how it was entered
//   or left (status bookkeeping, arming the state's timers, resetting per-state counters, and side
//   effects that are a property of being in the state, such as raising dlink_ready in Matched).
// - Row actions and guards in the transition tables hold what depends on the edge, i.e. on the
//   event and the source state (answering a message, counting a retry).
// The functors and entry helpers of each sub-machine live in guards_and_actions/<machine>_logic.hpp,
// so a _def file shows only states, aliases, the table, the hooks and its data.

#pragma once

#include "../../msm_helpers.hpp"

#include <everest/slac/EvseSlacConfig.hpp>
#include <everest/slac/MatchingSessionData.hpp>
#include <everest/slac/fsm/evse/context.hpp>
#include <everest/slac/slac_defs.hpp>
#include <everest/slac/slac_messages.hpp>
#include <everest/slac/slac_utils.hpp>
#include <everest/slac/timer.hpp>

#include <boost/msm/front/states.hpp>

#include <chrono>
#include <optional>

namespace everest::lib::slac::msm {

// States
// A timeout state whose duration is read from one EvseSlacConfig field on entry.
template <std::chrono::milliseconds fsm::evse::EvseSlacConfig::*Field> struct config_timeout_state : timeout_state {
    template <class Event, class Fsm> void on_entry(Event const& e, Fsm& fsm) {
        timeout_state::duration = fsm.ctx->slac_config.*Field;
        timeout_state::on_entry(e, fsm);
    }
};

// Guards
struct is_lumissil {
    template <class Fsm, class Evt, class SrcT, class TarT> bool operator()(Evt const&, Fsm& fsm, SrcT&, TarT&) {
        return fsm.ctx->modem_vendor == defs::ModemVendor::Lumissil;
    }
};
struct is_qualcomm {
    template <class Fsm, class Evt, class SrcT, class TarT> bool operator()(Evt const&, Fsm& fsm, SrcT&, TarT&) {
        return fsm.ctx->modem_vendor == defs::ModemVendor::Qualcomm;
    }
};
struct link_status_cnf {
    template <class Fsm, class Evt, class SrcT, class TarT> bool operator()(Evt const& e, Fsm& fsm, SrcT& src, TarT&) {
        return src.link_status_cnf(e, fsm);
    }
};

struct link_status_neg {
    template <class Fsm, class Evt, class SrcT, class TarT> bool operator()(Evt const& e, Fsm& fsm, SrcT& src, TarT&) {
        return src.is_link_status_neg(e, fsm);
    }
};

// Actions
struct link_status_req {
    template <class Fsm, class Evt, class SrcT, class TarT> void operator()(Evt const&, Fsm& fsm, SrcT&, TarT& tar) {
        // The poll cadence counts from the last request actually sent.
        tar.to.reset(fsm.ctx->current_time);
        tar.link_status_req(fsm);
    }
};

// Flags
struct SessionFailed {};
struct SessionMatched {};
struct SessionAwaitingSlacMatch {};

// States
struct CheckLink : public timeout_state {
    // Entered once per link-check phase; everything that happens inside the state is an internal
    // transition (target `none`), so on_entry never re-runs and the poll cadence is not disturbed.
    template <class Event, class Fsm> void on_entry(Event const& e, Fsm& fsm) {
        duration = fsm.link_check_to;
        timeout_state::on_entry(e, fsm);
    }

protected:
    // With link_status.require_peer the link counts as up only while the local station lists another
    // station in its AVLN. A modem that runs its own network alone keeps its vendor link flag set, so
    // the flag alone neither ends WaitForLink with TT_match_join ([V2G3-A09-104]) nor reports a loss
    // in Matched ([V2G3-M07-03]).
    template <class Fsm> static bool require_peer(Fsm& fsm) {
        return fsm.ctx->slac_config.link_status.require_peer;
    }

    // nullopt: not a CM_NW_STATS.CNF; otherwise whether another station is in the AVLN.
    template <class Fsm, class Evt> static std::optional<bool> peer_present(Evt const& e, Fsm&) {
        if (e.payload.get_mmtype() != (defs::MMTYPE_CM_NW_STATS | defs::MMTYPE_MODE_CNF)) {
            return std::nullopt;
        }
        auto const cnf = e.payload.template payload_as<messages::cm_nw_stats_cnf>();
        if (not cnf.has_value()) {
            return std::nullopt;
        }
        return cnf->num_stas > 0;
    }

    template <class Fsm> static void nw_stats_req(Fsm& fsm) {
        messages::cm_nw_stats_req req{};
        if (not fsm.ctx->send_slac_message(fsm.ctx->slac_config.plc_peer_mac, req)) {
            fsm.ctx->log_warn("Failed to send CM_NW_STATS.REQ to SLAC peer");
        }
    }

    template <class Fsm, class Evt> static bool peer_link_up(Evt const& e, Fsm& fsm) {
        return peer_present(e, fsm).value_or(false);
    }

    template <class Fsm, class Evt> static bool peer_link_down(Evt const& e, Fsm& fsm) {
        auto const present = peer_present(e, fsm);
        return present.has_value() and not present.value();
    }
};
struct Lumissil : public CheckLink {
    template <class Fsm, class Evt> bool is_link_status_message(Evt const& e, Fsm&) {
        const auto mmtype = e.payload.get_mmtype();
        return mmtype == (defs::lumissil::MMTYPE_NSCM_GET_D_LINK_STATUS | defs::MMTYPE_MODE_CNF);
    }

    template <class Fsm, class Evt> bool link_status_cnf(Evt const& e, Fsm& fsm) {
        if (require_peer(fsm)) {
            return peer_link_up(e, fsm);
        }
        if (not is_link_status_message(e, fsm)) {
            return false;
        }
        auto const link_status_msg = e.payload.template payload_as<messages::lumissil::nscm_get_d_link_status_cnf>();
        return link_status_msg.has_value() && (link_status_msg->link_status == defs::D_LINK_STATUS_LINKED);
    }

    template <class Fsm, class Evt> bool is_link_status_neg(Evt const& e, Fsm& fsm) {
        if (require_peer(fsm)) {
            return peer_link_down(e, fsm);
        }
        if (not is_link_status_message(e, fsm)) {
            return false;
        }
        auto const link_status_msg = e.payload.template payload_as<messages::lumissil::nscm_get_d_link_status_cnf>();
        return link_status_msg.has_value() && (link_status_msg->link_status != defs::D_LINK_STATUS_LINKED);
    }

    template <class Fsm> void link_status_req(Fsm& fsm) {
        if (require_peer(fsm)) {
            nw_stats_req(fsm);
            return;
        }
        messages::lumissil::nscm_get_d_link_status_req link_status_req{};
        if (not fsm.ctx->send_slac_message(fsm.ctx->slac_config.plc_peer_mac, link_status_req)) {
            fsm.ctx->log_warn("Failed to send CM_GET_D_LINK_STATUS.REQ to SLAC peer");
        }
    }
    template <class Event, class Fsm> void on_entry(Event const& e, Fsm& fsm) {
        CheckLink::on_entry(e, fsm);
    }
};
struct Qualcomm : public CheckLink {
    template <class Fsm, class Evt> bool is_link_status_message(Evt const& e, Fsm&) {
        const auto mmtype = e.payload.get_mmtype();
        return mmtype == (defs::qualcomm::MMTYPE_LINK_STATUS | defs::MMTYPE_MODE_CNF);
    }

    template <class Fsm, class Evt> bool link_status_cnf(Evt const& e, Fsm& fsm) {
        if (require_peer(fsm)) {
            return peer_link_up(e, fsm);
        }
        if (not is_link_status_message(e, fsm)) {
            return false;
        }
        auto const link_status_msg = e.payload.template payload_as<messages::qualcomm::link_status_cnf>();
        return link_status_msg.has_value() && (link_status_msg->link_status == defs::D_LINK_STATUS_LINKED);
    }

    template <class Fsm, class Evt> bool is_link_status_neg(Evt const& e, Fsm& fsm) {
        if (require_peer(fsm)) {
            return peer_link_down(e, fsm);
        }
        if (not is_link_status_message(e, fsm)) {
            return false;
        }
        auto const link_status_msg = e.payload.template payload_as<messages::qualcomm::link_status_cnf>();
        return link_status_msg.has_value() && (link_status_msg->link_status != defs::D_LINK_STATUS_LINKED);
    }

    template <class Fsm> void link_status_req(Fsm& fsm) {
        if (require_peer(fsm)) {
            nw_stats_req(fsm);
            return;
        }
        messages::qualcomm::link_status_req link_status_req{};
        if (not fsm.ctx->send_slac_message(fsm.ctx->slac_config.plc_peer_mac, link_status_req)) {
            fsm.ctx->log_warn("Failed to send LINK_STATUS.REQ to SLAC peer");
        }
    }
    template <class Event, class Fsm> void on_entry(Event const& e, Fsm& fsm) {
        CheckLink::on_entry(e, fsm);
    }
};

} // namespace everest::lib::slac::msm
