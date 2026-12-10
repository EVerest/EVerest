// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <iso15118/ev/d2/context.hpp>
#include <iso15118/ev/d2/states.hpp>

namespace iso15118::ev::d2::state {

struct ContractAvailability {
    bool secure_transport;
    bool allow_insecure_pnc;
    bool has_contract;
    bool can_install;
    bool force_install;

    bool requires_installation() const {
        return can_install && (!has_contract || force_install);
    }
};

std::optional<config::Payment> select_payment(const std::vector<config::Payment>& preferred,
                                              const message_2::datatypes::PaymentOptionList& offered,
                                              const ContractAvailability& contract);

// Selects Contract (Plug & Charge) or ExternalPayment (EIM) together with the discovered ChargeService.
struct PaymentServiceSelection : public StateBase {
    PaymentServiceSelection(Context& ctx, bool install = false) :
        StateBase(ctx, StateID::PaymentServiceSelection), m_install(install) {
    }

    void enter() final;
    Result feed(Event) final;

private:
    bool m_install;
};

// Requests certificate service details when installation is needed; otherwise selects payment.
BasePointerType to_service_detail_or_payment_selection(Context& ctx);

// Sends PaymentServiceSelectionReq, or SessionStopReq if no offered payment option is usable, and
// creates the state awaiting the response.
BasePointerType to_payment_service_selection(Context& ctx);

} // namespace iso15118::ev::d2::state
