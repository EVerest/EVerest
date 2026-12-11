// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include "stubs/v2_chargepoint_stub.hpp"

#include <ModuleAdapterStub.hpp>
#include <v16_chargepoint.hpp>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <string>

namespace {

using namespace ocpp_multi;
using testing::_;
using testing::MockFunction;

// expose the protected test seam
struct TestChargePointV16 : public ChargePointV16 {
    using ChargePointV16::ChargePointV16;
    using ChargePointV16::dispatch_notify_info;
    using ChargePointV16::set_connector_mapping;
};

MATCHER_P(InfoEq, expected, "") {
    return arg.get() == expected;
}

class ChargePointV16NotifyInfo : public testing::Test {
protected:
    module::stub::QuietModuleAdapterStub m_adapter;
    Requirement m_requirement{"ocpp", 0};
    evse_securityIntf m_security{&m_adapter, m_requirement, "security", std::nullopt};
    testing::NiceMock<stubs::GenericChargePointCallbacksMock> m_callbacks;
    TestChargePointV16 m_chargepoint{m_callbacks, m_security};
    testing::StrictMock<MockFunction<void(std::int32_t, const ocpp::CiString<50>&)>> m_send;

    void SetUp() override {
        // EVSE 1 has one connector, EVSE 2 has two
        m_chargepoint.set_connector_mapping({{1, {{1, 1}}}, {2, {{1, 2}, {2, 3}}}});
    }

    static types::ocpp::NotifyInfoRequest request_for(const std::optional<std::int32_t>& evse_id = std::nullopt,
                                                      const std::optional<std::int32_t>& connector_id = std::nullopt) {
        types::ocpp::NotifyInfoRequest request;
        request.info = "maintenance at 10pm";
        request.evse_id = evse_id;
        request.connector_id = connector_id;
        return request;
    }

    void dispatch(const types::ocpp::NotifyInfoRequest& request) {
        m_chargepoint.dispatch_notify_info(request, m_send.AsStdFunction());
    }
};

TEST_F(ChargePointV16NotifyInfo, WithoutEvseAddressesConnectorZero) {
    EXPECT_CALL(m_send, Call(0, InfoEq("maintenance at 10pm")));
    dispatch(request_for());
}

TEST_F(ChargePointV16NotifyInfo, EvseAddressesTheConnectorWithItsId) {
    EXPECT_CALL(m_send, Call(2, _));
    dispatch(request_for(2));
}

TEST_F(ChargePointV16NotifyInfo, ConnectorOfAnEvseAddressesTheConnectorWithTheIdOfTheEvse) {
    EXPECT_CALL(m_send, Call(2, _));
    dispatch(request_for(2, 2));
}

TEST_F(ChargePointV16NotifyInfo, UnknownAddressingIsIgnored) {
    for (const auto& request :
         {request_for(3), request_for(0), request_for(1, 2), request_for(2, 0), request_for(std::nullopt, 1)}) {
        dispatch(request);
    }
}

TEST_F(ChargePointV16NotifyInfo, TextIsTruncatedToFiftyCharacters) {
    auto request = request_for(1);
    request.info = std::string(49, 'a') + "bc";

    EXPECT_CALL(m_send, Call(1, InfoEq(std::string(49, 'a') + "b")));
    dispatch(request);
}

TEST_F(ChargePointV16NotifyInfo, TextIsNotCutInsideACharacter) {
    auto request = request_for(1);
    request.info = std::string(49, 'a') + "\u00fc";

    EXPECT_CALL(m_send, Call(1, InfoEq(std::string(49, 'a'))));
    dispatch(request);
}

TEST_F(ChargePointV16NotifyInfo, ThrowsWhenNotConfigured) {
    EXPECT_THROW(m_chargepoint.on_notify_info(request_for(), 1), GenericChargePointInterface::NotConfigured);
}

} // namespace
