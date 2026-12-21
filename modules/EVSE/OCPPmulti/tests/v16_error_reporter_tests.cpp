// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

// Pins when, on which connector and as what the OCPP 1.6 chargepoint reports errors to libocpp: the causes of
// evse_manager/Inoperative as faults for as long as it is active, and held errors.

#include "v16_error_test_helpers.hpp"

#include <everest/ocpp_module_common/custom_error_mapping.hpp>
#include <everest/ocpp_module_common/error_mapping.hpp>
#include <v16_error_reporter.hpp>

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <chrono>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace {

using namespace ocpp_multi;
using namespace v16_error_test;
using namespace std::chrono_literals;
using testing::ElementsAre;
using testing::IsEmpty;
using testing::Return;

constexpr auto NO_HOLD = 0ms;
// never elapses on its own within a test
constexpr auto HOLD = std::chrono::milliseconds(1h);

Everest::error::Error error_of(const std::string& uuid, std::string_view type, const std::string& sub_type = {},
                               const std::optional<Mapping>& mapping = Mapping(1, 1)) {
    auto error = make_error(type, "msg of " + uuid, sub_type, ImplementationIdentifier("bsp_1", "main", mapping));
    error.uuid = Everest::error::UUID(uuid);
    return error;
}

Everest::error::Error with_trigger_value(Everest::error::Error error, const std::string& value) {
    error.trigger_value = Everest::error::TriggerValue{value};
    return error;
}

Everest::error::Error inoperative_of(const std::string& uuid, const std::vector<std::string>& causes,
                                     const std::string& first_cause_type = "ac_rcd/MREC2GroundFailure") {
    auto error = make_error("evse_manager/Inoperative", first_cause_type, {},
                            ImplementationIdentifier("evse_manager_1", "evse", Mapping(1)), "inoperative", "EVerest");
    error.uuid = Everest::error::UUID(uuid);
    for (const auto& cause : causes) {
        error.caused_by.emplace_back(cause);
    }
    return error;
}

class V16ErrorReporterTest : public testing::Test {
protected:
    // one line per call into libocpp
    std::vector<std::string> m_calls;
    // a trigger value is reported in info, as a custom mapping entry with ${trigger_value} does
    V16ErrorReporter m_reporter{[](const Everest::error::Error& error) {
                                    auto info = ocpp_module_common::to_v16_error_info(error);
                                    if (error.trigger_value.has_value()) {
                                        info.info = ocpp::CiString<50>(error.trigger_value->text_repr,
                                                                       ocpp::StringTooLarge::Truncate);
                                    }
                                    return info;
                                },
                                [](const Everest::error::Error& error) {
                                    auto info = ocpp_module_common::to_v16_error_info(error);
                                    auto text = "caused_by:" + error.type;
                                    if (error.trigger_value.has_value()) {
                                        text += " " + error.trigger_value->text_repr;
                                    }
                                    info.info = ocpp::CiString<50>(text, ocpp::StringTooLarge::Truncate);
                                    return info;
                                }};

    V16ErrorReporter::raised_t m_raised = [this](std::int32_t evse_id, const ocpp::v16::ErrorInfo& info) {
        m_calls.push_back(std::string(info.is_fault ? "fault " : "error ") + std::to_string(evse_id) + " " + info.uuid +
                          " " + ocpp::v16::conversions::charge_point_error_code_to_string(info.error_code) + " " +
                          opt_str(info.vendor_error_code) + " " + opt_str(info.info));
    };
    V16ErrorReporter::raised_t m_updated = [this](std::int32_t evse_id, const ocpp::v16::ErrorInfo& info) {
        m_calls.push_back("updated " + std::to_string(evse_id) + " " + info.uuid + " " +
                          ocpp::v16::conversions::charge_point_error_code_to_string(info.error_code) + " " +
                          opt_str(info.vendor_error_code) + " " + opt_str(info.info));
    };
    V16ErrorReporter::cleared_t m_cleared = [this](std::int32_t evse_id, const std::string& uuid) {
        m_calls.push_back("cleared " + std::to_string(evse_id) + " " + uuid);
    };

    void raise(const Everest::error::Error& error, std::chrono::milliseconds hold_time = NO_HOLD,
               std::int32_t evse_id = 1) {
        m_reporter.raise(evse_id, error, {true, hold_time}, m_raised, m_cleared);
    }

    void raise_by_default(const Everest::error::Error& error) {
        m_reporter.raise(1, error, {}, m_raised, m_cleared);
    }

    void update(const Everest::error::Error& error, std::chrono::milliseconds hold_time = NO_HOLD,
                std::int32_t evse_id = 1) {
        m_reporter.update(evse_id, error, {true, hold_time}, m_raised, m_updated, m_cleared);
    }

    void update_by_default(const Everest::error::Error& error) {
        m_reporter.update(1, error, {}, m_raised, m_updated, m_cleared);
    }

    void clear(const Everest::error::Error& error, std::int32_t evse_id = 1,
               std::chrono::milliseconds hold_time = NO_HOLD) {
        m_reporter.clear(evse_id, error, {true, hold_time}, m_raised, m_cleared);
    }

    void let_hold_time_pass() {
        m_reporter.report_due(std::chrono::steady_clock::now() + 2 * HOLD);
    }

    std::vector<std::string> take_calls() {
        return std::exchange(m_calls, {});
    }
};

const std::string GROUND_FAULT = "fault 1 rcd/faulted/1 GroundFailure CX002 caused_by:ac_rcd/MREC2GroundFailure";
const std::string FAN_FAULT =
    "fault 1 fan/faulted/1 OtherError VendorError/Fan caused_by:evse_board_support/VendorError";
const std::string INOPERATIVE_ITSELF = "fault 1 inop OtherError inoperative caused_by:ac_rcd/MREC2GroundFailure";

TEST_F(V16ErrorReporterTest, ErrorIsReportedImmediatelyWithoutHoldTime) {
    raise(error_of("warn", "evse_board_support/VendorWarning", "fan"));
    EXPECT_THAT(take_calls(), ElementsAre("error 1 warn OtherError VendorWarning/fan bsp_1->main"));
}

TEST_F(V16ErrorReporterTest, InoperativeWithoutKnownCauseIsReportedItself) {
    raise(inoperative_of("inop", {"rcd"}));
    EXPECT_THAT(take_calls(), ElementsAre(INOPERATIVE_ITSELF));

    clear(inoperative_of("inop", {"rcd"}));
    EXPECT_THAT(take_calls(), ElementsAre("cleared 1 inop"));
}

// an evse_manager implementation that does not name its causes
TEST_F(V16ErrorReporterTest, InoperativeThatNamesNoCauseIsNotHeld) {
    raise(inoperative_of("inop", {}), HOLD);
    EXPECT_THAT(take_calls(), ElementsAre(INOPERATIVE_ITSELF));
}

TEST_F(V16ErrorReporterTest, HeldCauseIsOnlyReportedAsFault) {
    raise(error_of("rcd", "ac_rcd/MREC2GroundFailure"), HOLD);
    EXPECT_THAT(take_calls(), IsEmpty());

    raise(inoperative_of("inop", {"rcd"}), HOLD);
    EXPECT_THAT(take_calls(), ElementsAre(GROUND_FAULT));

    let_hold_time_pass();
    EXPECT_THAT(take_calls(), IsEmpty());
}

TEST_F(V16ErrorReporterTest, CauseReportedBeforeInoperativeIsReportedAgainAsFault) {
    raise(error_of("rcd", "ac_rcd/MREC2GroundFailure"));
    EXPECT_THAT(take_calls(), ElementsAre("error 1 rcd GroundFailure CX002 msg of rcd"));

    raise(inoperative_of("inop", {"rcd"}));
    EXPECT_THAT(take_calls(), ElementsAre(GROUND_FAULT));
}

TEST_F(V16ErrorReporterTest, FaultEndsWhenInoperativeIsClearedNotWhenItsCauseIs) {
    raise(error_of("rcd", "ac_rcd/MREC2GroundFailure"));
    raise(inoperative_of("inop", {"rcd"}));
    take_calls();

    clear(error_of("rcd", "ac_rcd/MREC2GroundFailure"));
    EXPECT_THAT(take_calls(), ElementsAre("cleared 1 rcd"));

    clear(inoperative_of("inop", {"rcd"}));
    EXPECT_THAT(take_calls(), ElementsAre("cleared 1 rcd/faulted/1"));
}

TEST_F(V16ErrorReporterTest, EveryCauseIsReportedAsFaultInTheOrderTheyAreNamed) {
    raise(error_of("rcd", "ac_rcd/MREC2GroundFailure"), HOLD);
    raise(error_of("fan", "evse_board_support/VendorError", "Fan"), HOLD);

    raise(inoperative_of("inop", {"fan", "rcd"}), HOLD);
    EXPECT_THAT(take_calls(), ElementsAre(FAN_FAULT, GROUND_FAULT));
}

TEST_F(V16ErrorReporterTest, HeldErrorsThatAreNoCauseAreAllReportedInOrder) {
    raise(error_of("warn-1", "evse_board_support/VendorWarning", "a"), HOLD);
    raise(error_of("warn-2", "evse_board_support/VendorWarning", "b"), HOLD);
    raise(error_of("rcd", "ac_rcd/MREC2GroundFailure"), HOLD);
    raise(inoperative_of("inop", {"rcd"}), HOLD);
    EXPECT_THAT(take_calls(), ElementsAre(GROUND_FAULT));

    let_hold_time_pass();
    EXPECT_THAT(take_calls(), ElementsAre("error 1 warn-1 OtherError VendorWarning/a bsp_1->main",
                                          "error 1 warn-2 OtherError VendorWarning/b bsp_1->main"));
}

TEST_F(V16ErrorReporterTest, HeldErrorThatIsClearedIsReportedAndClearedWhenItsHoldTimeHasPassed) {
    const auto warning = error_of("warn", "evse_board_support/VendorWarning", "fan");
    raise(warning, HOLD);
    clear(warning);
    EXPECT_THAT(take_calls(), IsEmpty());

    let_hold_time_pass();
    EXPECT_THAT(take_calls(), ElementsAre("error 1 warn OtherError VendorWarning/fan bsp_1->main", "cleared 1 warn"));
}

// an error that lasts shorter than the EvseManager takes to raise evse_manager/Inoperative
TEST_F(V16ErrorReporterTest, HeldErrorThatIsClearedBeforeInoperativeNamesItIsStillTheFault) {
    const auto rcd = error_of("rcd", "ac_rcd/MREC2GroundFailure");
    raise(rcd, HOLD);
    clear(rcd);
    raise(inoperative_of("inop", {"rcd"}), HOLD);
    EXPECT_THAT(take_calls(), ElementsAre(GROUND_FAULT));

    clear(inoperative_of("inop", {"rcd"}));
    EXPECT_THAT(take_calls(), ElementsAre("cleared 1 rcd/faulted/1"));

    let_hold_time_pass();
    EXPECT_THAT(take_calls(), IsEmpty());
}

TEST_F(V16ErrorReporterTest, HeldErrorThatIsClearedIsNotReportedAfterAReset) {
    const auto warning = error_of("warn", "evse_board_support/VendorWarning", "fan");
    raise(warning, HOLD);
    clear(warning);
    m_reporter.reset();

    let_hold_time_pass();
    m_reporter.replay({true}, m_raised);
    EXPECT_THAT(take_calls(), IsEmpty());
}

// EvseManager updates evse_manager/Inoperative when its causes change
TEST_F(V16ErrorReporterTest, CauseNamedByAnUpdateOfInoperativeBecomesAFault) {
    raise(error_of("rcd", "ac_rcd/MREC2GroundFailure"), HOLD);
    raise(inoperative_of("inop", {"rcd"}), HOLD);
    take_calls();

    raise(error_of("fan", "evse_board_support/VendorError", "Fan"), HOLD);
    update(inoperative_of("inop", {"rcd", "fan"}), HOLD);
    EXPECT_THAT(take_calls(), ElementsAre(FAN_FAULT));

    let_hold_time_pass();
    EXPECT_THAT(take_calls(), IsEmpty());
}

TEST_F(V16ErrorReporterTest, FaultOfACauseAnUpdateOfInoperativeNoLongerNamesEnds) {
    raise(error_of("rcd", "ac_rcd/MREC2GroundFailure"), HOLD);
    raise(error_of("fan", "evse_board_support/VendorError", "Fan"), HOLD);
    raise(inoperative_of("inop", {"rcd", "fan"}), HOLD);
    take_calls();

    clear(error_of("rcd", "ac_rcd/MREC2GroundFailure"));
    EXPECT_THAT(take_calls(), IsEmpty());
    update(inoperative_of("inop", {"fan"}), HOLD);
    EXPECT_THAT(take_calls(), ElementsAre("cleared 1 rcd/faulted/1"));
}

// with two causes cleared at once, the EvseManager still updates evse_manager/Inoperative to the second while it
// handles the clear of the first
TEST_F(V16ErrorReporterTest, FaultIsKeptWhenAnUpdateOfInoperativeNamesAClearedCause) {
    raise(error_of("rcd", "ac_rcd/MREC2GroundFailure"), HOLD);
    raise(error_of("fan", "evse_board_support/VendorError", "Fan"), HOLD);
    raise(inoperative_of("inop", {"rcd", "fan"}), HOLD);
    take_calls();

    clear(error_of("rcd", "ac_rcd/MREC2GroundFailure"));
    clear(error_of("fan", "evse_board_support/VendorError", "Fan"));
    update(inoperative_of("inop", {"fan"}), HOLD);
    EXPECT_THAT(take_calls(), ElementsAre("cleared 1 rcd/faulted/1"));

    clear(inoperative_of("inop", {"fan"}));
    EXPECT_THAT(take_calls(), ElementsAre("cleared 1 fan/faulted/1"));
}

// the cause is raised and cleared so fast that it is gone when evse_manager/Inoperative arrives
TEST_F(V16ErrorReporterTest, InoperativeThatNamesAClearedCauseIsReportedItself) {
    const auto cause = error_of("rcd", "ac_rcd/MREC2GroundFailure");
    raise(cause);
    clear(cause);
    take_calls();

    raise(inoperative_of("inop", {"rcd"}));
    EXPECT_THAT(take_calls(), ElementsAre(INOPERATIVE_ITSELF));
}

TEST_F(V16ErrorReporterTest, InoperativeReportedItselfStaysTheFaultWhenAnUpdateNamesNoKnownCause) {
    raise(inoperative_of("inop", {"rcd"}));
    take_calls();

    update(inoperative_of("inop", {"rcd", "fan"}), HOLD);
    EXPECT_THAT(take_calls(), IsEmpty());

    clear(inoperative_of("inop", {"rcd", "fan"}));
    EXPECT_THAT(take_calls(), ElementsAre("cleared 1 inop"));
}

TEST_F(V16ErrorReporterTest, HeldInoperativeIsDroppedWhenAnUpdateNamesAKnownCause) {
    raise(error_of("rcd", "ac_rcd/MREC2GroundFailure"), HOLD);
    raise(inoperative_of("inop", {"fan"}), HOLD);
    EXPECT_THAT(take_calls(), IsEmpty());

    update(inoperative_of("inop", {"fan", "rcd"}), HOLD);
    EXPECT_THAT(take_calls(), ElementsAre(GROUND_FAULT));

    let_hold_time_pass();
    EXPECT_THAT(take_calls(), IsEmpty());
}

TEST_F(V16ErrorReporterTest, UpdateOfAReportedErrorWithChangedFieldsIsReported) {
    raise(with_trigger_value(error_of("warn", "evse_board_support/VendorWarning", "fan"), "1"));
    take_calls();

    update(with_trigger_value(error_of("warn", "evse_board_support/VendorWarning", "fan"), "2"));
    EXPECT_THAT(take_calls(), ElementsAre("updated 1 warn OtherError VendorWarning/fan 2"));

    clear(error_of("warn", "evse_board_support/VendorWarning", "fan"));
    EXPECT_THAT(take_calls(), ElementsAre("cleared 1 warn"));
}

TEST_F(V16ErrorReporterTest, UpdateOfAReportedErrorWithUnchangedFieldsIsNotReported) {
    raise(with_trigger_value(error_of("warn", "evse_board_support/VendorWarning", "fan"), "1"));
    take_calls();

    auto update_of_unreported_fields =
        with_trigger_value(error_of("warn", "evse_board_support/VendorWarning", "fan"), "1");
    update_of_unreported_fields.description = "another description";
    update(update_of_unreported_fields);
    EXPECT_THAT(take_calls(), IsEmpty());
}

TEST_F(V16ErrorReporterTest, UpdateOfAHeldErrorIsReportedWithItsNewFieldsWhenItsHoldTimeHasPassed) {
    raise(with_trigger_value(error_of("warn", "evse_board_support/VendorWarning", "fan"), "1"), HOLD);
    update(with_trigger_value(error_of("warn", "evse_board_support/VendorWarning", "fan"), "2"), HOLD);
    EXPECT_THAT(take_calls(), IsEmpty());

    let_hold_time_pass();
    EXPECT_THAT(take_calls(), ElementsAre("error 1 warn OtherError VendorWarning/fan 2"));
}

TEST_F(V16ErrorReporterTest, UpdateOfACauseReportedAsFaultUpdatesTheFault) {
    raise(with_trigger_value(error_of("rcd", "ac_rcd/MREC2GroundFailure"), "30 mA"), HOLD);
    raise(inoperative_of("inop", {"rcd"}), HOLD);
    EXPECT_THAT(take_calls(),
                ElementsAre("fault 1 rcd/faulted/1 GroundFailure CX002 caused_by:ac_rcd/MREC2GroundFailure 30 mA"));

    update(with_trigger_value(error_of("rcd", "ac_rcd/MREC2GroundFailure"), "40 mA"), HOLD);
    EXPECT_THAT(take_calls(),
                ElementsAre("updated 1 rcd/faulted/1 GroundFailure CX002 caused_by:ac_rcd/MREC2GroundFailure 40 mA"));

    let_hold_time_pass();
    EXPECT_THAT(take_calls(), IsEmpty());
}

TEST_F(V16ErrorReporterTest, HeldInoperativeIsDroppedWhenItsCauseArrives) {
    raise(inoperative_of("inop", {"rcd"}), HOLD);
    EXPECT_THAT(take_calls(), IsEmpty());

    raise(error_of("rcd", "ac_rcd/MREC2GroundFailure"), HOLD);
    EXPECT_THAT(take_calls(), ElementsAre(GROUND_FAULT));

    let_hold_time_pass();
    EXPECT_THAT(take_calls(), IsEmpty());

    clear(error_of("rcd", "ac_rcd/MREC2GroundFailure"));
    EXPECT_THAT(take_calls(), IsEmpty());
    clear(inoperative_of("inop", {"rcd"}));
    EXPECT_THAT(take_calls(), ElementsAre("cleared 1 rcd/faulted/1"));
}

// the cause was raised before the module subscribed to it
TEST_F(V16ErrorReporterTest, HeldInoperativeIsReportedItselfIfNoCauseArrives) {
    raise(inoperative_of("inop", {"rcd"}), HOLD);
    let_hold_time_pass();
    EXPECT_THAT(take_calls(), ElementsAre(INOPERATIVE_ITSELF));

    clear(inoperative_of("inop", {"rcd"}));
    let_hold_time_pass();
    EXPECT_THAT(take_calls(), ElementsAre("cleared 1 inop"));
}

TEST_F(V16ErrorReporterTest, ClearingAHeldInoperativeReportsItFirst) {
    raise(inoperative_of("inop", {"rcd"}), HOLD);
    clear(inoperative_of("inop", {"rcd"}));
    EXPECT_THAT(take_calls(), ElementsAre(INOPERATIVE_ITSELF, "cleared 1 inop"));
}

TEST_F(V16ErrorReporterTest, CauseArrivingAfterAReportedInoperativeReplacesItAsFault) {
    raise(inoperative_of("inop", {"rcd"}));
    take_calls();

    raise(error_of("rcd", "ac_rcd/MREC2GroundFailure"));
    EXPECT_THAT(take_calls(), ElementsAre(GROUND_FAULT, "cleared 1 inop"));
}

TEST_F(V16ErrorReporterTest, CauseThatOutlivesInoperativeIsReportedAsAnError) {
    raise(inoperative_of("inop", {"rcd"}));
    raise(error_of("rcd", "ac_rcd/MREC2GroundFailure"));
    take_calls();

    clear(inoperative_of("inop", {"rcd"}));
    let_hold_time_pass();
    EXPECT_THAT(take_calls(), ElementsAre("cleared 1 rcd/faulted/1", "error 1 rcd GroundFailure CX002 msg of rcd"));

    clear(error_of("rcd", "ac_rcd/MREC2GroundFailure"));
    EXPECT_THAT(take_calls(), ElementsAre("cleared 1 rcd"));
}

TEST_F(V16ErrorReporterTest, ErrorOfTheSameTypeThatIsNotNamedIsNoCause) {
    raise(error_of("rcd", "ac_rcd/MREC2GroundFailure"), HOLD);
    raise(error_of("rcd-2", "ac_rcd/MREC2GroundFailure", {}, Mapping(2, 1)), HOLD, 2);

    raise(inoperative_of("inop", {"rcd"}), HOLD);
    EXPECT_THAT(take_calls(), ElementsAre(GROUND_FAULT));

    let_hold_time_pass();
    EXPECT_THAT(take_calls(), ElementsAre("error 2 rcd-2 GroundFailure CX002 msg of rcd-2"));
}

// a module without a mapping is reported on connector 0, the fault on the connector of the EvseManager
TEST_F(V16ErrorReporterTest, CauseWithoutMappingIsAFaultOnTheConnectorOfInoperative) {
    const auto cause = error_of("rcd", "ac_rcd/MREC2GroundFailure", {}, std::nullopt);
    raise(cause, NO_HOLD, 0);
    raise(inoperative_of("inop", {"rcd"}));
    EXPECT_THAT(take_calls(), ElementsAre("error 0 rcd GroundFailure CX002 msg of rcd", GROUND_FAULT));

    clear(cause, 0);
    EXPECT_THAT(take_calls(), ElementsAre("cleared 0 rcd"));
}

// one error can make several EVSEs inoperative
TEST_F(V16ErrorReporterTest, CauseOfTwoEvsesIsAFaultOnBoth) {
    const auto cause = error_of("rcd", "ac_rcd/MREC2GroundFailure", {}, std::nullopt);
    raise(cause, HOLD, 0);
    raise(inoperative_of("inop-1", {"rcd"}), HOLD, 1);
    raise(inoperative_of("inop-2", {"rcd"}), HOLD, 2);
    EXPECT_THAT(
        take_calls(),
        ElementsAre(GROUND_FAULT, "fault 2 rcd/faulted/2 GroundFailure CX002 caused_by:ac_rcd/MREC2GroundFailure"));

    clear(inoperative_of("inop-1", {"rcd"}), 1);
    let_hold_time_pass();
    EXPECT_THAT(take_calls(), ElementsAre("cleared 1 rcd/faulted/1"));
}

TEST_F(V16ErrorReporterTest, HeldErrorsAreNotReportedAfterAReset) {
    raise(error_of("warn", "evse_board_support/VendorWarning", "fan"), HOLD);
    m_reporter.reset();

    let_hold_time_pass();
    EXPECT_THAT(take_calls(), IsEmpty());
}

// libocpp forgets its errors when it is started
TEST_F(V16ErrorReporterTest, ReplayReportsTheActiveErrorsAgain) {
    auto cause = error_of("rcd", "ac_rcd/MREC2GroundFailure");
    cause.timestamp -= 2s;
    auto warning = error_of("warn", "evse_board_support/VendorWarning", "fan");
    warning.timestamp -= 1s;
    const auto cleared_warning = error_of("gone", "evse_board_support/VendorWarning", "gone");
    raise(cause);
    raise(warning);
    raise(inoperative_of("inop", {"rcd"}));
    raise(cleared_warning);
    clear(cleared_warning);
    take_calls();

    m_reporter.replay({true}, m_raised);
    EXPECT_THAT(take_calls(), ElementsAre(GROUND_FAULT, "error 1 warn OtherError VendorWarning/fan bsp_1->main"));

    clear(inoperative_of("inop", {"rcd"}));
    let_hold_time_pass();
    EXPECT_THAT(take_calls(), ElementsAre("cleared 1 rcd/faulted/1", "error 1 rcd GroundFailure CX002 msg of rcd"));
}

TEST_F(V16ErrorReporterTest, ReplayReportsHeldErrorsAndInoperativeWithoutKnownCause) {
    raise(error_of("warn", "evse_board_support/VendorWarning", "fan"), HOLD);
    raise(inoperative_of("inop", {"rcd"}));
    take_calls();

    m_reporter.replay({true}, m_raised);
    EXPECT_THAT(take_calls(), ElementsAre(INOPERATIVE_ITSELF, "error 1 warn OtherError VendorWarning/fan bsp_1->main"));

    let_hold_time_pass();
    EXPECT_THAT(take_calls(), IsEmpty());
}

TEST_F(V16ErrorReporterTest, ByDefaultInoperativeItselfIsTheFaultAndItsCauseAnError) {
    const auto rcd = error_of("rcd", "ac_rcd/MREC2GroundFailure");
    raise_by_default(rcd);
    raise_by_default(inoperative_of("inop", {"rcd"}));
    EXPECT_THAT(take_calls(), ElementsAre("error 1 rcd GroundFailure CX002 msg of rcd", INOPERATIVE_ITSELF));

    clear(rcd);
    clear(inoperative_of("inop", {"rcd"}));
    EXPECT_THAT(take_calls(), ElementsAre("cleared 1 rcd", "cleared 1 inop"));
}

TEST_F(V16ErrorReporterTest, ByDefaultInoperativeThatArrivesFirstIsNotReplacedByItsCause) {
    raise_by_default(inoperative_of("inop", {"rcd"}));
    raise_by_default(error_of("rcd", "ac_rcd/MREC2GroundFailure"));
    EXPECT_THAT(take_calls(), ElementsAre(INOPERATIVE_ITSELF, "error 1 rcd GroundFailure CX002 msg of rcd"));
}

TEST_F(V16ErrorReporterTest, ByDefaultAnErrorIsNotHeld) {
    m_reporter.raise(1, error_of("warn", "evse_board_support/VendorWarning", "fan"), {false, HOLD}, m_raised,
                     m_cleared);
    m_reporter.raise(1, inoperative_of("inop", {"rcd"}), {false, HOLD}, m_raised, m_cleared);
    EXPECT_THAT(take_calls(), ElementsAre("error 1 warn OtherError VendorWarning/fan bsp_1->main", INOPERATIVE_ITSELF));
}

// libocpp is not told that evse_manager/Inoperative was cleared, which it would report as resolved
TEST_F(V16ErrorReporterTest, ByDefaultInoperativeIsUpdatedWhenAnUpdateChangesItsFields) {
    raise_by_default(inoperative_of("inop", {"rcd"}));
    take_calls();

    update_by_default(inoperative_of("inop", {"fan"}, "evse_board_support/VendorError"));
    EXPECT_THAT(take_calls(),
                ElementsAre("updated 1 inop OtherError inoperative caused_by:evse_board_support/VendorError"));

    clear(inoperative_of("inop", {"fan"}, "evse_board_support/VendorError"));
    EXPECT_THAT(take_calls(), ElementsAre("cleared 1 inop"));
}

TEST_F(V16ErrorReporterTest, ByDefaultInoperativeIsNotUpdatedWhenAnUpdateKeepsItsFields) {
    raise_by_default(error_of("fan", "evse_board_support/VendorError", "Fan"));
    raise_by_default(inoperative_of("inop", {"rcd"}));
    take_calls();

    update_by_default(inoperative_of("inop", {"rcd", "fan"}));
    EXPECT_THAT(take_calls(), IsEmpty());
}

TEST_F(V16ErrorReporterTest, ByDefaultReplayReportsInoperativeItselfAndItsCause) {
    raise_by_default(error_of("rcd", "ac_rcd/MREC2GroundFailure"));
    raise_by_default(inoperative_of("inop", {"rcd"}));
    take_calls();

    m_reporter.replay({}, m_raised);
    EXPECT_THAT(take_calls(), ElementsAre(INOPERATIVE_ITSELF, "error 1 rcd GroundFailure CX002 msg of rcd"));
}

TEST_F(V16ErrorReporterTest, ByDefaultInoperativeIsReportedWithItsOwnTimestamp) {
    auto inoperative = inoperative_of("inop", {"rcd"});
    inoperative.timestamp -= 1h;
    std::optional<ocpp::DateTime> reported;
    m_reporter.raise(
        1, inoperative, {}, [&reported](std::int32_t, const ocpp::v16::ErrorInfo& info) { reported = info.timestamp; },
        m_cleared);

    ASSERT_TRUE(reported.has_value());
    EXPECT_EQ(reported.value(), ocpp_module_common::to_v16_error_info(inoperative).timestamp);
}

TEST_F(V16ErrorReporterTest, ByDefaultTheReplayedInoperativeIsTheLatestError) {
    auto inoperative = inoperative_of("inop", {"rcd"});
    inoperative.timestamp -= 1h;
    auto later_error = error_of("warn", "evse_board_support/VendorWarning", "fan");
    later_error.timestamp -= 1min;
    raise_by_default(inoperative);
    raise_by_default(later_error);

    std::map<std::string, ocpp::DateTime> reported;
    m_reporter.replay({}, [&reported](std::int32_t, const ocpp::v16::ErrorInfo& info) {
        reported.insert_or_assign(info.uuid, info.timestamp);
    });

    ASSERT_EQ(reported.size(), 2);
    EXPECT_GT(reported.at("inop"), reported.at("warn"));
}

// the EvseManager updates evse_manager/Inoperative whenever the errors that block charging change
TEST_F(V16ErrorReporterTest, HeldInoperativeIsNotHeldLongerWhenItIsUpdated) {
    raise(inoperative_of("inop", {"rcd"}), HOLD);
    update(inoperative_of("inop", {"rcd", "fan"}), 3 * HOLD);
    EXPECT_THAT(take_calls(), IsEmpty());

    let_hold_time_pass();
    EXPECT_THAT(take_calls(), ElementsAre(INOPERATIVE_ITSELF));
}

// the clear of the cause and the update of evse_manager/Inoperative come from two modules, in any order
TEST_F(V16ErrorReporterTest, CauseThatIsNoLongerNamedIsNotReportedIfItIsClearedWithinTheHoldTime) {
    const auto rcd = error_of("rcd", "ac_rcd/MREC2GroundFailure");
    raise(rcd, HOLD);
    raise(error_of("fan", "evse_board_support/VendorError", "Fan"), HOLD);
    raise(inoperative_of("inop", {"rcd", "fan"}), HOLD);
    take_calls();

    update(inoperative_of("inop", {"fan"}), HOLD);
    EXPECT_THAT(take_calls(), ElementsAre("cleared 1 rcd/faulted/1"));

    clear(rcd, 1, HOLD);
    let_hold_time_pass();
    EXPECT_THAT(take_calls(), IsEmpty());
}

TEST_F(V16ErrorReporterTest, CauseThatIsNoLongerNamedIsReportedAsAnErrorIfItStaysActive) {
    const auto rcd = error_of("rcd", "ac_rcd/MREC2GroundFailure");
    raise(rcd, HOLD);
    raise(error_of("fan", "evse_board_support/VendorError", "Fan"), HOLD);
    raise(inoperative_of("inop", {"rcd", "fan"}), HOLD);
    take_calls();

    update(inoperative_of("inop", {"fan"}), HOLD);
    let_hold_time_pass();
    EXPECT_THAT(take_calls(), ElementsAre("cleared 1 rcd/faulted/1", "error 1 rcd GroundFailure CX002 msg of rcd"));

    clear(rcd, 1, HOLD);
    EXPECT_THAT(take_calls(), ElementsAre("cleared 1 rcd"));
}

TEST_F(V16ErrorReporterTest, CauseIsNotReportedIfItsClearArrivesAfterTheClearOfInoperative) {
    const auto rcd = error_of("rcd", "ac_rcd/MREC2GroundFailure");
    raise(rcd, HOLD);
    raise(inoperative_of("inop", {"rcd"}), HOLD);
    take_calls();

    clear(inoperative_of("inop", {"rcd"}), 1, HOLD);
    EXPECT_THAT(take_calls(), ElementsAre("cleared 1 rcd/faulted/1"));

    clear(rcd, 1, HOLD);
    let_hold_time_pass();
    EXPECT_THAT(take_calls(), IsEmpty());
}

// libocpp forgets its errors when it is started, so it is told nothing between its stop and the replay
TEST_F(V16ErrorReporterTest, ErrorsAreOnlyTrackedBetweenResetAndReplay) {
    const auto cleared_warning = error_of("gone", "evse_board_support/VendorWarning", "gone");
    raise(cleared_warning);
    take_calls();

    m_reporter.reset();
    clear(cleared_warning);
    raise(inoperative_of("inop", {"rcd"}));
    update(inoperative_of("inop", {"fan"}, "evse_board_support/VendorError"));
    raise(error_of("warn", "evse_board_support/VendorWarning", "fan"));
    EXPECT_THAT(take_calls(), IsEmpty());

    m_reporter.replay({true}, m_raised);
    EXPECT_THAT(take_calls(),
                ElementsAre("fault 1 inop OtherError inoperative caused_by:evse_board_support/VendorError",
                            "error 1 warn OtherError VendorWarning/fan bsp_1->main"));
}

TEST_F(V16ErrorReporterTest, ClearOfAnErrorThatWasNeverRaisedIsPassedOn) {
    clear(error_of("unknown", "evse_board_support/VendorWarning"));
    EXPECT_THAT(take_calls(), ElementsAre("cleared 1 unknown"));
}

class V16ErrorReporterChargePointTest : public ChargePointV16ErrorTest {
protected:
    std::vector<ocpp::v16::ErrorInfo> m_reported;

    void use_mapping(const std::string& content) {
        const auto mapping = ocpp_module_common::custom_error_mapping::parse_error_mapping(content);
        ASSERT_NE(mapping.error_mapping, nullptr);
        ON_CALL(m_callbacks, custom_error_mapping()).WillByDefault(Return(mapping.error_mapping));
    }

    void hold_errors() {
        ON_CALL(m_callbacks, report_causes_of_inoperative()).WillByDefault(Return(true));
        ON_CALL(m_callbacks, error_report_hold_time()).WillByDefault(Return(HOLD));
    }

    void dispatch(const Everest::error::Error& error) {
        GenericChargePointInterface::EventInfo event{};
        event.evse_id = 1;
        event.error = error;
        event.event_cleared = false;
        m_chargepoint.dispatch_error_event(
            event, [this](std::int32_t, const ocpp::v16::ErrorInfo& info) { m_reported.push_back(info); },
            [](std::int32_t, const ocpp::v16::ErrorInfo&) {}, [](std::int32_t, const std::string&) {});
    }
};

TEST_F(V16ErrorReporterChargePointTest, FaultTakesTheCodesOfTheCustomMappingEntryOfItsCause) {
    use_mapping(
        R"({"generic/VendorError#Spd": {"v16": {"error_code": "GroundFailure", "vendor_error_code": "E-0042"}}})");
    hold_errors();

    dispatch(error_of("spd", "generic/VendorError", "Spd"));
    dispatch(inoperative_of("inop", {"spd"}, "generic/VendorError"));

    ASSERT_EQ(m_reported.size(), 1);
    EXPECT_TRUE(m_reported.front().is_fault);
    EXPECT_EQ(m_reported.front().error_code, ocpp::v16::ChargePointErrorCode::GroundFailure);
    EXPECT_EQ(opt_str(m_reported.front().vendor_error_code), "E-0042");
    EXPECT_EQ(opt_str(m_reported.front().info), "caused_by:generic/VendorError");
}

TEST_F(V16ErrorReporterChargePointTest, FaultTakesTheInfoOfTheCustomMappingEntryOfItsCause) {
    use_mapping(R"({"generic/VendorError#Spd": {"v16": {"info": "Surge protection: ${message}"}}})");
    hold_errors();

    dispatch(error_of("spd", "generic/VendorError", "Spd"));
    dispatch(inoperative_of("inop", {"spd"}, "generic/VendorError"));

    ASSERT_EQ(m_reported.size(), 1);
    EXPECT_TRUE(m_reported.front().is_fault);
    EXPECT_EQ(opt_str(m_reported.front().info), "Surge protection: msg of spd");
}

TEST_F(V16ErrorReporterChargePointTest, WhileInoperativeIsReportedItIsTheFaultAndNoErrorIsHeld) {
    use_mapping(R"({"generic/VendorError#Spd": {"v16": {"vendor_error_code": "E-0042"}}})");
    ON_CALL(m_callbacks, report_causes_of_inoperative()).WillByDefault(Return(false));
    ON_CALL(m_callbacks, error_report_hold_time()).WillByDefault(Return(HOLD));

    dispatch(error_of("spd", "generic/VendorError", "Spd"));
    dispatch(inoperative_of("inop", {"spd"}, "generic/VendorError"));

    ASSERT_EQ(m_reported.size(), 2);
    EXPECT_FALSE(m_reported.front().is_fault);
    EXPECT_EQ(opt_str(m_reported.front().vendor_error_code), "E-0042");
    EXPECT_TRUE(m_reported.back().is_fault);
    EXPECT_EQ(m_reported.back().uuid, "inop");
    EXPECT_EQ(m_reported.back().error_code, ocpp::v16::ChargePointErrorCode::OtherError);
    EXPECT_EQ(opt_str(m_reported.back().info), "caused_by:generic/VendorError");
}

} // namespace
