// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include "ocpp/wrapper.hpp"
#include "auth/wrapper.hpp"
#include "ocpp/API.hpp"
#include <vector>

namespace everest::lib::API::V1_0::types::ocpp {

#define enum_case(A)                                                                                                   \
    case SrcT::A:                                                                                                      \
        return TarT::A

namespace {
template <class SrcT, class ConvT>
auto srcToTarOpt(std::optional<SrcT> const& src, ConvT const& converter)
    -> std::optional<decltype(converter(src.value()))> {
    if (src) {
        return std::make_optional(converter(src.value()));
    }
    return std::nullopt;
}

template <class SrcT, class ConvT> auto srcToTarVec(std::vector<SrcT> const& src, ConvT const& converter) {
    using TarT = decltype(converter(src[0]));
    std::vector<TarT> result;
    for (SrcT const& elem : src) {
        result.push_back(converter(elem));
    }
    return result;
}

template <class SrcT, class ConvT>
auto srcToTarVec(std::optional<std::vector<SrcT>> const& src, ConvT const& converter) {
    using TarT = decltype(converter(src.value()[0]));
    std::optional<std::vector<TarT>> result;
    if (src) {
        for (SrcT const& elem : src.value()) {
            result.value().push_back(converter(elem));
        }
    }
    return result;
}

template <class SrcT>
auto optToInternal(std::optional<SrcT> const& src) -> std::optional<decltype(to_internal_api(src.value()))> {
    return srcToTarOpt(src, [](SrcT const& val) { return to_internal_api(val); });
}

template <class SrcT>
auto optToExternal(std::optional<SrcT> const& src) -> std::optional<decltype(to_external_api(src.value()))> {
    return srcToTarOpt(src, [](SrcT const& val) { return to_external_api(val); });
}

template <class SrcT> auto vecToExternal(std::vector<SrcT> const& src) {
    return srcToTarVec(src, [](SrcT const& val) { return to_external_api(val); });
}

template <class SrcT> auto vecToExternal(std::optional<std::vector<SrcT>> const& src) {
    return srcToTarVec(src, [](SrcT const& val) { return to_external_api(val); });
}

template <class SrcT> auto vecToInternal(std::vector<SrcT> const& src) {
    return srcToTarVec(src, [](SrcT const& val) { return to_internal_api(val); });
}

} // namespace

AttributeEnum_Internal to_internal_api(AttributeEnum_External const& val) {
    using SrcT = AttributeEnum_External;
    using TarT = AttributeEnum_Internal;
    switch (val) {
        enum_case(Actual);
        enum_case(Target);
        enum_case(MinSet);
        enum_case(MaxSet);
    }
    throw std::out_of_range("Unexpected value for everest::lib::API::V1_0::types::ocpp::AttributeEnum_External");
}

AttributeEnum_External to_external_api(AttributeEnum_Internal const& val) {
    using SrcT = AttributeEnum_Internal;
    using TarT = AttributeEnum_External;
    switch (val) {
        enum_case(Actual);
        enum_case(Target);
        enum_case(MinSet);
        enum_case(MaxSet);
    }
    throw std::out_of_range("Unexpected value for everest::lib::API::V1_0::types::ocpp::AttributeEnum_Internal");
}

GetVariableStatusEnumType_Internal to_internal_api(GetVariableStatusEnumType_External const& val) {
    using SrcT = GetVariableStatusEnumType_External;
    using TarT = GetVariableStatusEnumType_Internal;
    switch (val) {
        enum_case(Accepted);
        enum_case(Rejected);
        enum_case(UnknownComponent);
        enum_case(UnknownVariable);
        enum_case(NotSupportedAttributeType);
    }
    throw std::out_of_range(
        "Unexpected value for everest::lib::API::V1_0::types::ocpp::GetVariableStatusEnumType_External");
}

GetVariableStatusEnumType_External to_external_api(GetVariableStatusEnumType_Internal const& val) {
    using SrcT = GetVariableStatusEnumType_Internal;
    using TarT = GetVariableStatusEnumType_External;
    switch (val) {
        enum_case(Accepted);
        enum_case(Rejected);
        enum_case(UnknownComponent);
        enum_case(UnknownVariable);
        enum_case(NotSupportedAttributeType);
    }
    throw std::out_of_range(
        "Unexpected value for everest::lib::API::V1_0::types::ocpp::GetVariableStatusEnumType_Internal");
}

SetVariableStatusEnumType_Internal to_internal_api(SetVariableStatusEnumType_External const& val) {
    using SrcT = SetVariableStatusEnumType_External;
    using TarT = SetVariableStatusEnumType_Internal;
    switch (val) {
        enum_case(Accepted);
        enum_case(Rejected);
        enum_case(UnknownComponent);
        enum_case(UnknownVariable);
        enum_case(NotSupportedAttributeType);
        enum_case(RebootRequired);
    }
    throw std::out_of_range(
        "Unexpected value for everest::lib::API::V1_0::types::ocpp::SetVariableStatusEnumType_External");
}

SetVariableStatusEnumType_External to_external_api(SetVariableStatusEnumType_Internal const& val) {
    using SrcT = SetVariableStatusEnumType_Internal;
    using TarT = SetVariableStatusEnumType_External;
    switch (val) {
        enum_case(Accepted);
        enum_case(Rejected);
        enum_case(UnknownComponent);
        enum_case(UnknownVariable);
        enum_case(NotSupportedAttributeType);
        enum_case(RebootRequired);
    }
    throw std::out_of_range(
        "Unexpected value for everest::lib::API::V1_0::types::ocpp::SetVariableStatusEnumType_Internal");
}

EventTriggerEnum_External to_external_api(EventTriggerEnum_Internal const& val) {
    using SrcT = EventTriggerEnum_Internal;
    using TarT = EventTriggerEnum_External;
    switch (val) {
        enum_case(Alerting);
        enum_case(Delta);
        enum_case(Periodic);
    }
    throw std::out_of_range("Unexpected value for everest::lib::API::V1_0::types::ocpp::EventTriggerEnum_Internal");
}

EventTriggerEnum_Internal to_internal_api(EventTriggerEnum_External const& val) {
    using SrcT = EventTriggerEnum_External;
    using TarT = EventTriggerEnum_Internal;
    switch (val) {
        enum_case(Alerting);
        enum_case(Delta);
        enum_case(Periodic);
    }
    throw std::out_of_range("Unexpected value for everest::lib::API::V1_0::types::ocpp::EventTriggerEnum_External");
}

EventNotificationType_External to_external_api(EventNotificationType_Internal const& val) {
    using SrcT = EventNotificationType_Internal;
    using TarT = EventNotificationType_External;
    switch (val) {
        enum_case(HardWiredNotification);
        enum_case(HardWiredMonitor);
        enum_case(PreconfiguredMonitor);
        enum_case(CustomMonitor);
    }
    throw std::out_of_range(
        "Unexpected value for everest::lib::API::V1_0::types::ocpp::EventNotificationType_Internal");
}

EventNotificationType_Internal to_internal_api(EventNotificationType_External const& val) {
    using SrcT = EventNotificationType_External;
    using TarT = EventNotificationType_Internal;
    switch (val) {
        enum_case(HardWiredNotification);
        enum_case(HardWiredMonitor);
        enum_case(PreconfiguredMonitor);
        enum_case(CustomMonitor);
    }
    throw std::out_of_range(
        "Unexpected value for everest::lib::API::V1_0::types::ocpp::EventNotificationType_External");
}

DataTransferStatus_Internal to_internal_api(DataTransferStatus_External const& val) {
    using SrcT = DataTransferStatus_External;
    using TarT = DataTransferStatus_Internal;
    switch (val) {
        enum_case(Accepted);
        enum_case(Rejected);
        enum_case(UnknownMessageId);
        enum_case(UnknownVendorId);
        enum_case(Offline);
    }
    throw std::out_of_range("Unexpected value for everest::lib::API::V1_0::types::ocpp::DataTransferStatus_External");
}

DataTransferStatus_External to_external_api(DataTransferStatus_Internal const& val) {
    using SrcT = DataTransferStatus_Internal;
    using TarT = DataTransferStatus_External;
    switch (val) {
        enum_case(Accepted);
        enum_case(Rejected);
        enum_case(UnknownMessageId);
        enum_case(UnknownVendorId);
        enum_case(Offline);
    }
    throw std::out_of_range("Unexpected value for everest::lib::API::V1_0::types::ocpp::DataTransferStatus_Internal");
}

RegistrationStatus_Internal to_internal_api(RegistrationStatus_External const& val) {
    using SrcT = RegistrationStatus_External;
    using TarT = RegistrationStatus_Internal;
    switch (val) {
        enum_case(Accepted);
        enum_case(Pending);
        enum_case(Rejected);
    }
    throw std::out_of_range("Unexpected value for everest::lib::API::V1_0::types::ocpp::RegistrationStatus_External");
}

RegistrationStatus_External to_external_api(RegistrationStatus_Internal const& val) {
    using SrcT = RegistrationStatus_Internal;
    using TarT = RegistrationStatus_External;
    switch (val) {
        enum_case(Accepted);
        enum_case(Pending);
        enum_case(Rejected);
    }
    throw std::out_of_range("Unexpected value for everest::lib::API::V1_0::types::ocpp::RegistrationStatus_Internal");
}

TransactionEvent_Internal to_internal_api(TransactionEvent_External const& val) {
    using SrcT = TransactionEvent_External;
    using TarT = TransactionEvent_Internal;
    switch (val) {
        enum_case(Started);
        enum_case(Updated);
        enum_case(Ended);
    }
    throw std::out_of_range("Unexpected value for everest::lib::API::V1_0::types::ocpp::TransactionEvent_External");
}

TransactionEvent_External to_external_api(TransactionEvent_Internal const& val) {
    using SrcT = TransactionEvent_Internal;
    using TarT = TransactionEvent_External;
    switch (val) {
        enum_case(Started);
        enum_case(Updated);
        enum_case(Ended);
    }
    throw std::out_of_range("Unexpected value for everest::lib::API::V1_0::types::ocpp::TransactionEvent_Internal");
}

CustomData_Internal to_internal_api(CustomData_External const& val) {
    CustomData_Internal result;
    result.vendor_id = val.vendor_id;
    result.data = val.data;
    return result;
}

CustomData_External to_external_api(CustomData_Internal const& val) {
    CustomData_External result;
    result.vendor_id = val.vendor_id;
    result.data = val.data;
    return result;
}

DataTransferRequest_Internal to_internal_api(DataTransferRequest_External const& val) {
    DataTransferRequest_Internal result;
    result.vendor_id = val.vendor_id;
    result.message_id = val.message_id;
    result.data = val.data;
    result.custom_data = optToInternal(val.custom_data);
    return result;
}

DataTransferRequest_External to_external_api(DataTransferRequest_Internal const& val) {
    DataTransferRequest_External result;
    result.vendor_id = val.vendor_id;
    result.message_id = val.message_id;
    result.data = val.data;
    result.custom_data = optToExternal(val.custom_data);
    return result;
}

DataTransferResponse_Internal to_internal_api(DataTransferResponse_External const& val) {
    DataTransferResponse_Internal result;
    result.status = to_internal_api(val.status);
    result.data = val.data;
    result.custom_data = optToInternal(val.custom_data);
    return result;
}

DataTransferResponse_External to_external_api(DataTransferResponse_Internal const& val) {
    DataTransferResponse_External result;
    result.status = to_external_api(val.status);
    result.data = val.data;
    result.custom_data = optToExternal(val.custom_data);
    return result;
}

EVSE_Internal to_internal_api(EVSE_External const& val) {
    EVSE_Internal result;
    result.id = val.id;
    result.connector_id = val.connector_id;
    return result;
}

EVSE_External to_external_api(EVSE_Internal const& val) {
    EVSE_External result;
    result.id = val.id;
    result.connector_id = val.connector_id;
    return result;
}

Component_Internal to_internal_api(Component_External const& val) {
    Component_Internal result;
    result.name = val.name;
    result.instance = val.instance;
    result.evse = optToInternal(val.evse);
    return result;
}

Component_External to_external_api(Component_Internal const& val) {
    Component_External result;
    result.name = val.name;
    result.instance = val.instance;
    result.evse = optToExternal(val.evse);
    return result;
}

Variable_Internal to_internal_api(Variable_External const& val) {
    Variable_Internal result;
    result.name = val.name;
    result.instance = val.instance;
    return result;
}

Variable_External to_external_api(Variable_Internal const& val) {
    Variable_External result;
    result.name = val.name;
    result.instance = val.instance;
    return result;
}

ComponentVariable_Internal to_internal_api(ComponentVariable_External const& val) {
    ComponentVariable_Internal result;
    result.component = to_internal_api(val.component);
    result.variable = to_internal_api(val.variable);
    return result;
}

ComponentVariable_External to_external_api(ComponentVariable_Internal const& val) {
    ComponentVariable_External result;
    result.component = to_external_api(val.component);
    result.variable = to_external_api(val.variable);
    return result;
}

GetVariableRequest_Internal to_internal_api(GetVariableRequest_External const& val) {
    GetVariableRequest_Internal result;
    result.component_variable = to_internal_api(val.component_variable);
    result.attribute_type = optToInternal(val.attribute_type);
    return result;
}

GetVariableRequest_External to_external_api(GetVariableRequest_Internal const& val) {
    GetVariableRequest_External result;
    result.component_variable = to_external_api(val.component_variable);
    result.attribute_type = optToExternal(val.attribute_type);
    return result;
}

GetVariableResult_Internal to_internal_api(GetVariableResult_External const& val) {
    GetVariableResult_Internal result;
    result.status = to_internal_api(val.status);
    result.component_variable = to_internal_api(val.component_variable);
    result.attribute_type = optToInternal(val.attribute_type);
    result.value = val.value;
    return result;
}

GetVariableResult_External to_external_api(GetVariableResult_Internal const& val) {
    GetVariableResult_External result;
    result.status = to_external_api(val.status);
    result.component_variable = to_external_api(val.component_variable);
    result.attribute_type = optToExternal(val.attribute_type);
    result.value = val.value;
    return result;
}

SetVariableRequest_Internal to_internal_api(SetVariableRequest_External const& val) {
    SetVariableRequest_Internal result;
    result.component_variable = to_internal_api(val.component_variable);
    result.value = val.value;
    result.attribute_type = optToInternal(val.attribute_type);
    return result;
}

SetVariableRequest_External to_external_api(SetVariableRequest_Internal const& val) {
    SetVariableRequest_External result;
    result.component_variable = to_external_api(val.component_variable);
    result.value = val.value;
    result.attribute_type = optToExternal(val.attribute_type);
    return result;
}

SetVariableResult_Internal to_internal_api(SetVariableResult_External const& val) {
    SetVariableResult_Internal result;
    result.status = to_internal_api(val.status);
    result.component_variable = to_internal_api(val.component_variable);
    result.attribute_type = optToInternal(val.attribute_type);
    return result;
}

SetVariableResult_External to_external_api(SetVariableResult_Internal const& val) {
    SetVariableResult_External result;
    result.status = to_external_api(val.status);
    result.component_variable = to_external_api(val.component_variable);
    result.attribute_type = optToExternal(val.attribute_type);
    return result;
}

GetVariableRequestList_Internal to_internal_api(GetVariableRequestList_External const& val) {
    GetVariableRequestList_Internal result;
    result = vecToInternal(val.items);
    return result;
}

GetVariableRequestList_External to_external_api(GetVariableRequestList_Internal const& val) {
    GetVariableRequestList_External result;
    result.items = vecToExternal(val);
    return result;
}

GetVariableResultList_Internal to_internal_api(GetVariableResultList_External const& val) {
    GetVariableResultList_Internal result;
    result = vecToInternal(val.items);
    return result;
}

GetVariableResultList_External to_external_api(GetVariableResultList_Internal const& val) {
    GetVariableResultList_External result;
    result.items = vecToExternal(val);
    return result;
}

SetVariableRequestList_Internal to_internal_api(SetVariableRequestList_External const& val) {
    SetVariableRequestList_Internal result;
    result = vecToInternal(val.items);
    return result;
}

SetVariableRequestList_External to_external_api(SetVariableRequestList_Internal const& val) {
    SetVariableRequestList_External result;
    result.items = vecToExternal(val);
    return result;
}

SetVariableResultList_Internal to_internal_api(SetVariableResultList_External const& val) {
    SetVariableResultList_Internal result;
    result = vecToInternal(val.items);
    return result;
}

SetVariableResultList_External to_external_api(SetVariableResultList_Internal const& val) {
    SetVariableResultList_External result;
    result.items = vecToExternal(val);
    return result;
}

MonitorVariableRequestList_Internal to_internal_api(MonitorVariableRequestList_External const& val) {
    MonitorVariableRequestList_Internal result;
    result = vecToInternal(val.items);
    return result;
}

MonitorVariableRequestList_External to_external_api(MonitorVariableRequestList_Internal const& val) {
    MonitorVariableRequestList_External result;
    result.items = vecToExternal(val);
    return result;
}

SecurityEvent_Internal to_internal_api(SecurityEvent_External const& val) {
    SecurityEvent_Internal result;
    result.type = val.type;
    result.info = val.info;
    result.critical = val.critical;
    result.timestamp = val.timestamp;
    return result;
}

SecurityEvent_External to_external_api(SecurityEvent_Internal const& val) {
    SecurityEvent_External result;
    result.type = val.type;
    result.info = val.info;
    result.critical = val.critical;
    result.timestamp = val.timestamp;
    return result;
}

StatusInfoType_Internal to_internal_api(StatusInfoType_External const& val) {
    StatusInfoType_Internal result;
    result.reason_code = val.reason_code;
    result.additional_info = val.additional_info;
    return result;
}

StatusInfoType_External to_external_api(StatusInfoType_Internal const& val) {
    StatusInfoType_External result;
    result.reason_code = val.reason_code;
    result.additional_info = val.additional_info;
    return result;
}

OperationalStatusEnumType_Internal to_internal_api(OperationalStatusEnumType_External const& val) {
    using SrcT = OperationalStatusEnumType_External;
    using TarT = OperationalStatusEnumType_Internal;
    switch (val) {
        enum_case(Inoperative);
        enum_case(Operative);
    }
    throw std::out_of_range(
        "Unexpected value for everest::lib::API::V1_0::types::ocpp::OperationalStatusEnumType_External");
}

OperationalStatusEnumType_External to_external_api(OperationalStatusEnumType_Internal const& val) {
    using SrcT = OperationalStatusEnumType_Internal;
    using TarT = OperationalStatusEnumType_External;
    switch (val) {
        enum_case(Inoperative);
        enum_case(Operative);
    }
    throw std::out_of_range(
        "Unexpected value for everest::lib::API::V1_0::types::ocpp::OperationalStatusEnumType_Internal");
}

ChangeAvailabilityStatusEnumType_Internal to_internal_api(ChangeAvailabilityStatusEnumType_External const& val) {
    using SrcT = ChangeAvailabilityStatusEnumType_External;
    using TarT = ChangeAvailabilityStatusEnumType_Internal;
    switch (val) {
        enum_case(Accepted);
        enum_case(Rejected);
        enum_case(Scheduled);
    }
    throw std::out_of_range(
        "Unexpected value for everest::lib::API::V1_0::types::ocpp::ChangeAvailabilityStatusEnumType_External");
}

ChangeAvailabilityStatusEnumType_External to_external_api(ChangeAvailabilityStatusEnumType_Internal const& val) {
    using SrcT = ChangeAvailabilityStatusEnumType_Internal;
    using TarT = ChangeAvailabilityStatusEnumType_External;
    switch (val) {
        enum_case(Accepted);
        enum_case(Rejected);
        enum_case(Scheduled);
    }
    throw std::out_of_range(
        "Unexpected value for everest::lib::API::V1_0::types::ocpp::ChangeAvailabilityStatusEnumType_Internal");
}

ChangeAvailabilityRequest_Internal to_internal_api(ChangeAvailabilityRequest_External const& val) {
    ChangeAvailabilityRequest_Internal result;
    result.operational_status = to_internal_api(val.operational_status);
    result.evse = optToInternal(val.evse);
    return result;
}

ChangeAvailabilityRequest_External to_external_api(ChangeAvailabilityRequest_Internal const& val) {
    ChangeAvailabilityRequest_External result;
    result.operational_status = to_external_api(val.operational_status);
    result.evse = optToExternal(val.evse);
    return result;
}

ChangeAvailabilityResponse_Internal to_internal_api(ChangeAvailabilityResponse_External const& val) {
    ChangeAvailabilityResponse_Internal result;
    result.status = to_internal_api(val.status);
    result.status_info = optToInternal(val.status_info);
    return result;
}

ChangeAvailabilityResponse_External to_external_api(ChangeAvailabilityResponse_Internal const& val) {
    ChangeAvailabilityResponse_External result;
    result.status = to_external_api(val.status);
    result.status_info = optToExternal(val.status_info);
    return result;
}

NotifyInfoRequest_Internal to_internal_api(NotifyInfoRequest_External const& val) {
    NotifyInfoRequest_Internal result;
    result.info = val.info;
    result.evse_id = val.evse_id;
    result.connector_id = val.connector_id;
    result.tech_code = val.tech_code;
    result.trigger = optToInternal(val.trigger);
    result.variable = optToInternal(val.variable);
    result.actual_value = val.actual_value;
    result.component_name = val.component_name;
    result.component_instance = val.component_instance;
    return result;
}

NotifyInfoRequest_External to_external_api(NotifyInfoRequest_Internal const& val) {
    NotifyInfoRequest_External result;
    result.info = val.info;
    result.evse_id = val.evse_id;
    result.connector_id = val.connector_id;
    result.tech_code = val.tech_code;
    result.trigger = optToExternal(val.trigger);
    result.variable = optToExternal(val.variable);
    result.actual_value = val.actual_value;
    result.component_name = val.component_name;
    result.component_instance = val.component_instance;
    return result;
}

BootNotificationResponse_Internal to_internal_api(BootNotificationResponse_External const& val) {
    BootNotificationResponse_Internal result;
    result.status = to_internal_api(val.status);
    result.current_time = val.current_time;
    result.interval = val.interval;
    result.status_info = optToInternal(val.status_info);
    return result;
}

BootNotificationResponse_External to_external_api(BootNotificationResponse_Internal const& val) {
    BootNotificationResponse_External result;
    result.status = to_external_api(val.status);
    result.current_time = val.current_time;
    result.interval = val.interval;
    result.status_info = optToExternal(val.status_info);
    return result;
}

OcppTransactionEvent_Internal to_internal_api(OcppTransactionEvent_External const& val) {
    OcppTransactionEvent_Internal result;
    result.transaction_event = to_internal_api(val.transaction_event);
    result.session_id = val.session_id;
    result.evse = optToInternal(val.evse);
    result.transaction_id = val.transaction_id;
    result.timestamp = val.timestamp;
    return result;
}

OcppTransactionEvent_External to_external_api(OcppTransactionEvent_Internal const& val) {
    OcppTransactionEvent_External result;
    result.transaction_event = to_external_api(val.transaction_event);
    result.session_id = val.session_id;
    result.evse = optToExternal(val.evse);
    result.transaction_id = val.transaction_id;
    result.timestamp = val.timestamp;
    return result;
}

EventData_Internal to_internal_api(EventData_External const& val) {
    EventData_Internal result;
    result.component_variable = to_internal_api(val.component_variable);
    result.event_id = val.event_id;
    result.timestamp = val.timestamp;
    result.trigger = to_internal_api(val.trigger);
    result.actual_value = val.actual_value;
    result.event_notification_type = to_internal_api(val.event_notification_type);
    result.cause = val.cause;
    result.tech_code = val.tech_code;
    result.tech_info = val.tech_info;
    result.cleared = val.cleared;
    result.transaction_id = val.transaction_id;
    result.variable_monitoring_id = val.variable_monitoring_id;
    return result;
}

EventData_External to_external_api(EventData_Internal const& val) {
    EventData_External result;
    result.component_variable = to_external_api(val.component_variable);
    result.event_id = val.event_id;
    result.timestamp = val.timestamp;
    result.trigger = to_external_api(val.trigger);
    result.actual_value = val.actual_value;
    result.event_notification_type = to_external_api(val.event_notification_type);
    result.cause = val.cause;
    result.tech_code = val.tech_code;
    result.tech_info = val.tech_info;
    result.cleared = val.cleared;
    result.transaction_id = val.transaction_id;
    result.variable_monitoring_id = val.variable_monitoring_id;
    return result;
}

V2XFreqWattPointType_Internal to_internal_api(V2XFreqWattPointType_External const& val) {
    V2XFreqWattPointType_Internal result;
    result.frequency = val.frequency;
    result.power = val.power;
    return result;
}

V2XFreqWattPointType_External to_external_api(V2XFreqWattPointType_Internal const& val) {
    V2XFreqWattPointType_External result;
    result.frequency = val.frequency;
    result.power = val.power;
    return result;
}

V2XSignalWattPointCurve_Internal to_internal_api(V2XSignalWattPointCurve_External const& val) {
    V2XSignalWattPointCurve_Internal result;
    result.signal = val.signal;
    result.power = val.power;
    return result;
}

V2XSignalWattPointCurve_External to_external_api(V2XSignalWattPointCurve_Internal const& val) {
    V2XSignalWattPointCurve_External result;
    result.signal = val.signal;
    result.power = val.power;
    return result;
}

OperationMode_Internal to_internal_api(OperationMode_External const& val) {
    using SrcT = OperationMode_External;
    using TarT = OperationMode_Internal;
    switch (val) {
        enum_case(Idle);
        enum_case(ChargingOnly);
        enum_case(CentralSetpoint);
        enum_case(ExternalSetpoint);
        enum_case(ExternalLimits);
        enum_case(CentralFrequency);
        enum_case(LocalFrequency);
        enum_case(LocalLoadBalancing);
    }
    throw std::out_of_range("Unexpected value for everest::lib::API::V1_0::types::ocpp::OperationMode_External");
}

OperationMode_External to_external_api(OperationMode_Internal const& val) {
    using SrcT = OperationMode_Internal;
    using TarT = OperationMode_External;
    switch (val) {
        enum_case(Idle);
        enum_case(ChargingOnly);
        enum_case(CentralSetpoint);
        enum_case(ExternalSetpoint);
        enum_case(ExternalLimits);
        enum_case(CentralFrequency);
        enum_case(LocalFrequency);
        enum_case(LocalLoadBalancing);
    }
    throw std::out_of_range("Unexpected value for everest::lib::API::V1_0::types::ocpp::OperationMode_Internal");
}

ChargingSchedulePeriod_Internal to_internal_api(ChargingSchedulePeriod_External const& val) {
    ChargingSchedulePeriod_Internal result;
    result.start_period = val.start_period;
    result.limit = val.limit;
    result.limit_L2 = val.limit_L2;
    result.limit_L3 = val.limit_L3;
    result.number_phases = val.number_phases;
    result.stack_level = val.stack_level;
    result.phase_to_use = val.phase_to_use;
    result.discharge_limit = val.discharge_limit;
    result.discharge_limit_L2 = val.discharge_limit_L2;
    result.discharge_limit_L3 = val.discharge_limit_L3;
    result.setpoint = val.setpoint;
    result.setpoint_L2 = val.setpoint_L2;
    result.setpoint_L3 = val.setpoint_L3;
    result.setpoint_reactive = val.setpoint_reactive;
    result.setpoint_reactive_L2 = val.setpoint_reactive_L2;
    result.setpoint_reactive_L3 = val.setpoint_reactive_L3;
    if (val.preconditioning_request) {
        result.preconditioning_request = 1.0; // TODO(CB): What time interval to set here?
    }
    result.evse_sleep = val.evse_sleep;
    result.v2x_baseline = val.v2x_baseline;
    result.operation_mode = optToInternal(val.operation_mode);
    if (val.v2x_freq_watt_curve) {
        result.v2x_freq_watt_curve = vecToInternal(val.v2x_freq_watt_curve.value());
    }
    if (val.v2x_signal_watt_curve) {
        result.v2x_signal_watt_curve = vecToInternal(val.v2x_signal_watt_curve.value());
    }
    return result;
}

ChargingSchedulePeriod_External to_external_api(ChargingSchedulePeriod_Internal const& val) {
    ChargingSchedulePeriod_External result;
    result.start_period = val.start_period;
    result.limit = val.limit;
    result.limit_L2 = val.limit_L2;
    result.limit_L3 = val.limit_L3;
    result.number_phases = val.number_phases;
    result.stack_level = val.stack_level;
    result.phase_to_use = val.phase_to_use;
    result.discharge_limit = val.discharge_limit;
    result.discharge_limit_L2 = val.discharge_limit_L2;
    result.discharge_limit_L3 = val.discharge_limit_L3;
    result.setpoint = val.setpoint;
    result.setpoint_L2 = val.setpoint_L2;
    result.setpoint_L3 = val.setpoint_L3;
    result.setpoint_reactive = val.setpoint_reactive;
    result.setpoint_reactive_L2 = val.setpoint_reactive_L2;
    result.setpoint_reactive_L3 = val.setpoint_reactive_L3;
    if (val.preconditioning_request) {
        result.preconditioning_request = val.preconditioning_request.value() != 0;
    }
    result.evse_sleep = val.evse_sleep;
    result.v2x_baseline = val.v2x_baseline;
    result.operation_mode = optToExternal(val.operation_mode);
    if (val.v2x_freq_watt_curve) {
        result.v2x_freq_watt_curve = vecToExternal(val.v2x_freq_watt_curve.value());
    }
    if (val.v2x_signal_watt_curve) {
        result.v2x_signal_watt_curve = vecToExternal(val.v2x_signal_watt_curve.value());
    }
    return result;
}

ChargingSchedule_Internal to_internal_api(ChargingSchedule_External const& val) {
    ChargingSchedule_Internal result;
    result.evse = val.evse;
    result.charging_rate_unit = val.charging_rate_unit;
    result.charging_schedule_period = vecToInternal(val.charging_schedule_period);
    result.duration = val.duration;
    result.start_schedule = val.start_schedule;
    result.min_charging_rate = val.min_charging_rate;
    return result;
}

ChargingSchedule_External to_external_api(ChargingSchedule_Internal const& val) {
    ChargingSchedule_External result;
    result.evse = val.evse;
    result.charging_rate_unit = val.charging_rate_unit;
    result.charging_schedule_period = vecToExternal(val.charging_schedule_period);
    result.duration = val.duration;
    result.start_schedule = val.start_schedule;
    result.min_charging_rate = val.min_charging_rate;
    return result;
}

ChargingSchedules_Internal to_internal_api(ChargingSchedules_External const& val) {
    ChargingSchedules_Internal result;
    result.schedules = vecToInternal(val.schedules);
    return result;
}

ChargingSchedules_External to_external_api(ChargingSchedules_Internal const& val) {
    ChargingSchedules_External result;
    result.schedules = vecToExternal(val.schedules);
    return result;
}

MessageDirection_Internal to_internal_api(MessageDirection_External const& val) {
    using SrcT = MessageDirection_External;
    using TarT = MessageDirection_Internal;
    switch (val) {
        enum_case(CSMSToChargingStation);
        enum_case(ChargingStationToCSMS);
    }
    throw std::out_of_range("Unexpected value for everest::lib::API::V1_0::types::ocpp::MessageDirection_External");
}

MessageDirection_External to_external_api(MessageDirection_Internal const& val) {
    using SrcT = MessageDirection_Internal;
    using TarT = MessageDirection_External;
    switch (val) {
        enum_case(CSMSToChargingStation);
        enum_case(ChargingStationToCSMS);
    }
    throw std::out_of_range("Unexpected value for everest::lib::API::V1_0::types::ocpp::MessageDirection_Internal");
}

Message_Internal to_internal_api(Message_External const& val) {
    Message_Internal result;
    result.message = val.message;
    result.direction = to_internal_api(val.direction);
    result.version = val.version;
    return result;
}

Message_External to_external_api(Message_Internal const& val) {
    Message_External result;
    result.message = val.message;
    result.direction = to_external_api(val.direction);
    result.version = val.version;
    return result;
}

ConnectionStatus_Internal to_internal_api(ConnectionStatus_External const& val) {
    ConnectionStatus_Internal result;
    result.connected = val.connected;
    result.csms_url = val.csms_url;
    result.identity = val.identity;
    result.security_profile = val.security_profile;
    result.configuration_slot = val.configuration_slot;
    result.ocpp_interface = val.ocpp_interface;
    result.ocpp_transport = val.ocpp_transport;
    result.ocpp_version = val.ocpp_version;
    return result;
}

ConnectionStatus_External to_external_api(ConnectionStatus_Internal const& val) {
    ConnectionStatus_External result;
    result.connected = val.connected;
    result.csms_url = val.csms_url;
    result.identity = val.identity;
    result.security_profile = val.security_profile;
    result.configuration_slot = val.configuration_slot;
    result.ocpp_interface = val.ocpp_interface;
    result.ocpp_transport = val.ocpp_transport;
    result.ocpp_version = val.ocpp_version;
    return result;
}

OcppProtocolVersion_Internal to_internal_api(OcppProtocolVersion_External const& val) {
    using SrcT = OcppProtocolVersion_External;
    using TarT = OcppProtocolVersion_Internal;
    switch (val) {
        enum_case(v16);
        enum_case(v201);
        enum_case(v21);
    }
    throw std::out_of_range("Unexpected value for everest::lib::API::V1_0::types::ocpp::OcppProtocolVersion_External");
}

OcppProtocolVersion_External to_external_api(OcppProtocolVersion_Internal const& val) {
    using SrcT = OcppProtocolVersion_Internal;
    using TarT = OcppProtocolVersion_External;
    switch (val) {
        enum_case(v16);
        enum_case(v201);
        enum_case(v21);
    }
    throw std::out_of_range("Unexpected value for everest::lib::API::V1_0::types::ocpp::OcppProtocolVersion_Internal");
}

RemoteStartValidationStatus_Internal to_internal_api(RemoteStartValidationStatus_External const& val) {
    using SrcT = RemoteStartValidationStatus_External;
    using TarT = RemoteStartValidationStatus_Internal;
    switch (val) {
        enum_case(Accepted);
        enum_case(Rejected);
    }
    throw std::out_of_range(
        "Unexpected value for everest::lib::API::V1_0::types::ocpp::RemoteStartValidationStatus_External");
}

RemoteStartValidationStatus_External to_external_api(RemoteStartValidationStatus_Internal const& val) {
    using SrcT = RemoteStartValidationStatus_Internal;
    using TarT = RemoteStartValidationStatus_External;
    switch (val) {
        enum_case(Accepted);
        enum_case(Rejected);
    }
    throw std::out_of_range(
        "Unexpected value for everest::lib::API::V1_0::types::ocpp::RemoteStartValidationStatus_Internal");
}

RemoteStartValidationRequest_Internal to_internal_api(RemoteStartValidationRequest_External const& val) {
    RemoteStartValidationRequest_Internal result;
    result.request_id = val.request_id;
    result.ocpp_version = to_internal_api(val.ocpp_version);
    result.id_token = auth::to_internal_api(val.id_token);
    result.group_id_token =
        srcToTarOpt(val.group_id_token, [](const auto& token) { return auth::to_internal_api(token); });
    result.evse_id = val.evse_id;
    result.remote_start_id = val.remote_start_id;
    return result;
}

RemoteStartValidationRequest_External to_external_api(RemoteStartValidationRequest_Internal const& val) {
    RemoteStartValidationRequest_External result;
    result.request_id = val.request_id;
    result.ocpp_version = to_external_api(val.ocpp_version);
    result.id_token = auth::to_external_api(val.id_token);
    result.group_id_token =
        srcToTarOpt(val.group_id_token, [](const auto& token) { return auth::to_external_api(token); });
    result.evse_id = val.evse_id;
    result.remote_start_id = val.remote_start_id;
    return result;
}

RemoteStartValidationResponse_Internal to_internal_api(RemoteStartValidationResponse_External const& val) {
    RemoteStartValidationResponse_Internal result;
    result.request_id = val.request_id;
    result.status = to_internal_api(val.status);
    result.status_info =
        srcToTarOpt(val.status_info, [](const auto& status_info) { return to_internal_api(status_info); });
    return result;
}

RemoteStartValidationResponse_External to_external_api(RemoteStartValidationResponse_Internal const& val) {
    RemoteStartValidationResponse_External result;
    result.request_id = val.request_id;
    result.status = to_external_api(val.status);
    result.status_info =
        srcToTarOpt(val.status_info, [](const auto& status_info) { return to_external_api(status_info); });
    return result;
}

RemoteStartResult_Internal to_internal_api(RemoteStartResult_External const& val) {
    RemoteStartResult_Internal result;
    result.request_id = val.request_id;
    result.status = to_internal_api(val.status);
    result.status_info =
        srcToTarOpt(val.status_info, [](const auto& status_info) { return to_internal_api(status_info); });
    return result;
}

RemoteStartResult_External to_external_api(RemoteStartResult_Internal const& val) {
    RemoteStartResult_External result;
    result.request_id = val.request_id;
    result.status = to_external_api(val.status);
    result.status_info =
        srcToTarOpt(val.status_info, [](const auto& status_info) { return to_external_api(status_info); });
    return result;
}

} // namespace everest::lib::API::V1_0::types::ocpp
