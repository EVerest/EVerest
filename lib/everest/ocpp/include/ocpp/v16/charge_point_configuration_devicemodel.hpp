// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#ifndef OCPP_V16_CHARGE_POINT_CONFIGURATION_DEVICEMODEL_HPP
#define OCPP_V16_CHARGE_POINT_CONFIGURATION_DEVICEMODEL_HPP

#include <ocpp/v16/charge_point_configuration_base.hpp>
#include <ocpp/v16/charge_point_configuration_connectivity.hpp>
#include <ocpp/v16/known_keys.hpp>
#include <ocpp/v16/types.hpp>
#include <ocpp/v16/variable_resolver.hpp>
#include <ocpp/v2/ocpp16_key_mappings.hpp>

#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace ocpp {
namespace v2 {
class DeviceModelVariablesInterface;
}
namespace v16 {
namespace utils {
class OrderedUniqueStringList;
}

/// \brief contains the configuration of the charge point
class ChargePointConfigurationDeviceModel : private ChargePointConfigurationBase,
                                            public ChargePointConfigurationConnectivity {
public:
    using SetResult = v2::SetVariableStatusEnum;
    /// \brief Whether the variables that \p owner registers at runtime can be given an OCPP 1.6 key
    using RuntimeTargetOwner = std::function<bool(const std::string& owner)>;

protected:
    std::unique_ptr<v2::DeviceModelVariablesInterface> storage;
    VariableResolver resolver;

private:
    ocpp::v2::Ocpp16KeyMappings custom_key_mappings;
    RuntimeTargetOwner runtime_target_owner;

    bool is_mapping_target_owner(const std::string& owner) const;
    /// \brief Whether the variable is in the device model and its owner allows an OCPP 1.6 key on it
    bool is_mapping_target(const v2::Component& component, const v2::Variable& variable) const;
    ocpp::v2::Ocpp16KeyMappings usable_key_mappings() const;

protected:
    SetResult setInternalAllowChargingProfileWithoutStartSchedule(const std::string& value);
    SetResult setInternalCentralSystemURI(const std::string& value);
    SetResult setInternalCompositeScheduleDefaultLimitAmps(const std::string& value);
    SetResult setInternalCompositeScheduleDefaultLimitWatts(const std::string& value);
    SetResult setInternalCompositeScheduleDefaultNumberPhases(const std::string& value);
    SetResult setInternalConnectorEvseIds(const std::string& value);
    SetResult setInternalCustomDisplayCostAndPrice(const std::string& value);
    SetResult setInternalIgnoredProfilePurposesOffline(const std::string& value);
    SetResult setInternalOcspRequestInterval(const std::string& value);
    SetResult setInternalRejectRemoteStartTransactionWithoutConnectorId(const std::string& value);
    SetResult setInternalBootNotificationAfterNetworkProfileSwitch(const std::string& value);
    SetResult setInternalRemoteStartTransactionWithoutConnectorIdFindFirst(const std::string& value);
    SetResult setInternalReportSuspendedEVSEReasonChange(const std::string& value);
    SetResult setInternalRetryBackoffRandomRange(const std::string& value);
    SetResult setInternalRetryBackoffRepeatTimes(const std::string& value);
    SetResult setInternalRetryBackoffWaitMinimum(const std::string& value);
    SetResult setInternalSeccLeafSubjectCommonName(const std::string& value);
    SetResult setInternalSeccLeafSubjectCountry(const std::string& value);
    SetResult setInternalSeccLeafSubjectOrganization(const std::string& value);
    SetResult setInternalStopTransactionIfUnlockNotSupported(const std::string& value);
    SetResult setInternalSupplyVoltage(const std::string& value);
    SetResult setInternalSwitchSecurityProfileConnectionTimeout(const std::string& value);
    SetResult setInternalVerifyCsmsAllowWildcards(const std::string& value);
    SetResult setInternalWaitForStopTransactionsOnResetTimeout(const std::string& value);

    SetResult setInternalAllowOfflineTxForUnknownId(const std::string& value);
    SetResult setInternalAuthorizationCacheEnabled(const std::string& value);
    SetResult setInternalAuthorizeRemoteTxRequests(const std::string& value);
    SetResult setInternalBlinkRepeat(const std::string& value);
    SetResult setInternalClockAlignedDataInterval(const std::string& value);
    SetResult setInternalConnectionTimeOut(const std::string& value);
    SetResult setInternalConnectorPhaseRotation(const std::string& value);
    SetResult setInternalHeartbeatInterval(const std::string& value);
    SetResult setInternalLightIntensity(const std::string& value);
    SetResult setInternalLocalAuthorizeOffline(const std::string& value);
    SetResult setInternalLocalPreAuthorize(const std::string& value);
    SetResult setInternalMaxEnergyOnInvalidId(const std::string& value);
    SetResult setInternalMeterValuesAlignedData(const std::string& value);
    SetResult setInternalMeterValuesSampledData(const std::string& value);
    SetResult setInternalMeterValueSampleInterval(const std::string& value);
    SetResult setInternalMinimumStatusDuration(const std::string& value);
    SetResult setInternalResetRetries(const std::string& value);
    SetResult setInternalStopTransactionOnInvalidId(const std::string& value);
    SetResult setInternalStopTxnAlignedData(const std::string& value);
    SetResult setInternalStopTxnSampledData(const std::string& value);
    SetResult setInternalTransactionMessageAttempts(const std::string& value);
    SetResult setInternalTransactionMessageRetryInterval(const std::string& value);
    SetResult setInternalUnlockConnectorOnEVSideDisconnect(const std::string& value);
    SetResult setInternalWebsocketPingInterval(const std::string& value);

    SetResult setInternalAuthorizationKey(const std::string& value);
    SetResult setInternalCpoName(const std::string& value);
    SetResult setInternalDisableSecurityEventNotifications(const std::string& value);
    SetResult setInternalSecurityProfile(const std::string& value);

    SetResult setInternalISO15118CertificateManagementEnabled(const std::string& value);
    SetResult setInternalLocalAuthListEnabled(const std::string& value);

    SetResult setInternalContractValidationOffline(const std::string& value);
    SetResult setInternalCentralContractValidationAllowed(const std::string& value);
    SetResult setInternalCertSigningRepeatTimes(const std::string& value);
    SetResult setInternalCertSigningWaitMinimum(const std::string& value);
    SetResult setInternalISO15118PnCEnabled(const std::string& value);

    SetResult setInternalCustomIdleFeeAfterStop(const std::string& value);
    SetResult setInternalDefaultPrice(const std::string& value);
    SetResult setInternalDefaultPriceText(const std::string& key, const std::string& value);
    SetResult setInternalDisplayTimeOffset(const std::string& value);
    SetResult setInternalLanguage(const std::string& value);
    SetResult setInternalNextTimeOffsetTransitionDateTime(const std::string& value);
    SetResult setInternalTimeOffsetNextTransition(const std::string& value);
    SetResult setInternalWaitForSetUserPriceTimeout(const std::string& value);

    std::string calculateSupportedMeasurands();

public:
    /// \brief When the key mapping, the supported feature profiles and the measurands are read from the device model
    enum class Load {
        OnConstruction,
        Deferred, ///< by load(), so that values registered with the device model in between are included
    };

    /// \param custom_key_mappings The entries apply to targets that the component configuration defines and, with
    /// \p runtime_target_owner, to targets of the owners it accepts. Such an owner may register the target of a custom
    /// key after load(); the target of a built-in key it must register before.
    explicit ChargePointConfigurationDeviceModel(
        const std::string_view& ocpp_main_path,
        std::unique_ptr<v2::DeviceModelVariablesInterface> device_model_interface,
        ocpp::v2::Ocpp16KeyMappings custom_key_mappings = {}, Load load_mode = Load::OnConstruction,
        RuntimeTargetOwner runtime_target_owner = {});
    virtual ~ChargePointConfigurationDeviceModel() = default;

    /// \brief Applies the usable entries of the key mapping and reads the supported feature profiles and measurands
    /// from the device model, replacing those read before. Call it before any other member when constructed with
    /// Load::Deferred.
    void load();

    /// \brief The device model backing this configuration.
    v2::DeviceModelVariablesInterface& get_device_model() {
        return *storage;
    }

    /// \brief The key mapping in effect, without the entries whose target cannot hold the key's value (see
    /// v2::usable_key_mappings).
    const VariableResolver& get_variable_resolver() const {
        return resolver;
    }

    /// \brief The key mapping, to add and remove the keys of device model owners. load() keeps them.
    VariableResolver& get_variable_resolver() {
        return resolver;
    }

    void check_integrity(int32_t expected_number_of_connectors) override;

    // UserConfig and Internal
    std::string getSerialNumber() override;
    std::optional<CiString<25>> getChargeBoxSerialNumber() override;
    std::optional<CiString<25>> getChargePointSerialNumber() override;
    CiString<50> getFirmwareVersion() override;
    std::optional<CiString<20>> getICCID() override;
    std::optional<CiString<20>> getIMSI() override;
    std::optional<CiString<25>> getMeterSerialNumber() override;
    std::optional<CiString<25>> getMeterType() override;

    std::optional<KeyValue> getChargeBoxSerialNumberKeyValue() override;
    KeyValue getFirmwareVersionKeyValue() override;

    std::optional<KeyValue> getChargePointSerialNumberKeyValue() override;
    std::optional<KeyValue> getICCIDKeyValue() override;
    std::optional<KeyValue> getIMSIKeyValue() override;
    std::optional<KeyValue> getMeterSerialNumberKeyValue() override;
    std::optional<KeyValue> getMeterTypeKeyValue() override;

    void setChargepointInformation(const std::string& chargePointVendor, const std::string& chargePointModel,
                                   const std::optional<std::string>& chargePointSerialNumber,
                                   const std::optional<std::string>& chargeBoxSerialNumber,
                                   const std::optional<std::string>& firmwareVersion) override;
    void setChargepointMeterInformation(const std::optional<std::string>& meterSerialNumber,
                                        const std::optional<std::string>& meterType) override;
    void setChargepointModemInformation(const std::optional<std::string>& ICCID,
                                        const std::optional<std::string>& IMSI) override;

    // Internal
    std::string getCentralSystemURI() override;
    std::string getChargePointId() override;
    std::string getSupportedCiphers12() override;
    std::string getSupportedCiphers13() override;
    std::string getSupportedMeasurands() override;
    std::string getTLSKeylogFile() override;
    std::string getWebsocketPingPayload() override;

    CiString<20> getChargePointModel() override;
    CiString<20> getChargePointVendor() override;

    bool getAuthorizeConnectorZeroOnConnectorOne() override;
    bool getEnableTLSKeylog() override;
    bool getLogMessages() override;
    bool getLogMessagesRaw() override;
    bool getLogRotation() override;
    bool getLogRotationDateSuffix() override;
    bool getReportSuspendedEVSEReasonChange() override;
    bool getStopTransactionIfUnlockNotSupported() override;
    bool getUseSslDefaultVerifyPaths() override;
    bool getUseTPM() override;
    bool getUseTPMSeccLeafCertificate() override;
    bool getVerifyCsmsAllowWildcards() override;
    bool getVerifyCsmsCommonName() override;

    int getMaxMessageSize() override;
    int getMaxIncomingMessageSize() override;

    std::int32_t getMaxCompositeScheduleDuration() override;
    std::int32_t getOcspRequestInterval() override;
    std::int32_t getRetryBackoffRandomRange() override;
    std::int32_t getRetryBackoffRepeatTimes() override;
    std::int32_t getRetryBackoffWaitMinimum() override;
    std::int32_t getWaitForStopTransactionsOnResetTimeout() override;
    std::int32_t getWebsocketPongTimeout() override;

    std::uint64_t getLogRotationMaximumFileCount() override;
    std::uint64_t getLogRotationMaximumFileSize() override;

    std::vector<std::string> getLogMessagesFormat() override;
    std::vector<ChargingProfilePurposeType> getIgnoredProfilePurposesOffline() override;
    std::vector<ChargingProfilePurposeType> getSupportedChargingProfilePurposeTypes() override;

    std::optional<std::string> getConnectorEvseIds() override;
    std::optional<std::string> getHostName() override;
    std::optional<std::string> getIFace() override;
    std::optional<std::string> getMessageTypesDiscardForQueueing() override;
    std::optional<std::string> getSeccLeafSubjectCommonName() override;
    std::optional<std::string> getSeccLeafSubjectCountry() override;
    std::optional<std::string> getSeccLeafSubjectOrganization() override;
    std::optional<bool> getAllowChargingProfileWithoutStartSchedule() override;
    std::optional<bool> getQueueAllMessages() override;
    std::optional<bool> getRejectRemoteStartTransactionWithoutConnectorId() override;
    std::optional<bool> getBootNotificationAfterNetworkProfileSwitch() override;
    std::optional<bool> getRemoteStartTransactionWithoutConnectorIdFindFirst() override;
    std::optional<bool> getReportClearedErrors() override;
    std::optional<int> getMessageQueueSizeThreshold() override;
    std::optional<std::int32_t> getCompositeScheduleDefaultLimitAmps() override;
    std::optional<std::int32_t> getCompositeScheduleDefaultLimitWatts() override;
    std::optional<std::int32_t> getCompositeScheduleDefaultNumberPhases() override;
    std::optional<std::int32_t> getSupplyVoltage() override;
    std::optional<std::int32_t> getSwitchSecurityProfileConnectionTimeout() override;
    std::optional<std::vector<KeyValue>> getAllMeterPublicKeyKeyValues() override;

    std::set<MessageType> getSupportedMessageTypesSending() override;
    std::set<MessageType> getSupportedMessageTypesReceiving() override;

    KeyValue getAuthorizeConnectorZeroOnConnectorOneKeyValue() override;
    KeyValue getCentralSystemURIKeyValue() override;
    KeyValue getChargePointIdKeyValue() override;
    KeyValue getChargePointModelKeyValue() override;
    KeyValue getChargePointVendorKeyValue() override;
    KeyValue getLogMessagesFormatKeyValue() override;
    KeyValue getLogMessagesKeyValue() override;
    KeyValue getLogMessagesRawKeyValue() override;
    KeyValue getLogRotationDateSuffixKeyValue() override;
    KeyValue getLogRotationKeyValue() override;
    KeyValue getLogRotationMaximumFileCountKeyValue() override;
    KeyValue getLogRotationMaximumFileSizeKeyValue() override;
    KeyValue getMaxCompositeScheduleDurationKeyValue() override;
    KeyValue getMaxMessageSizeKeyValue() override;
    KeyValue getMaxIncomingMessageSizeKeyValue() override;
    KeyValue getOcspRequestIntervalKeyValue() override;
    KeyValue getReportSuspendedEVSEReasonChangeKeyValue() override;
    KeyValue getRetryBackoffRandomRangeKeyValue() override;
    KeyValue getRetryBackoffRepeatTimesKeyValue() override;
    KeyValue getRetryBackoffWaitMinimumKeyValue() override;
    KeyValue getStopTransactionIfUnlockNotSupportedKeyValue() override;
    KeyValue getSupportedChargingProfilePurposeTypesKeyValue() override;
    KeyValue getSupportedCiphers12KeyValue() override;
    KeyValue getSupportedCiphers13KeyValue() override;
    KeyValue getSupportedMeasurandsKeyValue() override;
    KeyValue getUseSslDefaultVerifyPathsKeyValue() override;
    KeyValue getVerifyCsmsAllowWildcardsKeyValue() override;
    KeyValue getVerifyCsmsCommonNameKeyValue() override;
    KeyValue getWaitForStopTransactionsOnResetTimeoutKeyValue() override;
    KeyValue getWebsocketPingPayloadKeyValue() override;
    KeyValue getWebsocketPongTimeoutKeyValue() override;
    KeyValue getEnableTLSKeylogKeyValue() override;
    KeyValue getTLSKeylogFileKeyValue() override;
    KeyValue getUseTPMKeyValue() override;
    KeyValue getUseTPMSeccLeafCertificateKeyValue() override;

    std::optional<KeyValue> getAllowChargingProfileWithoutStartScheduleKeyValue() override;
    std::optional<KeyValue> getCompositeScheduleDefaultLimitAmpsKeyValue() override;
    std::optional<KeyValue> getCompositeScheduleDefaultLimitWattsKeyValue() override;
    std::optional<KeyValue> getCompositeScheduleDefaultNumberPhasesKeyValue() override;
    std::optional<KeyValue> getConnectorEvseIdsKeyValue() override;
    std::optional<KeyValue> getHostNameKeyValue() override;
    std::optional<KeyValue> getIFaceKeyValue() override;
    std::optional<KeyValue> getIgnoredProfilePurposesOfflineKeyValue() override;
    std::optional<KeyValue> getMessageTypesDiscardForQueueingKeyValue() override;
    std::optional<KeyValue> getMessageQueueSizeThresholdKeyValue() override;
    std::optional<KeyValue> getPublicKeyKeyValue(std::uint32_t connector_id) override;
    std::optional<KeyValue> getQueueAllMessagesKeyValue() override;
    std::optional<KeyValue> getRejectRemoteStartTransactionWithoutConnectorIdKeyValue() override;
    std::optional<KeyValue> getBootNotificationAfterNetworkProfileSwitchKeyValue() override;
    std::optional<KeyValue> getRemoteStartTransactionWithoutConnectorIdFindFirstKeyValue() override;
    std::optional<KeyValue> getReportClearedErrorsKeyValue() override;
    std::optional<KeyValue> getSeccLeafSubjectCommonNameKeyValue() override;
    std::optional<KeyValue> getSeccLeafSubjectCountryKeyValue() override;
    std::optional<KeyValue> getSeccLeafSubjectOrganizationKeyValue() override;
    std::optional<KeyValue> getSupplyVoltageKeyValue() override;
    std::optional<KeyValue> getSwitchSecurityProfileConnectionTimeoutKeyValue() override;

    void setAllowChargingProfileWithoutStartSchedule(bool allow) override;
    void setCentralSystemURI(const std::string& ocpp_uri) override;
    void setCompositeScheduleDefaultLimitAmps(std::int32_t limit_amps) override;
    void setCompositeScheduleDefaultLimitWatts(std::int32_t limit_watts) override;
    void setCompositeScheduleDefaultNumberPhases(std::int32_t number_phases) override;
    void setConnectorEvseIds(const std::string& connector_evse_ids) override;
    bool setIgnoredProfilePurposesOffline(const std::string& ignored_profile_purposes_offline) override;
    bool setMeterPublicKey(std::int32_t connector_id, const std::string& public_key_pem) override;
    void setOcspRequestInterval(std::int32_t ocsp_request_interval) override;
    void setRejectRemoteStartTransactionWithoutConnectorId(bool reject) override;
    void setBootNotificationAfterNetworkProfileSwitch(bool enabled) override;
    void setRemoteStartTransactionWithoutConnectorIdFindFirst(bool find_first) override;
    void setReportSuspendedEVSEReasonChange(bool report_suspended_evse_reason_change) override;
    void setRetryBackoffRandomRange(std::int32_t retry_backoff_random_range) override;
    void setRetryBackoffRepeatTimes(std::int32_t retry_backoff_repeat_times) override;
    void setRetryBackoffWaitMinimum(std::int32_t retry_backoff_wait_minimum) override;
    void setSeccLeafSubjectCommonName(const std::string& secc_leaf_subject_common_name) override;
    void setSeccLeafSubjectCountry(const std::string& secc_leaf_subject_country) override;
    void setSeccLeafSubjectOrganization(const std::string& secc_leaf_subject_organization) override;
    void setStopTransactionIfUnlockNotSupported(bool stop_transaction_if_unlock_not_supported) override;
    void setSupplyVoltage(std::int32_t supply_voltage) override;
    void setSwitchSecurityProfileConnectionTimeout(std::int32_t switch_security_profile_connection_timeout) override;
    void setVerifyCsmsAllowWildcards(bool verify_csms_allow_wildcards) override;
    void setWaitForStopTransactionsOnResetTimeout(std::int32_t wait_for_stop_transactions_on_reset_timeout) override;

    // Core Profile
    std::string getConnectorPhaseRotation() override;
    std::string getMeterValuesAlignedData() override;
    std::string getMeterValuesSampledData() override;
    std::string getStopTxnAlignedData() override;
    std::string getStopTxnSampledData() override;
    std::string getSupportedFeatureProfiles() override;

    bool getAuthorizeRemoteTxRequests() override;
    bool getLocalAuthorizeOffline() override;
    bool getLocalPreAuthorize() override;
    bool getStopTransactionOnInvalidId() override;
    bool getUnlockConnectorOnEVSideDisconnect() override;

    std::int32_t getClockAlignedDataInterval() override;
    std::int32_t getConnectionTimeOut() override;
    std::int32_t getGetConfigurationMaxKeys() override;
    std::int32_t getHeartbeatInterval() override;
    std::int32_t getMeterValueSampleInterval() override;
    std::int32_t getNumberOfConnectors() override;
    std::int32_t getResetRetries() override;
    std::int32_t getTransactionMessageAttempts() override;
    std::int32_t getTransactionMessageRetryInterval() override;

    std::vector<MeasurandWithPhase> getMeterValuesAlignedDataVector() override;
    std::vector<MeasurandWithPhase> getMeterValuesSampledDataVector() override;

    std::optional<bool> getAllowOfflineTxForUnknownId() override;
    std::optional<bool> getAuthorizationCacheEnabled() override;
    std::optional<bool> getReserveConnectorZeroSupported() override;
    std::optional<bool> getStopTransactionOnEVSideDisconnect() override;
    std::optional<std::int32_t> getBlinkRepeat() override;
    std::optional<std::int32_t> getConnectorPhaseRotationMaxLength() override;
    std::optional<std::int32_t> getLightIntensity() override;
    std::optional<std::int32_t> getMaxEnergyOnInvalidId() override;
    std::optional<std::int32_t> getMeterValuesAlignedDataMaxLength() override;
    std::optional<std::int32_t> getMeterValuesSampledDataMaxLength() override;
    std::optional<std::int32_t> getMinimumStatusDuration() override;
    std::optional<std::int32_t> getStopTxnAlignedDataMaxLength() override;
    std::optional<std::int32_t> getStopTxnSampledDataMaxLength() override;
    std::optional<std::int32_t> getSupportedFeatureProfilesMaxLength() override;
    std::optional<std::int32_t> getWebsocketPingInterval() override;

    std::set<SupportedFeatureProfiles> getSupportedFeatureProfilesSet() override;

    KeyValue getAuthorizeRemoteTxRequestsKeyValue() override;
    KeyValue getClockAlignedDataIntervalKeyValue() override;
    KeyValue getConnectionTimeOutKeyValue() override;
    KeyValue getConnectorPhaseRotationKeyValue() override;
    KeyValue getGetConfigurationMaxKeysKeyValue() override;
    KeyValue getHeartbeatIntervalKeyValue() override;
    KeyValue getLocalAuthorizeOfflineKeyValue() override;
    KeyValue getLocalPreAuthorizeKeyValue() override;
    KeyValue getMeterValuesAlignedDataKeyValue() override;
    KeyValue getMeterValueSampleIntervalKeyValue() override;
    KeyValue getMeterValuesSampledDataKeyValue() override;
    KeyValue getNumberOfConnectorsKeyValue() override;
    KeyValue getResetRetriesKeyValue() override;
    KeyValue getStopTransactionOnInvalidIdKeyValue() override;
    KeyValue getStopTxnAlignedDataKeyValue() override;
    KeyValue getStopTxnSampledDataKeyValue() override;
    KeyValue getSupportedFeatureProfilesKeyValue() override;
    KeyValue getTransactionMessageAttemptsKeyValue() override;
    KeyValue getTransactionMessageRetryIntervalKeyValue() override;
    KeyValue getUnlockConnectorOnEVSideDisconnectKeyValue() override;

    std::optional<KeyValue> getAllowOfflineTxForUnknownIdKeyValue() override;
    std::optional<KeyValue> getAuthorizationCacheEnabledKeyValue() override;
    std::optional<KeyValue> getBlinkRepeatKeyValue() override;
    std::optional<KeyValue> getConnectorPhaseRotationMaxLengthKeyValue() override;
    std::optional<KeyValue> getLightIntensityKeyValue() override;
    std::optional<KeyValue> getMaxEnergyOnInvalidIdKeyValue() override;
    std::optional<KeyValue> getMeterValuesAlignedDataMaxLengthKeyValue() override;
    std::optional<KeyValue> getMeterValuesSampledDataMaxLengthKeyValue() override;
    std::optional<KeyValue> getMinimumStatusDurationKeyValue() override;
    std::optional<KeyValue> getReserveConnectorZeroSupportedKeyValue() override;
    std::optional<KeyValue> getStopTransactionOnEVSideDisconnectKeyValue() override;
    std::optional<KeyValue> getStopTxnAlignedDataMaxLengthKeyValue() override;
    std::optional<KeyValue> getStopTxnSampledDataMaxLengthKeyValue() override;
    std::optional<KeyValue> getSupportedFeatureProfilesMaxLengthKeyValue() override;
    std::optional<KeyValue> getWebsocketPingIntervalKeyValue() override;

    void setAllowOfflineTxForUnknownId(bool enabled) override;
    void setAuthorizationCacheEnabled(bool enabled) override;
    void setAuthorizeRemoteTxRequests(bool enabled) override;
    void setBlinkRepeat(std::int32_t blink_repeat) override;
    void setClockAlignedDataInterval(std::int32_t interval) override;
    void setConnectionTimeOut(std::int32_t timeout) override;
    void setConnectorPhaseRotation(const std::string& connector_phase_rotation) override;
    void setHeartbeatInterval(std::int32_t interval) override;
    void setLightIntensity(std::int32_t light_intensity) override;
    void setLocalAuthorizeOffline(bool local_authorize_offline) override;
    void setLocalPreAuthorize(bool local_pre_authorize) override;
    void setMaxEnergyOnInvalidId(std::int32_t max_energy) override;
    bool setMeterValuesAlignedData(const std::string& meter_values_aligned_data) override;
    bool setMeterValuesSampledData(const std::string& meter_values_sampled_data) override;
    void setMeterValueSampleInterval(std::int32_t interval) override;
    void setMinimumStatusDuration(std::int32_t minimum_status_duration) override;
    void setResetRetries(std::int32_t retries) override;
    void setStopTransactionOnInvalidId(bool stop_transaction_on_invalid_id) override;
    bool setStopTxnAlignedData(const std::string& stop_txn_aligned_data) override;
    bool setStopTxnSampledData(const std::string& stop_txn_sampled_data) override;
    void setTransactionMessageAttempts(std::int32_t attempts) override;
    void setTransactionMessageRetryInterval(std::int32_t retry_interval) override;
    void setUnlockConnectorOnEVSideDisconnect(bool unlock_connector_on_ev_side_disconnect) override;
    void setWebsocketPingInterval(std::int32_t websocket_ping_interval) override;

    // Firmware Management Profile
    std::optional<std::string> getSupportedFileTransferProtocols() override;
    std::optional<KeyValue> getSupportedFileTransferProtocolsKeyValue() override;

    // Smart Charging Profile
    std::string getChargingScheduleAllowedChargingRateUnit() override;
    std::int32_t getChargeProfileMaxStackLevel() override;
    std::int32_t getChargingScheduleMaxPeriods() override;
    std::int32_t getMaxChargingProfilesInstalled() override;

    std::optional<bool> getConnectorSwitch3to1PhaseSupported() override;

    std::vector<ChargingRateUnit> getChargingScheduleAllowedChargingRateUnitVector() override;

    KeyValue getChargeProfileMaxStackLevelKeyValue() override;
    KeyValue getChargingScheduleAllowedChargingRateUnitKeyValue() override;
    KeyValue getChargingScheduleMaxPeriodsKeyValue() override;
    KeyValue getMaxChargingProfilesInstalledKeyValue() override;

    std::optional<KeyValue> getConnectorSwitch3to1PhaseSupportedKeyValue() override;

    // Security Profile
    bool getDisableSecurityEventNotifications() override;
    std::int32_t getSecurityProfile() override;

    std::optional<std::string> getAuthorizationKey() override;
    std::optional<std::string> getCpoName() override;
    std::optional<bool> getAdditionalRootCertificateCheck() override;
    std::optional<std::int32_t> getCertificateSignedMaxChainSize() override;
    std::optional<std::int32_t> getCertificateStoreMaxLength() override;

    KeyValue getDisableSecurityEventNotificationsKeyValue() override;
    KeyValue getSecurityProfileKeyValue() override;

    std::optional<KeyValue> getAdditionalRootCertificateCheckKeyValue() override;
    std::optional<KeyValue> getAuthorizationKeyKeyValue() override;
    std::optional<KeyValue> getCertificateSignedMaxChainSizeKeyValue() override;
    std::optional<KeyValue> getCertificateStoreMaxLengthKeyValue() override;
    std::optional<KeyValue> getCpoNameKeyValue() override;

    void setAuthorizationKey(const std::string& authorization_key) override;
    void setCpoName(const std::string& cpo_name) override;
    void setDisableSecurityEventNotifications(bool disable_security_event_notifications) override;
    void setSecurityProfile(std::int32_t security_profile) override;

    // Local Auth List Management Profile
    bool getLocalAuthListEnabled() override;
    std::int32_t getLocalAuthListMaxLength() override;
    std::int32_t getSendLocalListMaxLength() override;

    KeyValue getLocalAuthListEnabledKeyValue() override;
    KeyValue getLocalAuthListMaxLengthKeyValue() override;
    KeyValue getSendLocalListMaxLengthKeyValue() override;

    void setLocalAuthListEnabled(bool local_auth_list_enabled) override;

    // PnC
    bool getContractValidationOffline() override;
    bool getISO15118CertificateManagementEnabled() override;
    bool getISO15118PnCEnabled() override;

    std::optional<bool> getCentralContractValidationAllowed() override;
    std::optional<std::int32_t> getCertSigningRepeatTimes() override;
    std::optional<std::int32_t> getCertSigningWaitMinimum() override;

    KeyValue getContractValidationOfflineKeyValue() override;
    KeyValue getISO15118CertificateManagementEnabledKeyValue() override;
    KeyValue getISO15118PnCEnabledKeyValue() override;

    std::optional<KeyValue> getCentralContractValidationAllowedKeyValue() override;
    std::optional<KeyValue> getCertSigningRepeatTimesKeyValue() override;
    std::optional<KeyValue> getCertSigningWaitMinimumKeyValue() override;

    void setContractValidationOffline(bool contract_validation_offline) override;
    void setCentralContractValidationAllowed(bool central_contract_validation_allowed) override;
    void setCertSigningRepeatTimes(std::int32_t cert_signing_repeat_times) override;
    void setCertSigningWaitMinimum(std::int32_t cert_signing_wait_minimum) override;
    void setISO15118CertificateManagementEnabled(bool iso15118_certificate_management_enabled) override;
    void setISO15118PnCEnabled(bool iso15118_pnc_enabled) override;

    // California Pricing Requirements
    bool getCustomDisplayCostAndPriceEnabled() override;

    TariffMessage getDefaultTariffMessage(bool offline) override;

    std::optional<std::string> getDefaultPrice() override;
    std::optional<std::string> getDefaultPriceText(const std::string& language) override;
    std::optional<std::string> getDisplayTimeOffset() override;
    std::optional<std::string> getLanguage() override;
    std::optional<std::string> getMultiLanguageSupportedLanguages() override;
    std::optional<std::string> getNextTimeOffsetTransitionDateTime() override;
    std::optional<std::string> getTimeOffsetNextTransition() override;
    std::optional<bool> getCustomIdleFeeAfterStop() override;
    std::optional<bool> getCustomMultiLanguageMessagesEnabled() override;
    std::optional<std::int32_t> getWaitForSetUserPriceTimeout() override;
    std::optional<std::uint32_t> getPriceNumberOfDecimalsForCostValues() override;

    std::optional<KeyValue> getCustomDisplayCostAndPriceEnabledKeyValue() override;
    KeyValue getDefaultPriceTextKeyValue(const std::string& language) override;

    std::optional<KeyValue> getCustomIdleFeeAfterStopKeyValue() override;
    std::optional<KeyValue> getCustomMultiLanguageMessagesEnabledKeyValue() override;
    std::optional<KeyValue> getDefaultPriceKeyValue() override;
    std::optional<KeyValue> getDisplayTimeOffsetKeyValue() override;
    std::optional<KeyValue> getLanguageKeyValue() override;
    std::optional<KeyValue> getMultiLanguageSupportedLanguagesKeyValue() override;
    std::optional<KeyValue> getNextTimeOffsetTransitionDateTimeKeyValue() override;
    std::optional<KeyValue> getPriceNumberOfDecimalsForCostValuesKeyValue() override;
    std::optional<KeyValue> getTimeOffsetNextTransitionKeyValue() override;
    std::optional<KeyValue> getWaitForSetUserPriceTimeoutKeyValue() override;

    std::optional<std::vector<KeyValue>> getAllDefaultPriceTextKeyValues() override;

    void setCustomIdleFeeAfterStop(bool value) override;
    ConfigurationStatus setDefaultPrice(const std::string& value) override;
    ConfigurationStatus setDefaultPriceText(const CiString<50>& key, const CiString<500>& value) override;
    ConfigurationStatus setDisplayTimeOffset(const std::string& offset) override;
    void setLanguage(const std::string& language) override;
    ConfigurationStatus setNextTimeOffsetTransitionDateTime(const std::string& date_time) override;
    ConfigurationStatus setTimeOffsetNextTransition(const std::string& offset) override;
    void setWaitForSetUserPriceTimeout(std::int32_t wait_for_set_user_price_timeout) override;

    std::optional<KeyValue> get(const CiString<50>& key) override;
    std::vector<KeyValue> get_all_key_value() override;

    std::optional<ConfigurationStatus> set(const CiString<50>& key, const CiString<500>& value) override;

    // Connectivity: device-model-backed multi-slot network profiles.
    //
    // Unlike the JSON backend (single slot-1 profile), these overrides source per-slot connection details from the
    // v2 device-model NetworkConfiguration[N] components (the same data 2.x uses)
    // Slots without a configured NetworkConfiguration component fall back to the legacy single-profile behavior
    // synthesized from the global v1.6 getters.
    std::string get_network_configuration_priority() override;
    std::optional<ocpp::v2::NetworkConnectionProfile> read_network_connection_profile(int32_t slot) override;
    std::optional<WebsocketConnectionOptions> get_websocket_connection_options(int32_t slot) override;
    void set_active_network_profile_slot(int32_t slot, const std::string& source) override;
    std::optional<int32_t> get_network_config_timeout() override;

    // Returns the confirmed security profile (SecurityCtrlr.SecurityProfile, set on successful connect),
    // not the attempt-time value served by getSecurityProfile().
    int32_t get_security_profile() override;
    // Writes NetworkConfiguration[slot].SecurityProfile, unlike setSecurityProfile() which targets the
    // active slot at call time.
    void set_security_profile_for_slot(std::int32_t slot, std::int32_t security_profile) override;
    void set_active_security_profile(int32_t security_profile, const std::string& source) override;
    void set_security_ctrl_security_profile(int32_t security_profile, const std::string& source) override;

private:
    static constexpr std::int32_t NO_CONNECTED_SLOT = 0;

    /// \brief The slot of the last successful CSMS connection of this process. Kept while the connection is lost, as
    /// the keys keep referring to it until the connectivity manager connects on another slot.
    std::atomic<std::int32_t> m_connected_slot{NO_CONNECTED_SLOT};

    std::optional<std::int32_t> connected_network_slot() const;
    /// \brief The slot the OCPP 1.6 connection keys read and write: the connected slot, or before the first
    /// connection the slot the connectivity manager dials first
    std::int32_t active_network_slot();
    /// \brief A slot is usable for OCPP 1.6 when its NetworkConfiguration[slot].OcppVersion is unset/empty or
    /// names "OCPP16"; slots pinned to any other version are filtered out of priority and profile lookups.
    bool is_slot_usable_for_ocpp16(int32_t slot);
    /// \brief OCPPCommCtrlr/NetworkProfileConnectionAttempts, or 3 (the shipped component-config default) when
    /// absent. A finite value is what lets the ConnectivityManager fail over to the next priority slot instead of
    /// retrying forever.
    std::int32_t getNetworkProfileConnectionAttempts();
    bool shouldExposeKey(keys::valid_keys key) const;
    std::optional<KeyValue> getCustomKeyValue(const std::string& key);
    void appendDefaultPriceTextKeyValues(std::vector<KeyValue>& all);
    void appendMeterPublicKeyKeyValues(std::vector<KeyValue>& all, const std::string& meter_public_keys) const;
    void appendCustomKeyValues(std::vector<KeyValue>& all);
    void appendActiveNetworkConfigKeyValues(std::vector<KeyValue>& all);
    void appendReportKeyValue(std::vector<KeyValue>& all, keys::valid_keys key, const std::optional<std::string>& value,
                              v2::MutabilityEnum mutability);
    void appendMaxLimitKeyValues(std::vector<KeyValue>& all) const;
    void appendSupportedMeasurandsKeyValue(std::vector<KeyValue>& all,
                                           const utils::OrderedUniqueStringList& valid_measurands) const;
    std::optional<ConfigurationStatus> setCustomKey(const std::string& key, const std::string& value);

    /// \brief Serializes the read-modify-write of the MeterPublicKeys list, which the connectors share.
    std::mutex m_meter_public_keys_mutex;
};

} // namespace v16
} // namespace ocpp

#endif // OCPP_V16_CHARGE_POINT_CONFIGURATION_DEVICEMODEL_HPP
