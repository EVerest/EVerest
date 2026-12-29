// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#pragma once

#include <generic_ocpp.hpp>

namespace stubs {

struct ConfigStub : public ocpp_multi::ConfigInterface {
    std::string ChargePointConfigPath{"config"};
    int CompositeScheduleIntervalS{500};
    std::string CoreDatabasePath{"core.db"};
    std::string CustomErrorMappingPath{};
    std::string DatabasePath{};
    int ConnectorUnlockConfirmationTimeoutMs{0};
    int DelayOcppStart{1};
    int ErrorReportHoldTimeMs{500};
    bool ReportInoperativeError{true};
    bool DelegateNetworkConfigurationToSystem{false};
    std::string Ocpp16KeyMappingsPath{};
    std::string DeviceModelConfigPath{"dm_config"};
    std::string DeviceModelDatabasePath{"dm.db"};
    std::string DeviceModelDatabaseMigrationPath{"device_model_migrations"};
    bool EnableExternalWebsocketControl{true};
    bool EnableLegacyConfigMigration{false};
    std::string EverestDeviceModelDatabasePath{"everest.db"};
    bool FailOnDeviceModelConflicts{false};
    int GridSupportHeartbeatS{60};
    int Ocpp16NetworkConfigSlot{1};
    std::string MessageLogPath{"log"};
    int MessageQueueResumeDelay{120};
    bool RemoteStartValidationEnabled{false};
    int RemoteStartValidationTimeoutMs{500};
    int RequestCompositeScheduleDurationS{600};
    std::string RequestCompositeScheduleUnit{"A"};
    int ResetStopDelay{0};
    std::string UserConfigPath{"user_config"};

    [[nodiscard]] std::string getChargePointConfigPath() const override {
        return ChargePointConfigPath;
    }
    [[nodiscard]] int getCompositeScheduleIntervalS() const override {
        return CompositeScheduleIntervalS;
    }
    [[nodiscard]] int getConnectorUnlockConfirmationTimeoutMs() const override {
        return ConnectorUnlockConfirmationTimeoutMs;
    }
    [[nodiscard]] std::string getCoreDatabasePath() const override {
        return CoreDatabasePath;
    }
    [[nodiscard]] std::string getCustomErrorMappingPath() const override {
        return CustomErrorMappingPath;
    }
    [[nodiscard]] int getDelayOcppStart() const override {
        return DelayOcppStart;
    }
    [[nodiscard]] int getErrorReportHoldTimeMs() const override {
        return ErrorReportHoldTimeMs;
    }
    [[nodiscard]] bool getReportInoperativeError() const override {
        return ReportInoperativeError;
    }
    [[nodiscard]] std::string getDatabasePath() const override {
        return DeviceModelConfigPath;
    }
    [[nodiscard]] bool getDelegateNetworkConfigurationToSystem() const override {
        return DelegateNetworkConfigurationToSystem;
    }
    [[nodiscard]] std::string getOcpp16KeyMappingsPath() const override {
        return Ocpp16KeyMappingsPath;
    }
    [[nodiscard]] std::string getDeviceModelConfigPath() const override {
        return DeviceModelConfigPath;
    }
    [[nodiscard]] std::string getDeviceModelDatabasePath() const override {
        return DeviceModelDatabasePath;
    }
    [[nodiscard]] std::string getDeviceModelDatabaseMigrationPath() const override {
        return DeviceModelDatabaseMigrationPath;
    }
    [[nodiscard]] bool getEnableExternalWebsocketControl() const override {
        return EnableExternalWebsocketControl;
    }
    [[nodiscard]] bool getEnableLegacyConfigMigration() const override {
        return EnableLegacyConfigMigration;
    }
    [[nodiscard]] std::string getEverestDeviceModelDatabasePath() const override {
        return EverestDeviceModelDatabasePath;
    }
    [[nodiscard]] bool getFailOnDeviceModelConflicts() const override {
        return FailOnDeviceModelConflicts;
    }
    [[nodiscard]] int getGridSupportHeartbeatS() const override {
        return GridSupportHeartbeatS;
    }
    [[nodiscard]] int getOcpp16NetworkConfigSlot() const override {
        return Ocpp16NetworkConfigSlot;
    }
    [[nodiscard]] std::string getMessageLogPath() const override {
        return MessageLogPath;
    }
    [[nodiscard]] int getMessageQueueResumeDelay() const override {
        return MessageQueueResumeDelay;
    }
    [[nodiscard]] bool getRemoteStartValidationEnabled() const override {
        return RemoteStartValidationEnabled;
    }
    [[nodiscard]] int getRemoteStartValidationTimeoutMs() const override {
        return RemoteStartValidationTimeoutMs;
    }
    [[nodiscard]] int getRequestCompositeScheduleDurationS() const override {
        return RequestCompositeScheduleDurationS;
    }
    [[nodiscard]] std::string getRequestCompositeScheduleUnit() const override {
        return RequestCompositeScheduleUnit;
    }
    [[nodiscard]] int getResetStopDelay() const override {
        return ResetStopDelay;
    }
    [[nodiscard]] std::string getUserConfigPath() const override {
        return UserConfigPath;
    }
};

} // namespace stubs
