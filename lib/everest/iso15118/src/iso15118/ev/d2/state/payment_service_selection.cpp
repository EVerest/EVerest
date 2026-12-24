// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include <iso15118/ev/d2/state/payment_service_selection.hpp>

#include <algorithm>

#include <iso15118/detail/helper.hpp>
#include <iso15118/ev/d2/state/authorization.hpp>
#include <iso15118/ev/d2/state/certificate_installation.hpp>
#include <iso15118/ev/d2/state/payment_details.hpp>
#include <iso15118/ev/d2/state/service_detail.hpp>
#include <iso15118/ev/detail/d2/context_helper.hpp>
#include <iso15118/ev/detail/d2/state/payment_service_selection.hpp>
#include <iso15118/message_2/service_detail.hpp>

namespace iso15118::ev::d2::state {

namespace payment_service_selection {

message_2::PaymentServiceSelectionRequest create_request(uint16_t charge_service_id, dt::PaymentOption payment_option,
                                                         bool add_certificate_service) {
    message_2::PaymentServiceSelectionRequest req;
    req.selected_payment_option = payment_option;
    req.selected_service_list.push_back(dt::SelectedService{charge_service_id, std::nullopt});
    if (add_certificate_service) {
        req.selected_service_list.push_back(dt::SelectedService{dt::CERTIFICATE_SERVICE_ID, 1});
    }
    return req;
}

} // namespace payment_service_selection

std::optional<config::Payment> select_payment(const std::vector<config::Payment>& preferred,
                                              const message_2::datatypes::PaymentOptionList& offered,
                                              const ContractAvailability& contract) {
    const bool usable_contract =
        (contract.secure_transport || contract.allow_insecure_pnc) && (contract.has_contract || contract.can_install);
    for (auto payment : preferred) {
        if ((payment == config::Payment::ExternalPayment || usable_contract) &&
            std::find(offered.begin(), offered.end(), payment) != offered.end()) {
            return payment;
        }
    }
    return std::nullopt;
}

namespace {

bool has_contract(const PnCConfig& pnc) {
    return pnc.contract && !pnc.contract->cert_der.empty() && !pnc.contract->key_pem.empty() &&
           !pnc.contract->emaid.empty();
}

ContractAvailability contract_availability(const Context& ctx, bool installation_offered) {
    const auto& params = ctx.params();
    const auto& pnc = params.pnc;
    return {params.secure_transport, pnc.allow_insecure_pnc, has_contract(pnc),
            installation_offered && !pnc.oem_prov_cert_der.empty() && !pnc.oem_prov_key_pem.empty(),
            pnc.force_cert_install};
}

std::optional<config::Payment> select_payment(const Context& ctx, const ContractAvailability& availability) {
    const auto& params = ctx.params();
    const auto& pnc = params.pnc;
    const auto& offered = ctx.evse_info.payment_options;
    const bool contract_transport = availability.secure_transport || availability.allow_insecure_pnc;
    if (params.test_contract_on_eim_offer && offered.size() == 1 &&
        offered.front() == config::Payment::ExternalPayment) {
        if (contract_transport)
            return config::Payment::Contract;
        logf_warning("unoffered_payment needs TLS or allow_insecure_pnc");
    }
    if (pnc.enforce_contract && contract_transport) {
        return config::Payment::Contract;
    }
    return select_payment(params.preferences.payment, ctx.evse_info.payment_options, availability);
}

} // namespace

BasePointerType to_service_detail_or_payment_selection(Context& ctx) {
    ctx.feedback.selection_phase(config::Phase::Payment2);
    const auto availability = contract_availability(ctx, ctx.evse_info.certificate_service_offered);
    if (availability.requires_installation() && select_payment(ctx, availability) == config::Payment::Contract) {
        message_2::ServiceDetailRequest req{};
        req.service_id = dt::CERTIFICATE_SERVICE_ID;
        ctx.send_request(req);
        return ctx.create_state<ServiceDetail>();
    }
    return to_payment_service_selection(ctx);
}

BasePointerType to_payment_service_selection(Context& ctx) {
    const auto availability = contract_availability(ctx, ctx.evse_info.certificate_installation_offered);
    const auto option = select_payment(ctx, availability);
    if (!option) {
        ctx.feedback.no_match({config::Mismatch::NoCommonPayment, ProtocolId::ISO15118_2});
        logf_error("No common usable payment option; stopping the session");
        return to_session_stop(ctx, session::StopReason::EvStop);
    }
    ctx.pnc.contract_selected = option == config::Payment::Contract;
    const bool install = ctx.pnc.contract_selected && availability.requires_installation();
    ctx.send_request(
        payment_service_selection::create_request(ctx.evse_info.selected_charge_service_id, *option, install));
    return ctx.create_state<PaymentServiceSelection>(install);
}

void PaymentServiceSelection::enter() {
    logf_debug("Enter state: PaymentServiceSelection (ISO 15118-2)");
}

Result PaymentServiceSelection::feed(Event ev) {
    if (ev != Event::V2GTP_MESSAGE) {
        return Result::ignored();
    }

    const auto variant = m_ctx.pull_response();
    if (expect_response<message_2::PaymentServiceSelectionResponse>(m_ctx, *variant) == nullptr) {
        return Result::stopping();
    }

    const auto service = is_dc_mode(m_ctx.params().energy_transfer_mode) ? config::Service::DC : config::Service::AC;
    const auto payment = m_ctx.pnc.contract_selected ? config::Payment::Contract : config::Payment::ExternalPayment;
    config::Selection selection{ProtocolId::ISO15118_2, service, payment};
    if (service == config::Service::AC)
        selection.ac_phases = m_ctx.params().energy_transfer_mode == config::TransferMode::AC_single_phase_core ? 1 : 3;
    m_ctx.feedback.selected(selection);
    if (auto stop = stop_before_start(m_ctx)) {
        return std::move(*stop);
    }

    if (not m_ctx.pnc.contract_selected) {
        return to_authorization(m_ctx);
    }

    if (m_install) {
        return to_certificate_installation(m_ctx);
    }

    // Pre-installed contract: seed the runtime PnC state from the config.
    const auto& cfg = m_ctx.params().pnc;
    if (not cfg.contract.has_value()) {
        // enforce_contract only: the SECC is expected to reject the empty PaymentDetailsReq.
        logf_warning("Contract enforced without a contract certificate; sending empty PaymentDetails material");
    }
    m_ctx.pnc.contract = cfg.contract;
    return to_payment_details(m_ctx);
}

} // namespace iso15118::ev::d2::state
