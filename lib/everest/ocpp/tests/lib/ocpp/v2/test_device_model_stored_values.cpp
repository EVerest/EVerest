// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <gtest/gtest.h>

#include <device_model_storage_interface_mock.hpp>
#include <device_model_test_helper.hpp>

#include <everest/database/exceptions.hpp>

#include <ocpp/v2/device_model.hpp>
#include <ocpp/v2/device_model_composition.hpp>
#include <ocpp/v2/device_model_storage_sqlite.hpp>

namespace ocpp::v2 {

namespace {

const std::string OWNER = "EVEREST";

Component make_der_component(const std::int32_t evse_id) {
    Component component;
    component.name = "ACDERCtrlr";
    EVSE evse;
    evse.id = evse_id;
    component.evse = evse;
    return component;
}

Variable make_variable(const std::string& name) {
    Variable variable;
    variable.name = name;
    return variable;
}

RegisteredVariable make_enabled(const DataEnum data_type = DataEnum::boolean) {
    RegisteredVariable registered;
    registered.variable = make_variable("Enabled");
    registered.characteristics.dataType = data_type;
    registered.characteristics.supportsMonitoring = true;
    VariableAttribute attribute;
    attribute.mutability = MutabilityEnum::ReadWrite;
    attribute.persistent = true;
    attribute.value = "true";
    registered.attributes.push_back(attribute);
    return registered;
}

RegisteredVariable make_limit(const float max_limit) {
    RegisteredVariable registered;
    registered.variable = make_variable("Limit");
    registered.characteristics.dataType = DataEnum::integer;
    registered.characteristics.supportsMonitoring = true;
    registered.characteristics.maxLimit = max_limit;
    VariableAttribute attribute;
    attribute.mutability = MutabilityEnum::ReadWrite;
    attribute.persistent = true;
    attribute.value = "10";
    registered.attributes.push_back(attribute);
    return registered;
}

RegisteredVariable make_bounded_limit(const std::optional<float> min_limit, const std::optional<float> max_limit,
                                      const std::string& initial_value) {
    auto registered = make_limit(0);
    registered.characteristics.minLimit = min_limit;
    registered.characteristics.maxLimit = max_limit;
    registered.attributes.at(0).value = initial_value;
    return registered;
}

RegisteredVariable make_vendor_available() {
    RegisteredVariable registered;
    registered.variable = make_variable("VendorAvailable");
    registered.characteristics.dataType = DataEnum::boolean;
    registered.characteristics.supportsMonitoring = true;
    VariableAttribute attribute;
    attribute.mutability = MutabilityEnum::ReadOnly;
    attribute.value = "true";
    registered.attributes.push_back(attribute);
    return registered;
}

class NoOpProvider : public VariableValueProvider {
public:
    SetVariableStatusEnum set_value(const Component&, const Variable&, AttributeEnum, const std::string&,
                                    const std::string&) override {
        return SetVariableStatusEnum::Accepted;
    }
};

class DeviceModelStoredValuesTest : public ::testing::Test {
protected:
    DeviceModelTestHelper device_model_test_helper;
    std::unique_ptr<DeviceModel> dm = boot();
    const Component der = make_der_component(1);
    const Variable enabled = make_variable("Enabled");

    static std::unique_ptr<DeviceModel> boot() {
        return std::make_unique<DeviceModel>(
            std::make_unique<DeviceModelStorageSqlite>(DEVICE_MODEL_DB_IN_MEMORY_PATH));
    }

    void reboot() {
        dm.reset();
        dm = boot();
    }

    ComponentRegistrationResult register_der(const std::vector<RegisteredVariable>& variables,
                                             std::shared_ptr<VariableValueProvider> provider = nullptr,
                                             const std::string& owner = OWNER) {
        RegisteredComponent component;
        component.component = der;
        component.variables = variables;
        return dm->register_components(owner, {component}, std::move(provider));
    }

    std::string get(const Variable& variable) {
        std::string value;
        EXPECT_EQ(dm->get_variable(der, variable, AttributeEnum::Actual, value, false, UnsetValue::NotSupported),
                  GetVariableStatusEnum::Accepted);
        return value;
    }

    std::vector<StoredVariableValue> stored_values() {
        DeviceModelStorageSqlite storage(DEVICE_MODEL_DB_IN_MEMORY_PATH);
        return storage.get_stored_values();
    }
};

} // namespace

TEST_F(DeviceModelStoredValuesTest, persistent_value_survives_a_restart) {
    ASSERT_TRUE(register_der({make_enabled()}).rejected.empty());
    ASSERT_EQ(dm->set_value(der, enabled, AttributeEnum::Actual, "false", "csms"), SetVariableStatusEnum::Accepted);

    const auto stored = stored_values();
    ASSERT_EQ(stored.size(), 1);
    EXPECT_EQ(stored.at(0).value, "false");
    EXPECT_EQ(stored.at(0).value_source, "csms");
    EXPECT_EQ(stored.at(0).owner, OWNER);

    reboot();
    ASSERT_TRUE(register_der({make_enabled()}).rejected.empty());
    EXPECT_EQ(get(enabled), "false");
}

TEST_F(DeviceModelStoredValuesTest, value_reported_by_the_owner_is_stored) {
    ASSERT_TRUE(register_der({make_enabled()}).rejected.empty());
    ASSERT_EQ(dm->notify_value_changed(der, enabled, AttributeEnum::Actual, "false", OWNER),
              SetVariableStatusEnum::Accepted);

    reboot();
    ASSERT_TRUE(register_der({make_enabled()}).rejected.empty());
    EXPECT_EQ(get(enabled), "false");
}

TEST_F(DeviceModelStoredValuesTest, stored_value_that_no_longer_fits_is_discarded) {
    ASSERT_TRUE(register_der({make_enabled()}).rejected.empty());
    ASSERT_EQ(dm->set_value(der, enabled, AttributeEnum::Actual, "false", "csms"), SetVariableStatusEnum::Accepted);

    reboot();
    ASSERT_TRUE(register_der({make_enabled(DataEnum::integer)}).rejected.empty());
    EXPECT_EQ(get(enabled), "true");
    EXPECT_TRUE(stored_values().empty());
}

TEST_F(DeviceModelStoredValuesTest, stored_value_outside_the_new_limits_is_restored) {
    const auto limit = make_variable("Limit");
    ASSERT_TRUE(register_der({make_limit(1000)}).rejected.empty());
    ASSERT_EQ(dm->set_value(der, limit, AttributeEnum::Actual, "800", "csms"), SetVariableStatusEnum::Accepted);

    reboot();
    ASSERT_TRUE(register_der({make_limit(100)}).rejected.empty());
    EXPECT_EQ(get(limit), "800");
    EXPECT_EQ(stored_values().size(), 1);
}

TEST_F(DeviceModelStoredValuesTest, stored_value_is_removed_when_the_attribute_is_registered_no_more) {
    const auto limit = make_variable("Limit");
    auto with_target = make_limit(1000);
    auto target = with_target.attributes.at(0);
    target.type = AttributeEnum::Target;
    with_target.attributes.push_back(target);
    ASSERT_TRUE(register_der({with_target}).rejected.empty());
    ASSERT_EQ(dm->set_value(der, limit, AttributeEnum::Target, "800", "csms"), SetVariableStatusEnum::Accepted);
    ASSERT_EQ(stored_values().size(), 1);

    ASSERT_TRUE(register_der({make_limit(1000)}).rejected.empty());
    EXPECT_TRUE(stored_values().empty());

    ASSERT_TRUE(register_der({with_target}).rejected.empty());
    std::string value;
    ASSERT_EQ(dm->get_variable(der, limit, AttributeEnum::Target, value, false, UnsetValue::NotSupported),
              GetVariableStatusEnum::Accepted);
    EXPECT_EQ(value, "10");
}

TEST_F(DeviceModelStoredValuesTest, stored_value_follows_the_variable_to_a_new_owner) {
    const std::string new_owner = "EXT:extension";
    ASSERT_TRUE(register_der({make_enabled()}).rejected.empty());
    ASSERT_EQ(dm->set_value(der, enabled, AttributeEnum::Actual, "false", "csms"), SetVariableStatusEnum::Accepted);

    reboot();
    ASSERT_TRUE(register_der({make_enabled()}, nullptr, new_owner).rejected.empty());
    EXPECT_EQ(get(enabled), "false");
    const auto stored = stored_values();
    ASSERT_EQ(stored.size(), 1);
    EXPECT_EQ(stored.at(0).value, "false");
    EXPECT_EQ(stored.at(0).owner, new_owner);
}

TEST_F(DeviceModelStoredValuesTest, stored_value_is_kept_while_its_owner_is_absent) {
    ASSERT_TRUE(register_der({make_enabled()}).rejected.empty());
    ASSERT_EQ(dm->set_value(der, enabled, AttributeEnum::Actual, "false", "csms"), SetVariableStatusEnum::Accepted);

    reboot();
    EXPECT_EQ(stored_values().size(), 1);
    reboot();
    ASSERT_TRUE(register_der({make_enabled()}).rejected.empty());
    EXPECT_EQ(get(enabled), "false");
}

TEST_F(DeviceModelStoredValuesTest, stored_value_of_an_unregistered_variable_is_removed_at_start) {
    ASSERT_TRUE(register_der({make_enabled()}).rejected.empty());
    ASSERT_EQ(dm->set_value(der, enabled, AttributeEnum::Actual, "false", "csms"), SetVariableStatusEnum::Accepted);

    reboot();
    dm->remove_monitors_and_values_of_absent_variables();
    EXPECT_TRUE(stored_values().empty());
}

TEST_F(DeviceModelStoredValuesTest, stored_value_of_a_registered_variable_is_kept_at_start) {
    ASSERT_TRUE(register_der({make_enabled()}).rejected.empty());
    ASSERT_EQ(dm->set_value(der, enabled, AttributeEnum::Actual, "false", "csms"), SetVariableStatusEnum::Accepted);

    reboot();
    ASSERT_TRUE(register_der({make_enabled()}).rejected.empty());
    dm->remove_monitors_and_values_of_absent_variables();
    EXPECT_EQ(stored_values().size(), 1);
    EXPECT_EQ(get(enabled), "false");
}

TEST_F(DeviceModelStoredValuesTest, stored_value_is_removed_at_start_when_its_owner_registers_without_the_variable) {
    ASSERT_TRUE(register_der({make_enabled(), make_vendor_available()}).rejected.empty());
    ASSERT_EQ(dm->set_value(der, enabled, AttributeEnum::Actual, "false", "csms"), SetVariableStatusEnum::Accepted);

    reboot();
    ASSERT_TRUE(register_der({make_vendor_available()}).rejected.empty());
    EXPECT_EQ(stored_values().size(), 1);
    dm->remove_monitors_and_values_of_absent_variables();
    EXPECT_TRUE(stored_values().empty());
}

TEST_F(DeviceModelStoredValuesTest,
       stored_value_is_removed_at_start_when_the_variable_is_registered_without_attributes) {
    ASSERT_TRUE(register_der({make_enabled(), make_vendor_available()}).rejected.empty());
    ASSERT_EQ(dm->set_value(der, enabled, AttributeEnum::Actual, "false", "csms"), SetVariableStatusEnum::Accepted);

    reboot();
    auto without_attributes = make_enabled();
    without_attributes.attributes.clear();
    const auto result = register_der({without_attributes, make_vendor_available()});
    ASSERT_EQ(result.rejected.size(), 1);
    EXPECT_EQ(result.rejected.at(0).reason, RegistrationRejectionReason::NoAttributes);
    dm->remove_monitors_and_values_of_absent_variables();
    EXPECT_TRUE(stored_values().empty());
}

TEST_F(DeviceModelStoredValuesTest, stored_value_is_kept_when_the_variable_belongs_to_another_owner) {
    ASSERT_TRUE(register_der({make_enabled()}).rejected.empty());
    ASSERT_EQ(dm->set_value(der, enabled, AttributeEnum::Actual, "false", "csms"), SetVariableStatusEnum::Accepted);

    // Another owner takes the variable: the stored value is kept for the variable
    reboot();
    ASSERT_TRUE(register_der({make_enabled()}, nullptr, "EXT:other").rejected.empty());
    ASSERT_EQ(register_der({make_enabled()}).rejected.size(), 1);
    dm->remove_monitors_and_values_of_absent_variables();
    EXPECT_EQ(stored_values().size(), 1);

    reboot();
    ASSERT_TRUE(register_der({make_enabled()}).rejected.empty());
    EXPECT_EQ(get(enabled), "false");
}

TEST_F(DeviceModelStoredValuesTest, stored_value_is_removed_when_the_variable_gets_a_provider) {
    ASSERT_TRUE(register_der({make_enabled()}).rejected.empty());
    ASSERT_EQ(dm->set_value(der, enabled, AttributeEnum::Actual, "false", "csms"), SetVariableStatusEnum::Accepted);

    reboot();
    ASSERT_TRUE(register_der({make_enabled()}, std::make_shared<NoOpProvider>()).rejected.empty());
    EXPECT_EQ(get(enabled), "true");
    EXPECT_TRUE(stored_values().empty());

    reboot();
    ASSERT_TRUE(register_der({make_enabled()}).rejected.empty());
    EXPECT_EQ(get(enabled), "true");
}

TEST_F(DeviceModelStoredValuesTest, stored_value_is_removed_when_its_owner_registers_again_without_the_variable) {
    ASSERT_TRUE(register_der({make_enabled(), make_vendor_available()}).rejected.empty());
    ASSERT_EQ(dm->set_value(der, enabled, AttributeEnum::Actual, "false", "csms"), SetVariableStatusEnum::Accepted);

    ASSERT_TRUE(register_der({make_vendor_available()}).rejected.empty());
    EXPECT_TRUE(stored_values().empty());

    ASSERT_TRUE(register_der({make_enabled(), make_vendor_available()}).rejected.empty());
    EXPECT_EQ(get(enabled), "true");
}

TEST_F(DeviceModelStoredValuesTest, stored_value_is_kept_when_its_owner_unregisters_and_registers_again) {
    ASSERT_TRUE(register_der({make_enabled()}).rejected.empty());
    ASSERT_EQ(dm->set_value(der, enabled, AttributeEnum::Actual, "false", "csms"), SetVariableStatusEnum::Accepted);

    dm->unregister_components(OWNER);
    EXPECT_EQ(stored_values().size(), 1);
    ASSERT_TRUE(register_der({make_enabled()}).rejected.empty());
    EXPECT_EQ(get(enabled), "false");
}

TEST_F(DeviceModelStoredValuesTest, delta_monitor_is_kept_when_its_value_is_restored) {
    auto without_initial_value = make_enabled();
    without_initial_value.attributes.at(0).value.reset();
    ASSERT_TRUE(register_der({without_initial_value}).rejected.empty());
    ASSERT_EQ(dm->set_value(der, enabled, AttributeEnum::Actual, "false", "csms"), SetVariableStatusEnum::Accepted);

    SetMonitoringData request;
    request.component = der;
    request.variable = enabled;
    request.type = MonitorEnum::Delta;
    request.value = 1;
    request.severity = 5;
    const auto results = dm->set_monitors({request});
    ASSERT_EQ(results.size(), 1);
    ASSERT_EQ(results.at(0).status, SetMonitoringStatusEnum::Accepted);
    const auto id = results.at(0).id.value();

    // Without the restored value the Delta monitor would not fit the variable and would be removed
    reboot();
    ASSERT_TRUE(register_der({without_initial_value}).rejected.empty());
    const auto monitors = dm->get_monitors({}, {{der, enabled}});
    ASSERT_EQ(monitors.size(), 1);
    ASSERT_EQ(monitors.at(0).variableMonitoring.size(), 1);
    EXPECT_EQ(monitors.at(0).variableMonitoring.at(0).id, id);
}

class StoredValuesStorageMock : public DeviceModelStorageMock {
public:
    MOCK_METHOD(std::vector<StoredVariableValue>, get_stored_values, (), (override));
    MOCK_METHOD(bool, remove_stored_value, (const Component&, const Variable&, const AttributeEnum&), (override));
    MOCK_METHOD(SetVariableStatusEnum, set_stored_value, (const StoredVariableValue&), (override));
};

TEST(StoredValuesTest, value_stays_when_the_storage_cannot_remove_it) {
    StoredVariableValue stored;
    stored.component = make_der_component(1);
    stored.variable = make_variable("Enabled");
    stored.attribute = AttributeEnum::Actual;
    stored.value = "false";
    stored.owner = OWNER;
    StoredValuesStorageMock storage;
    EXPECT_CALL(storage, get_stored_values()).WillOnce(::testing::Return(std::vector<StoredVariableValue>{stored}));
    // Every call but the last finds the value still in memory
    EXPECT_CALL(storage, remove_stored_value(stored.component, stored.variable, AttributeEnum::Actual))
        .WillOnce(::testing::Return(false))
        .WillOnce(::testing::Throw(everest::db::Exception("database is locked")))
        .WillOnce(::testing::Return(true));
    StoredValues values(storage);
    const auto unregistered = [](const Component&, const Variable&) { return false; };

    for (int i = 0; i < 4; ++i) {
        values.remove_of_unregistered_variables(unregistered);
    }
}

TEST(StoredValuesTest, owner_is_recorded_again_when_the_storage_could_not_record_it) {
    StoredVariableValue stored;
    stored.component = make_der_component(1);
    stored.variable = make_variable("Enabled");
    stored.attribute = AttributeEnum::Actual;
    stored.value = "false";
    stored.owner = "PREVIOUS_OWNER";
    StoredValuesStorageMock storage;
    EXPECT_CALL(storage, get_stored_values()).WillOnce(::testing::Return(std::vector<StoredVariableValue>{stored}));
    EXPECT_CALL(storage, set_stored_value(::testing::Field(&StoredVariableValue::owner, OWNER)))
        .WillOnce(::testing::Throw(everest::db::Exception("database is locked")))
        .WillOnce(::testing::Return(SetVariableStatusEnum::Accepted));
    StoredValues values(storage);

    for (int registration = 0; registration < 3; ++registration) {
        VariableMetaData meta_data;
        meta_data.characteristics = make_enabled().characteristics;
        meta_data.attributes = make_enabled().attributes;
        ASSERT_NO_THROW(values.restore(OWNER, stored.component, stored.variable, meta_data,
                                       [](const std::string&) { return true; }));
        ASSERT_TRUE(meta_data.attributes.at(0).value.has_value());
        EXPECT_EQ(meta_data.attributes.at(0).value->get(), "false");
    }
}

TEST(StoredValuesTest, storage_exception_rejects_the_write_and_keeps_the_registered_value) {
    auto storage_mock = std::make_unique<::testing::NiceMock<StoredValuesStorageMock>>();
    auto* storage = storage_mock.get();
    DeviceModel dm(std::move(storage_mock));
    RegisteredComponent registered;
    registered.component = make_der_component(1);
    registered.variables = {make_enabled()};
    ASSERT_TRUE(dm.register_components(OWNER, {registered}, nullptr).rejected.empty());
    const auto enabled = make_variable("Enabled");
    EXPECT_CALL(*storage, set_stored_value(::testing::_))
        .WillOnce(::testing::Throw(everest::db::Exception("database is locked")));

    EXPECT_EQ(dm.set_value(registered.component, enabled, AttributeEnum::Actual, "false", "csms"),
              SetVariableStatusEnum::Rejected);
    std::string value;
    ASSERT_EQ(
        dm.get_variable(registered.component, enabled, AttributeEnum::Actual, value, false, UnsetValue::NotSupported),
        GetVariableStatusEnum::Accepted);
    EXPECT_EQ(value, "true");
}

class DeviceModelLimitsTest : public DeviceModelStoredValuesTest {
protected:
    SetVariableStatusEnum set_limit(const std::string& value) {
        return dm->set_value(der, make_variable("Limit"), AttributeEnum::Actual, value, "csms");
    }
};

TEST_F(DeviceModelLimitsTest, negative_value_is_rejected_below_a_zero_min_limit) {
    ASSERT_TRUE(register_der({make_bounded_limit(0, std::nullopt, "5")}).rejected.empty());
    EXPECT_EQ(set_limit("-1"), SetVariableStatusEnum::Rejected);
    EXPECT_EQ(set_limit("0"), SetVariableStatusEnum::Accepted);
    EXPECT_EQ(set_limit("7"), SetVariableStatusEnum::Accepted);
}

TEST_F(DeviceModelLimitsTest, negative_value_is_rejected_below_a_positive_min_limit) {
    ASSERT_TRUE(register_der({make_bounded_limit(16, std::nullopt, "16")}).rejected.empty());
    EXPECT_EQ(set_limit("-1"), SetVariableStatusEnum::Rejected);
    EXPECT_EQ(set_limit("17"), SetVariableStatusEnum::Accepted);
}

TEST_F(DeviceModelLimitsTest, negative_min_limit_is_compared_signed) {
    ASSERT_TRUE(register_der({make_bounded_limit(-50, std::nullopt, "0")}).rejected.empty());
    EXPECT_EQ(set_limit("-100"), SetVariableStatusEnum::Rejected);
    EXPECT_EQ(set_limit("-50"), SetVariableStatusEnum::Accepted);
    EXPECT_EQ(set_limit("3"), SetVariableStatusEnum::Accepted);
}

TEST_F(DeviceModelLimitsTest, value_above_the_max_limit_is_rejected) {
    ASSERT_TRUE(register_der({make_bounded_limit(std::nullopt, 100, "10")}).rejected.empty());
    EXPECT_EQ(set_limit("101"), SetVariableStatusEnum::Rejected);
    EXPECT_EQ(set_limit("100"), SetVariableStatusEnum::Accepted);
    EXPECT_EQ(set_limit("-1"), SetVariableStatusEnum::Accepted);
}

TEST_F(DeviceModelLimitsTest, value_above_a_negative_max_limit_is_rejected) {
    ASSERT_TRUE(register_der({make_bounded_limit(std::nullopt, -10, "-20")}).rejected.empty());
    EXPECT_EQ(set_limit("-5"), SetVariableStatusEnum::Rejected);
    EXPECT_EQ(set_limit("0"), SetVariableStatusEnum::Rejected);
    EXPECT_EQ(set_limit("-10"), SetVariableStatusEnum::Accepted);
}

TEST_F(DeviceModelLimitsTest, max_limit_above_float_integer_precision_is_compared_exactly) {
    ASSERT_TRUE(register_der({make_bounded_limit(std::nullopt, 16777216.0f, "10")}).rejected.empty());
    EXPECT_EQ(set_limit("16777217"), SetVariableStatusEnum::Rejected);
    EXPECT_EQ(set_limit("16777216"), SetVariableStatusEnum::Accepted);
}

TEST_F(DeviceModelLimitsTest, fractional_limits_bound_the_integer_value_exactly) {
    ASSERT_TRUE(register_der({make_bounded_limit(15.5f, 100.5f, "50")}).rejected.empty());
    EXPECT_EQ(set_limit("15"), SetVariableStatusEnum::Rejected);
    EXPECT_EQ(set_limit("16"), SetVariableStatusEnum::Accepted);
    EXPECT_EQ(set_limit("100"), SetVariableStatusEnum::Accepted);
    EXPECT_EQ(set_limit("101"), SetVariableStatusEnum::Rejected);
}

} // namespace ocpp::v2
