// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
//
// Tests for kind_of(): the single mapping from a payload variant alternative
// to its EventKind discriminant. Exhaustive; one assertion per alternative.
// Since the variant is the event's only identity, a round-trip through
// kind_of() is the contract every producer/consumer relies on.

#include "../main/Events.hpp"

#include <catch2/catch_test_macros.hpp>

using namespace module;

namespace api = API_types::ev_controller;

TEST_CASE("kind_of maps every variant alternative to its EventKind", "[evctl][events]") {
    CHECK(kind_of(Event{EnableCmd{}}) == EventKind::Enable);
    CHECK(kind_of(Event{DisableCmd{}}) == EventKind::Disable);
    CHECK(kind_of(Event{api::BehaviorsPatch{}}) == EventKind::SetBehaviors);
    CHECK(kind_of(Event{api::CarProfilePatch{}}) == EventKind::PatchCar);
    CHECK(kind_of(Event{StopSessionCmd{}}) == EventKind::StopSession);
    CHECK(kind_of(Event{PauseSessionCmd{}}) == EventKind::PauseSession);
    CHECK(kind_of(Event{ResumeSessionCmd{}}) == EventKind::ResumeSession);
    CHECK(kind_of(Event{api::SetChargingCurrentParams{}}) == EventKind::SetChargingCurrent);
    CHECK(kind_of(Event{api::SetPresentValuesParams{}}) == EventKind::SetPresentValues);
    CHECK(kind_of(Event{InternalFault{}}) == EventKind::InternalFault);
    CHECK(kind_of(Event{api::BcbToggleParams{}}) == EventKind::BcbToggle);
    CHECK(kind_of(Event{RaiseErrorCmd{}}) == EventKind::RaiseError);
    CHECK(kind_of(Event{ClearErrorCmd{}}) == EventKind::ClearError);
    CHECK(kind_of(Event{QueryStateCmd{}}) == EventKind::QueryState);
    CHECK(kind_of(Event{BspEventPayload{}}) == EventKind::BspEvent);
    CHECK(kind_of(Event{BspMeasurementPayload{}}) == EventKind::BspMeasurement);
    CHECK(kind_of(Event{EvInfoPayload{}}) == EventKind::EvInfo);
    CHECK(kind_of(Event{SlacStatePayload{}}) == EventKind::SlacState);
    CHECK(kind_of(Event{IsoNegotiationEvt{IsoMilestone::PowerReady}}) == EventKind::IsoNegotiation);
    CHECK(kind_of(Event{IsoAcMaxCurrentEvt{}}) == EventKind::IsoAcMaxCurrent);
    CHECK(kind_of(Event{IsoAcTargetPowerEvt{}}) == EventKind::IsoAcTargetPower);
    CHECK(kind_of(Event{IsoStopFromChargerEvt{}}) == EventKind::IsoStopFromCharger);
    CHECK(kind_of(Event{IsoV2GFinishedEvt{}}) == EventKind::IsoV2GFinished);
    CHECK(kind_of(Event{IsoDcPowerOnEvt{}}) == EventKind::IsoDcPowerOn);
    CHECK(kind_of(Event{IsoPauseFromChargerEvt{}}) == EventKind::IsoPauseFromCharger);
    CHECK(kind_of(Event{DcEvsePresentCurrentPayload{}}) == EventKind::DcEvsePresentCurrent);
    CHECK(kind_of(Event{DcEvsePresentVoltagePayload{}}) == EventKind::DcEvsePresentVoltage);
    CHECK(kind_of(Event{IsoPowerDeliveryStoppedEvt{}}) == EventKind::IsoPowerDeliveryStopped);
    CHECK(kind_of(Event{IsoDerNegotiatedEvt{}}) == EventKind::IsoDerNegotiated);
    CHECK(kind_of(Event{IsoDerControlEvt{}}) == EventKind::IsoDerControl);
    CHECK(kind_of(Event{IsoWeldingDetectionFailedEvt{}}) == EventKind::IsoWeldingDetectionFailed);
    CHECK(kind_of(Event{BeginSessionEvt{}}) == EventKind::BeginSession);
    CHECK(command_verb(EventKind::InternalFault).empty());
    CHECK(kind_of(Event{StateDeadlineEvt{}}) == EventKind::StateDeadline);
    CHECK(kind_of(Event{ShutdownEvt{}}) == EventKind::Shutdown);
}

TEST_CASE("Event constructed from an EventKind round-trips through kind_of", "[evctl][events]") {
    auto roundtrip = [](EventKind k) { return kind_of(Event{k}); };

    CHECK(roundtrip(EventKind::Enable) == EventKind::Enable);
    CHECK(roundtrip(EventKind::PatchCar) == EventKind::PatchCar);
    CHECK(roundtrip(EventKind::SetChargingCurrent) == EventKind::SetChargingCurrent);
    CHECK(roundtrip(EventKind::BspMeasurement) == EventKind::BspMeasurement);
    CHECK(roundtrip(EventKind::StateDeadline) == EventKind::StateDeadline);
    CHECK(roundtrip(EventKind::Shutdown) == EventKind::Shutdown);
}

TEST_CASE("iso_session_event_kind names exactly the ISO lifecycle edges", "[evctl][events]") {
    CHECK(iso_session_event_kind(Event{EventKind::IsoNegotiation}) == api::IsoSessionEventKind::PowerReady);
    CHECK_FALSE(iso_session_event_kind(Event{IsoNegotiationEvt{IsoMilestone::SessionStopAcknowledged}}));
    CHECK(iso_session_event_kind(Event{EventKind::IsoDcPowerOn}) == api::IsoSessionEventKind::DcPowerOn);
    CHECK(iso_session_event_kind(Event{EventKind::IsoStopFromCharger}) == api::IsoSessionEventKind::StopFromCharger);
    CHECK(iso_session_event_kind(Event{EventKind::IsoPauseFromCharger}) == api::IsoSessionEventKind::PauseFromCharger);
    CHECK(iso_session_event_kind(Event{EventKind::IsoV2GFinished}) == api::IsoSessionEventKind::V2GFinished);

    CHECK_FALSE(iso_session_event_kind(Event{EventKind::IsoAcMaxCurrent}).has_value());
    CHECK_FALSE(iso_session_event_kind(Event{EventKind::IsoAcTargetPower}).has_value());
    CHECK_FALSE(iso_session_event_kind(Event{EventKind::DcEvsePresentVoltage}).has_value());
    CHECK_FALSE(iso_session_event_kind(Event{EventKind::BspEvent}).has_value());
    CHECK_FALSE(iso_session_event_kind(Event{EventKind::StateDeadline}).has_value());
}
