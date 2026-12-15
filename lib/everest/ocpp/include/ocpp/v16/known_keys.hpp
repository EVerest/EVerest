// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#ifndef OCPP_V16_KNOWN_KEYS_HPP
#define OCPP_V16_KNOWN_KEYS_HPP

#include "ocpp/v16/types.hpp"
#include "ocpp/v2/ctrlr_component_variables.hpp"
#include "ocpp/v2/ocpp_enums.hpp"
#include "ocpp/v2/ocpp_types.hpp"

#include <cstdint>
#include <optional>
#include <string_view>
#include <tuple>

namespace ocpp::v16::keys {

// clang-format off
// ============================================================================
// Standard OCPP 1.6 keys
// ============================================================================

// SupportedMeasurands is collected from the following valuesList elements
// - AlignedDataMeasurands
// - AlignedDataTxEndedMeasurands
// - SampledDataTxEndedMeasurands
// - SampledDataTxStartedMeasurands
// - SampledDataTxUpdatedMeasurands

#define MAPPING_STANDARD(mapping) \
    mapping(AllowOfflineTxForUnknownId, OfflineTxForUnknownIdEnabled) \
    mapping(AuthorizationCacheEnabled, AuthCacheCtrlrEnabled) \
    mapping(AuthorizeRemoteTxRequests, AuthorizeRemoteStart) \
    mapping(ClockAlignedDataInterval, AlignedDataInterval) \
    mapping(ConnectionTimeOut, EVConnectionTimeOut) \
    mapping(HeartbeatInterval, HeartbeatInterval) \
    mapping(LocalAuthorizeOffline, LocalAuthorizeOffline) \
    mapping(LocalPreAuthorize, LocalPreAuthorize) \
    mapping(MaxEnergyOnInvalidId, MaxEnergyOnInvalidId) \
    mapping(MeterValuesAlignedData, AlignedDataMeasurands) \
    mapping(MeterValuesSampledData, SampledDataTxUpdatedMeasurands) \
    mapping(MeterValueSampleInterval, SampledDataTxUpdatedInterval) \
    mapping(ResetRetries, ResetRetries) \
    mapping(StopTransactionOnEVSideDisconnect, StopTxOnEVSideDisconnect) \
    mapping(StopTransactionOnInvalidId, StopTxOnInvalidId) \
    mapping(StopTxnAlignedData, AlignedDataTxEndedMeasurands) \
    mapping(StopTxnSampledData, SampledDataTxEndedMeasurands) \
    mapping(TransactionMessageAttempts, MessageAttempts) \
    mapping(TransactionMessageRetryInterval, MessageAttemptInterval) \
    mapping(UnlockConnectorOnEVSideDisconnect, UnlockOnEVSideDisconnect) \
    mapping(WebSocketPingInterval, WebSocketPingInterval) \
    mapping(LocalAuthListEnabled, LocalAuthListCtrlrEnabled) \
    mapping(SendLocalListMaxLength, ItemsPerMessageSendLocalList) \
    mapping(ChargeProfileMaxStackLevel, ChargingProfileMaxStackLevel) \
    mapping(ChargingScheduleAllowedChargingRateUnit, ChargingScheduleChargingRateUnit) \
    mapping(ChargingScheduleMaxPeriods, PeriodsPerSchedule) \
    mapping(ConnectorSwitch3to1PhaseSupported, Phases3to1) \
    mapping(SupportedFileTransferProtocols, FileTransferProtocols)

// ============================================================================
// Internal configuration keys
// ============================================================================

#define MAPPING_INTERNAL(mapping) \
    mapping(ChargeBoxSerialNumber, ChargeBoxSerialNumber) \
    mapping(ChargePointModel, ChargePointModel) \
    mapping(ChargePointSerialNumber, ChargePointSerialNumber) \
    mapping(ChargePointVendor, ChargePointVendor) \
    mapping(FirmwareVersion, FirmwareVersion) \
    mapping(ICCID, ICCID) \
    mapping(IFace, IFace) \
    mapping(IMSI, IMSI) \
    mapping(MeterSerialNumber, MeterSerialNumber) \
    mapping(MeterType, MeterType) \
    mapping(SupportedCiphers12, SupportedCiphers12) \
    mapping(SupportedCiphers13, SupportedCiphers13) \
    mapping(UseTPM, UseTPM) \
    mapping(UseTPMSeccLeafCertificate, UseTPMSeccLeafCertificate) \
    mapping(RetryBackoffRandomRange, RetryBackOffRandomRange) \
    mapping(RetryBackoffRepeatTimes, RetryBackOffRepeatTimes) \
    mapping(AuthorizeConnectorZeroOnConnectorOne,AuthorizeConnectorZeroOnConnectorOne) \
    mapping(LogMessages, LogMessages) \
    mapping(LogMessagesRaw, LogMessagesRaw) \
    mapping(LogMessagesFormat, LogMessagesFormat) \
    mapping(LogRotation, LogRotation) \
    mapping(LogRotationDateSuffix, LogRotationDateSuffix) \
    mapping(LogRotationMaximumFileSize, LogRotationMaximumFileSize) \
    mapping(LogRotationMaximumFileCount, LogRotationMaximumFileCount) \
    mapping(SupportedChargingProfilePurposeTypes,SupportedChargingProfilePurposeTypes) \
    mapping(IgnoredProfilePurposesOffline, IgnoredProfilePurposesOffline) \
    mapping(MaxCompositeScheduleDuration, MaxCompositeScheduleDuration) \
    mapping(CompositeScheduleDefaultLimitAmps, CompositeScheduleDefaultLimitAmps) \
    mapping(CompositeScheduleDefaultLimitWatts, CompositeScheduleDefaultLimitWatts) \
    mapping(CompositeScheduleDefaultNumberPhases, CompositeScheduleDefaultNumberPhases) \
    mapping(SupplyVoltage, SupplyVoltage) \
    mapping(WebsocketPingPayload, WebsocketPingPayload) \
    mapping(WebsocketPongTimeout, WebsocketPongTimeout) \
    mapping(UseSslDefaultVerifyPaths, UseSslDefaultVerifyPaths) \
    mapping(VerifyCsmsCommonName, VerifyCsmsCommonName) \
    mapping(VerifyCsmsAllowWildcards, VerifyCsmsAllowWildcards) \
    mapping(ReportSuspendedEVSEReasonChange, ReportSuspendedEVSEReasonChange) \
    mapping(OcspRequestInterval, OcspRequestInterval) \
    mapping(SeccLeafSubjectCommonName, ISO15118CtrlrSeccId) \
    mapping(SeccLeafSubjectCountry, ISO15118CtrlrCountryName) \
    mapping(SeccLeafSubjectOrganization, ISO15118CtrlrOrganizationName) \
    mapping(QueueAllMessages, QueueAllMessages) \
    mapping(MessageTypesDiscardForQueueing, MessageTypesDiscardForQueueing) \
    mapping(MessageQueueSizeThreshold, MessageQueueSizeThreshold) \
    mapping(MaxMessageSize, MaxMessageSize) \
    mapping(MaxIncomingMessageSize, MaxIncomingMessageSize) \
    mapping(TLSKeylogFile, TLSKeylogFile) \
    mapping(EnableTLSKeylog, EnableTLSKeylog) \
    mapping(RetryBackoffWaitMinimum, RetryBackOffWaitMinimum)

// ============================================================================
// VariableCharacteristics.maxLimit mappings
// These OCPP 1.6 read-only length/limit keys map to VariableCharacteristics.maxLimit
// in OCPP 2.x
// ============================================================================

#define MAPPING_MAX_LIMIT(mapping) \
    mapping(MeterValuesAlignedDataMaxLength, AlignedDataMeasurands) \
    mapping(MeterValuesSampledDataMaxLength, SampledDataTxUpdatedMeasurands) \
    mapping(StopTxnAlignedDataMaxLength, AlignedDataTxEndedMeasurands) \
    mapping(StopTxnSampledDataMaxLength, SampledDataTxEndedMeasurands) \
    mapping(LocalAuthListMaxLength, LocalAuthListCtrlrEntries) \
    mapping(MaxChargingProfilesInstalled, EntriesChargingProfiles) \
    mapping(CertificateStoreMaxLength, CertificateEntries)

// ============================================================================
// Security Section
// ============================================================================

#define MAPPING_SECURITY(mapping) \
    mapping(AdditionalRootCertificateCheck, AdditionalRootCertificateCheck) \
    mapping(CertificateSignedMaxChainSize, MaxCertificateChainSize) \
    mapping(CpoName, OrganizationName) \
    mapping(CertSigningWaitMinimum, CertSigningWaitMinimum) \
    mapping(CertSigningRepeatTimes, CertSigningRepeatTimes)

// ============================================================================
// PnC Section
// ============================================================================

#define MAPPING_PNC(mapping) \
    mapping(ISO15118PnCEnabled, PnCEnabled) \
    mapping(CentralContractValidationAllowed, CentralContractValidationAllowed) \
    mapping(ContractValidationOffline, ContractValidationOffline)

// ============================================================================
// CostAndPrice Section
// ============================================================================

#define MAPPING_COST(mapping) \
    mapping(NumberOfDecimalsForCostValues, NumberOfDecimalsForCostValues) \
    mapping(CustomDisplayCostAndPrice, CustomImplementationCaliforniaPricingEnabled) \
    mapping(CustomMultiLanguageMessages, CustomImplementationMultiLanguageEnabled) \
    mapping(TimeOffset, TimeOffset) \
    mapping(NextTimeOffsetTransitionDateTime, NextTimeOffsetTransitionDateTime) \
    mapping(TimeOffsetNextTransition, TimeOffsetNextTransition)

// ============================================================================
// Mavericks Section - OCPP 1.6 keys without direct OCPP 2.x equivalents
// ============================================================================

#define MAPPING_MISC(mapping) \
    mapping(BlinkRepeat, BlinkRepeat) \
    mapping(ConnectorPhaseRotation, ConnectorPhaseRotation) \
    mapping(ConnectorPhaseRotationMaxLength, ConnectorPhaseRotationMaxLength) \
    mapping(GetConfigurationMaxKeys, GetConfigurationMaxKeys) \
    mapping(LightIntensity, LightIntensity) \
    mapping(MinimumStatusDuration, MinimumStatusDuration) \
    mapping(SupportedFeatureProfiles, SupportedFeatureProfiles) \
    mapping(SupportedFeatureProfilesMaxLength, SupportedFeatureProfilesMaxLength) \
    mapping(ReserveConnectorZeroSupported, ReserveConnectorZeroSupported) \
    mapping(AllowChargingProfileWithoutStartSchedule, AllowChargingProfileWithoutStartSchedule) \
    mapping(WaitForStopTransactionsOnResetTimeout, WaitForStopTransactionsOnResetTimeout) \
    mapping(SwitchSecurityProfileConnectionTimeout, SwitchSecurityProfileConnectionTimeout) \
    mapping(StopTransactionIfUnlockNotSupported, StopTransactionIfUnlockNotSupported) \
    mapping(RejectRemoteStartTransactionWithoutConnectorId, RejectRemoteStartTransactionWithoutConnectorId) \
    mapping(BootNotificationAfterNetworkProfileSwitch, BootNotificationAfterNetworkProfileSwitch) \
    mapping(UnlockOnEVSideDisconnectWhenOffline, UnlockOnEVSideDisconnectWhenOffline) \
    mapping(RemoteStartTransactionWithoutConnectorIdFindFirst, RemoteStartTransactionWithoutConnectorIdFindFirst) \
    mapping(MeterPublicKeys, MeterPublicKeys) \
    mapping(DisableSecurityEventNotifications, DisableSecurityEventNotifications) \
    mapping(ISO15118CertificateManagementEnabled, ISO15118CertificateManagementEnabled) \
    mapping(DefaultPrice, DefaultPrice) \
    mapping(DefaultPriceText, DefaultPriceText) \
    mapping(CustomIdleFeeAfterStop, CustomIdleFeeAfterStop) \
    mapping(SupportedLanguages, SupportedLanguages) \
    mapping(Language, Language) \
    mapping(WaitForSetUserPriceTimeout, WaitForSetUserPriceTimeout) \
    mapping(NumberOfConnectors, NumberOfConnectors) \
    mapping(ConnectorEvseIds, ConnectorEvseIds) \
    mapping(ReportClearedErrors, ReportClearedErrors) \


#define MAPPING_ALL(mapping) \
    MAPPING_MISC(mapping) \
    MAPPING_STANDARD(mapping) \
    MAPPING_INTERNAL(mapping) \
    MAPPING_SECURITY(mapping) \
    MAPPING_PNC(mapping) \
    MAPPING_COST(mapping) \
    MAPPING_MAX_LIMIT(mapping)

#define FOR_ALL_MAPPED_KEYS(key) \
    key(Core, AllowOfflineTxForUnknownId) \
    key(Core, AuthorizationCacheEnabled) \
    key(Core, AuthorizeRemoteTxRequests) \
    key(Core, BlinkRepeat) \
    key(Core, ClockAlignedDataInterval) \
    key(Core, ConnectionTimeOut) \
    key(Core, ConnectorPhaseRotation) \
    key(Core, ConnectorPhaseRotationMaxLength) \
    key(Core, GetConfigurationMaxKeys) \
    key(Core, HeartbeatInterval) \
    key(Core, LightIntensity) \
    key(Core, LocalAuthorizeOffline) \
    key(Core, LocalPreAuthorize) \
    key(Core, MaxEnergyOnInvalidId) \
    key(Core, MeterValuesAlignedData) \
    key(Core, MeterValuesAlignedDataMaxLength) \
    key(Core, MeterValueSampleInterval) \
    key(Core, MeterValuesSampledData) \
    key(Core, MeterValuesSampledDataMaxLength) \
    key(Core, MinimumStatusDuration) \
    key(Core, NumberOfConnectors) \
    key(Core, ResetRetries) \
    key(Core, StopTransactionOnEVSideDisconnect) \
    key(Core, StopTransactionOnInvalidId) \
    key(Core, StopTxnAlignedData) \
    key(Core, StopTxnAlignedDataMaxLength) \
    key(Core, StopTxnSampledData) \
    key(Core, StopTxnSampledDataMaxLength) \
    key(Core, SupportedFeatureProfiles) \
    key(Core, SupportedFeatureProfilesMaxLength) \
    key(Core, TransactionMessageAttempts) \
    key(Core, TransactionMessageRetryInterval) \
    key(Core, UnlockConnectorOnEVSideDisconnect) \
    key(Core, WebSocketPingInterval) \
    key(CostAndPrice, CustomDisplayCostAndPrice) \
    key(CostAndPrice, CustomIdleFeeAfterStop) \
    key(CostAndPrice, CustomMultiLanguageMessages) \
    key(CostAndPrice, DefaultPrice) \
    key(CostAndPrice, DefaultPriceText) \
    key(CostAndPrice, Language) \
    key(CostAndPrice, NextTimeOffsetTransitionDateTime) \
    key(CostAndPrice, NumberOfDecimalsForCostValues) \
    key(CostAndPrice, SupportedLanguages) \
    key(CostAndPrice, TimeOffset) \
    key(CostAndPrice, TimeOffsetNextTransition) \
    key(CostAndPrice, WaitForSetUserPriceTimeout) \
    key(FirmwareManagement, SupportedFileTransferProtocols) \
    key(Internal, AllowChargingProfileWithoutStartSchedule) \
    key(Internal, AuthorizeConnectorZeroOnConnectorOne) \
    key(Internal, BootNotificationAfterNetworkProfileSwitch) \
    key(Internal, UnlockOnEVSideDisconnectWhenOffline) \
    key(Internal, ChargeBoxSerialNumber) \
    key(Internal, ChargePointModel) \
    key(Internal, ChargePointSerialNumber) \
    key(Internal, ChargePointVendor) \
    key(Internal, ConnectorEvseIds) \
    key(Internal, CompositeScheduleDefaultLimitAmps) \
    key(Internal, CompositeScheduleDefaultLimitWatts) \
    key(Internal, CompositeScheduleDefaultNumberPhases) \
    key(Internal, EnableTLSKeylog) \
    key(Internal, FirmwareVersion) \
    key(Internal, ICCID) \
    key(Internal, IFace) \
    key(Internal, IgnoredProfilePurposesOffline) \
    key(Internal, IMSI) \
    key(Internal, LogMessages) \
    key(Internal, LogMessagesFormat) \
    key(Internal, LogMessagesRaw) \
    key(Internal, LogRotation) \
    key(Internal, LogRotationDateSuffix) \
    key(Internal, LogRotationMaximumFileCount) \
    key(Internal, LogRotationMaximumFileSize) \
    key(Internal, MaxCompositeScheduleDuration) \
    key(Internal, MaxIncomingMessageSize) \
    key(Internal, MaxMessageSize) \
    key(Internal, MessageQueueSizeThreshold) \
    key(Internal, MessageTypesDiscardForQueueing) \
    key(Internal, MeterPublicKeys) \
    key(Internal, MeterSerialNumber) \
    key(Internal, MeterType) \
    key(Internal, OcspRequestInterval) \
    key(Internal, QueueAllMessages) \
    key(Internal, RejectRemoteStartTransactionWithoutConnectorId) \
    key(Internal, RemoteStartTransactionWithoutConnectorIdFindFirst) \
    key(Internal, ReportClearedErrors) \
    key(Internal, ReportSuspendedEVSEReasonChange) \
    key(Internal, RetryBackoffRandomRange) \
    key(Internal, RetryBackoffRepeatTimes) \
    key(Internal, RetryBackoffWaitMinimum) \
    key(Internal, SeccLeafSubjectCommonName) \
    key(Internal, SeccLeafSubjectCountry) \
    key(Internal, SeccLeafSubjectOrganization) \
    key(Internal, StopTransactionIfUnlockNotSupported) \
    key(Internal, SupplyVoltage) \
    key(Internal, SupportedChargingProfilePurposeTypes) \
    key(Internal, SupportedCiphers12) \
    key(Internal, SupportedCiphers13) \
    key(Internal, SwitchSecurityProfileConnectionTimeout) \
    key(Internal, TLSKeylogFile) \
    key(Internal, UseSslDefaultVerifyPaths) \
    key(Internal, UseTPM) \
    key(Internal, UseTPMSeccLeafCertificate) \
    key(Internal, VerifyCsmsAllowWildcards) \
    key(Internal, VerifyCsmsCommonName) \
    key(Internal, WaitForStopTransactionsOnResetTimeout) \
    key(Internal, WebsocketPingPayload) \
    key(Internal, WebsocketPongTimeout) \
    key(LocalAuthListManagement, LocalAuthListEnabled) \
    key(LocalAuthListManagement, LocalAuthListMaxLength) \
    key(LocalAuthListManagement, SendLocalListMaxLength) \
    key(PnC, CentralContractValidationAllowed) \
    key(PnC, CertSigningRepeatTimes) \
    key(PnC, CertSigningWaitMinimum) \
    key(PnC, ContractValidationOffline) \
    key(PnC, ISO15118CertificateManagementEnabled) \
    key(PnC, ISO15118PnCEnabled) \
    key(Reservation, ReserveConnectorZeroSupported) \
    key(Security, AdditionalRootCertificateCheck) \
    key(Security, CertificateSignedMaxChainSize) \
    key(Security, CertificateStoreMaxLength) \
    key(Security, CpoName) \
    key(Security, DisableSecurityEventNotifications) \
    key(SmartCharging, ChargeProfileMaxStackLevel) \
    key(SmartCharging, ChargingScheduleAllowedChargingRateUnit) \
    key(SmartCharging, ChargingScheduleMaxPeriods) \
    key(SmartCharging, ConnectorSwitch3to1PhaseSupported) \
    key(SmartCharging, MaxChargingProfilesInstalled)

// these keys have no OCPP 2.x mapping and are excluded from the generic conversion
#define FOR_ALL_UNMAPPED_KEYS(key) \
    key(Internal, SupportedMeasurands) \
    key(Internal, CentralSystemURI) \
    key(Internal, ChargePointId) \
    key(Internal, HostName) \
    key(Security, AuthorizationKey) \
    key(Security, SecurityProfile)

#define FOR_ALL_KEYS(key) \
    FOR_ALL_MAPPED_KEYS(key) \
    FOR_ALL_UNMAPPED_KEYS(key)
// clang-format on

#define VALUE(a, b) b,

enum class valid_keys : std::uint8_t {
    FOR_ALL_KEYS(VALUE)
};

enum class sections : std::uint8_t {
    Core,
    CostAndPrice,
    FirmwareManagement,
    Internal,
    LocalAuthListManagement,
    PnC,
    Reservation,
    Security,
    SmartCharging,
    Custom,
};

#undef VALUE

#define MAX_LIMIT_ENTRY(a, b) {valid_keys::a, &ocpp::v2::ControllerComponentVariables::b},
using MaxLimitEntry = std::pair<valid_keys, const ocpp::v2::ComponentVariable*>;
inline const MaxLimitEntry max_limit_entries[] = {MAPPING_MAX_LIMIT(MAX_LIMIT_ENTRY)};
#undef MAX_LIMIT_ENTRY

std::optional<valid_keys> convert(const std::string_view& str);
std::string_view convert(valid_keys key);
sections to_section(valid_keys key);
std::string_view to_section_string_view(valid_keys key);
bool is_readonly(valid_keys key);
inline bool is_in_section(sections section, valid_keys key) {
    return to_section(key) == section;
}
bool is_hidden(valid_keys key);
std::optional<ocpp::v16::SupportedFeatureProfiles> get_profile(valid_keys key);

using DeviceModel_CV = std::optional<std::pair<ocpp::v2::Component, ocpp::v2::Variable>>;
DeviceModel_CV convert_v2(const std::string_view& str);
DeviceModel_CV convert_v2(valid_keys key);
std::optional<std::string> convert_v2(const ocpp::v2::Component& component, const ocpp::v2::Variable& variable,
                                      ocpp::v2::AttributeEnum attribute);

bool is_max_limit_key(valid_keys key);

} // namespace ocpp::v16::keys

#endif // OCPP_V16_KNOWN_KEYS_HPP
