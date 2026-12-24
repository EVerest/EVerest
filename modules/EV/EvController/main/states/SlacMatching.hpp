// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include "../StateBase.hpp"

namespace module {

class SlacMatching final : public StateBase {
public:
    explicit SlacMatching(FsmContext& ctx);
    SlacMatching(FsmContext& ctx, std::chrono::seconds deadline) : StateBase(ctx), m_deadline(deadline) {
    }

    void enter() override;
    StateId get_id() const override {
        return StateId::SlacMatching;
    }

protected:
    Result on_event(EventType ev) override;

private:
    void start_matching();
    std::chrono::seconds m_deadline;
    bool m_failed{false};
    bool m_waiting_lock{false};
    bool m_wake_pulse{false};
    // The provider reported MATCHING since the last trigger, so its next
    // UNMATCHED is a failed match rather than the echo of a reset.
    bool m_matching_seen{false};
    // The pilot is B, C or D, where [V2G3-A09-123] allows matching again.
    bool m_pilot_allows_matching{true};
    // A match failed while the pilot did not allow another; retry on its return.
    bool m_retry_pending{false};
};

StateBase::Result begin_matching(FsmContext& ctx);

} // namespace module
