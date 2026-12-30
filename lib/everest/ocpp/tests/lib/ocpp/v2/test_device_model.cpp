// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <gtest/gtest.h>

#include <algorithm>
#include <atomic>
#include <functional>
#include <thread>

#include <device_model_test_helper.hpp>

#include <everest/util/async/monitor.hpp>

#include <ocpp/v2/ctrlr_component_variables.hpp>
#include <ocpp/v2/device_model.hpp>
#include <ocpp/v2/device_model_storage_sqlite.hpp>
#include <ocpp/v2/monitoring_updater.hpp>

namespace ocpp {
namespace v2 {

class DeviceModelTest : public ::testing::Test {
protected:
    DeviceModelTestHelper device_model_test_helper;
    DeviceModel* dm;
    const RequiredComponentVariable cv = ControllerComponentVariables::AlignedDataInterval;
    const std::map<std::int32_t, std::int32_t> evse_connector_structure{{1, 1}, {2, 1}};

    DeviceModelTest() : device_model_test_helper(), dm(device_model_test_helper.get_device_model()) {
    }
};

/// \brief Test if value can be changed. And test if setting a value of 0 is allowed for a value that is allowed to be
/// 0.
TEST_F(DeviceModelTest, test_set_value_and_allow_zero) {
    // default value is 900
    auto r = dm->get_value<int>(cv, ocpp::v2::AttributeEnum::Actual);
    ASSERT_EQ(r, 900);

    // try to set to 2, which is allowed because there is no minLimit
    auto sv_result = dm->set_value(cv.component, cv.variable.value(), ocpp::v2::AttributeEnum::Actual, "2", "test");
    ASSERT_EQ(sv_result, SetVariableStatusEnum::Accepted);

    // try to set to 0, which is allowed because 0 is an exception
    sv_result = dm->set_value(cv.component, cv.variable.value(), ocpp::v2::AttributeEnum::Actual, "0", "test");
    ASSERT_EQ(sv_result, SetVariableStatusEnum::Accepted);

    r = dm->get_value<int>(cv, ocpp::v2::AttributeEnum::Actual);
    ASSERT_EQ(r, 0);
}

/// \brief Test if value of 0 is allowed for ControllerComponentVariables::AlignedDataInterval although the minLimit is
/// set to 5
TEST_F(DeviceModelTest, test_min_limit_and_allow_zero) {
    // Set a min limit to 'Interval' of 'AlignedDataCtrlr'.
    VariableCharacteristics c;
    c.minLimit = 10;
    c.dataType = DataEnum::integer;
    c.supportsMonitoring = true;
    c.unit = "s";

    device_model_test_helper.update_variable_characteristics(c, "AlignedDataCtrlr", std::nullopt, std::nullopt,
                                                             std::nullopt, "Interval", std::nullopt);

    dm = device_model_test_helper.get_device_model();

    // default value is 900
    auto r = dm->get_value<int>(cv, ocpp::v2::AttributeEnum::Actual);
    ASSERT_EQ(r, 900);

    // try to set to 2, which is not allowed because minLimit of 10
    auto sv_result = dm->set_value(cv.component, cv.variable.value(), ocpp::v2::AttributeEnum::Actual, "2", "test");
    ASSERT_EQ(sv_result, SetVariableStatusEnum::Rejected);

    // try to set to 0, which is allowed because 0 is an exception
    sv_result = dm->set_value(cv.component, cv.variable.value(), ocpp::v2::AttributeEnum::Actual, "0", "test");
    ASSERT_EQ(sv_result, SetVariableStatusEnum::Accepted);

    r = dm->get_value<int>(cv, ocpp::v2::AttributeEnum::Actual);
    ASSERT_EQ(r, 0);
}

/// \brief SecurityProfile 0 must be settable although databases and component configs created from earlier schemas
/// still carry a minLimit of 1
TEST_F(DeviceModelTest, test_security_profile_zero_with_legacy_min_limit) {
    VariableCharacteristics c;
    c.minLimit = 1;
    c.maxLimit = 3;
    c.dataType = DataEnum::integer;
    c.supportsMonitoring = true;

    device_model_test_helper.update_variable_characteristics(c, "SecurityCtrlr", std::nullopt, std::nullopt,
                                                             std::nullopt, "SecurityProfile", std::nullopt);

    dm = device_model_test_helper.get_device_model();
    const auto& security_profile = ControllerComponentVariables::SecurityProfile;

    auto sv_result = dm->set_read_only_value(security_profile.component, security_profile.variable.value(),
                                             AttributeEnum::Actual, "0", "test");
    EXPECT_EQ(sv_result, SetVariableStatusEnum::Accepted);
    EXPECT_EQ(dm->get_value<int>(security_profile), 0);

    dm->set_active_security_profile(2, "test");
    EXPECT_EQ(dm->get_value<int>(security_profile), 2);
    dm->set_security_ctrl_security_profile(0, "test");
    EXPECT_EQ(dm->get_value<int>(security_profile), 0);
    dm->set_active_security_profile(2, "test");
    dm->set_active_security_profile(0, "test");
    EXPECT_EQ(dm->get_value<int>(security_profile), 0);

    sv_result = dm->set_read_only_value(security_profile.component, security_profile.variable.value(),
                                        AttributeEnum::Actual, "4", "test");
    EXPECT_EQ(sv_result, SetVariableStatusEnum::Rejected);
    EXPECT_EQ(dm->get_value<int>(security_profile), 0);
}

TEST_F(DeviceModelTest, test_component_as_key_in_map) {
    std::map<Component, std::int32_t> components_to_ints;

    Component base_comp;
    base_comp.name = "Foo";
    components_to_ints[base_comp] = 1;

    Component different_instance_comp;
    different_instance_comp.name = "Foo";
    different_instance_comp.instance = "bar";

    Component different_evse_comp;
    different_evse_comp.name = "Foo";
    EVSE evse0;
    evse0.id = 0;
    different_evse_comp.evse = evse0;

    Component different_evse_and_instance_comp;
    different_evse_and_instance_comp.name = "Foo";
    different_evse_and_instance_comp.evse = evse0;
    different_evse_and_instance_comp.instance = "bar";

    Component comp_with_custom_data;
    comp_with_custom_data.name = "Foo";
    comp_with_custom_data.customData = json::object({{"vendorId", "Baz"}});

    Component different_name_comp;
    different_name_comp.name = "Bar";

    EXPECT_EQ(components_to_ints.find(base_comp)->second, 1);
    EXPECT_EQ(components_to_ints.find(different_instance_comp), components_to_ints.end());
    EXPECT_EQ(components_to_ints.find(different_evse_comp), components_to_ints.end());
    EXPECT_EQ(components_to_ints.find(different_evse_and_instance_comp), components_to_ints.end());
    EXPECT_EQ(components_to_ints.find(comp_with_custom_data)->second, 1);
    EXPECT_EQ(components_to_ints.find(different_name_comp), components_to_ints.end());

    // OCPP 2.1 Part 2: ComponentType.name and .instance are identifierString, which is case-insensitive.
    Component lower_case_name_comp;
    lower_case_name_comp.name = "foo";

    Component upper_case_name_comp;
    upper_case_name_comp.name = "FOO";

    EXPECT_EQ(components_to_ints.count(lower_case_name_comp), 1U) << "\"foo\" should match \"Foo\"";
    EXPECT_EQ(components_to_ints.count(upper_case_name_comp), 1U) << "\"FOO\" should match \"Foo\"";
    EXPECT_EQ(base_comp, lower_case_name_comp);
    EXPECT_EQ(base_comp, upper_case_name_comp);

    components_to_ints[different_instance_comp] = 2;

    Component different_case_instance_comp;
    different_case_instance_comp.name = "Foo";
    different_case_instance_comp.instance = "BAR";

    EXPECT_EQ(components_to_ints.count(different_case_instance_comp), 1U) << "instance \"BAR\" should match \"bar\"";
    EXPECT_EQ(different_instance_comp, different_case_instance_comp);

    ASSERT_EQ(components_to_ints.count(lower_case_name_comp), 1U);
    EXPECT_EQ(components_to_ints.at(lower_case_name_comp), 1);
    ASSERT_EQ(components_to_ints.count(different_case_instance_comp), 1U);
    EXPECT_EQ(components_to_ints.at(different_case_instance_comp), 2);
}

TEST_F(DeviceModelTest, test_variable_as_key_in_map) {
    std::map<Variable, std::int32_t> variables_to_ints;

    Variable base_var;
    base_var.name = "Foo";
    variables_to_ints[base_var] = 1;

    Variable different_instance_var;
    different_instance_var.name = "Foo";
    different_instance_var.instance = "bar";

    Variable var_with_custom_data;
    var_with_custom_data.name = "Foo";
    var_with_custom_data.customData = json::object({{"vendorId", "Baz"}});

    Variable different_name_var;
    different_name_var.name = "Bar";

    EXPECT_EQ(variables_to_ints.find(base_var)->second, 1);
    EXPECT_EQ(variables_to_ints.find(different_instance_var), variables_to_ints.end());
    EXPECT_EQ(variables_to_ints.find(var_with_custom_data)->second, 1);
    EXPECT_EQ(variables_to_ints.find(different_name_var), variables_to_ints.end());

    // OCPP 2.1 Part 2: VariableType.name and .instance are identifierString, which is case-insensitive.
    Variable lower_case_name_var;
    lower_case_name_var.name = "foo";

    Variable upper_case_name_var;
    upper_case_name_var.name = "FOO";

    EXPECT_EQ(variables_to_ints.count(lower_case_name_var), 1U) << "\"foo\" should match \"Foo\"";
    EXPECT_EQ(variables_to_ints.count(upper_case_name_var), 1U) << "\"FOO\" should match \"Foo\"";
    EXPECT_EQ(base_var, lower_case_name_var);
    EXPECT_EQ(base_var, upper_case_name_var);

    variables_to_ints[different_instance_var] = 2;

    Variable different_case_instance_var;
    different_case_instance_var.name = "Foo";
    different_case_instance_var.instance = "BAR";

    EXPECT_EQ(variables_to_ints.count(different_case_instance_var), 1U) << "instance \"BAR\" should match \"bar\"";
    EXPECT_EQ(different_instance_var, different_case_instance_var);

    ASSERT_EQ(variables_to_ints.count(lower_case_name_var), 1U);
    EXPECT_EQ(variables_to_ints.at(lower_case_name_var), 1);
    ASSERT_EQ(variables_to_ints.count(different_case_instance_var), 1U);
    EXPECT_EQ(variables_to_ints.at(different_case_instance_var), 2);
}

TEST_F(DeviceModelTest, test_set_monitors) {
    std::vector<SetMonitoringData> requests;

    EVSE evse;
    evse.id = 1;
    evse.connectorId = 1;

    Component component1;
    component1.name = "Connector";
    component1.evse = evse;

    Component component2;
    component2.name = "AlignedDataCtrlr";

    Variable variable_comp1;
    variable_comp1.name = "SupplyPhases";
    Variable variable_comp2;
    variable_comp2.name = "Interval";

    std::vector<ComponentVariable> components = {
        {component1, variable_comp1},
        {component2, variable_comp2},
    };

    // Clear all existing monitors for a clean test state
    auto existing_monitors = dm->get_monitors({}, components);
    for (auto& result : existing_monitors) {
        std::vector<std::int32_t> ids;
        for (auto& monitor : result.variableMonitoring) {
            ids.push_back(monitor.id);
        }
        dm->clear_monitors(ids, true);
    }

    SetMonitoringData req_one;
    req_one.value = 0.0;
    req_one.type = MonitorEnum::PeriodicClockAligned;
    req_one.severity = 7;
    req_one.component = component1;
    req_one.variable = variable_comp1;
    SetMonitoringData req_two;
    req_two.value = 4.579;
    req_two.type = MonitorEnum::UpperThreshold;
    req_two.severity = 3;
    req_two.component = component2;
    req_two.variable = variable_comp2;

    requests.push_back(req_one);
    requests.push_back(req_two);

    auto results = dm->set_monitors(requests);
    ASSERT_EQ(results.size(), requests.size());

    ASSERT_EQ(results[0].status, SetMonitoringStatusEnum::Accepted);
    // Interval is not a float but an integer.
    ASSERT_EQ(results[1].status, SetMonitoringStatusEnum::Rejected);
}

TEST_F(DeviceModelTest, test_set_threshold_and_delta_monitors_on_integer_variable) {
    Component component;
    component.name = "AlignedDataCtrlr";

    Variable variable;
    variable.name = "Interval";

    // Clear all existing monitors for a clean test state
    auto existing_monitors = dm->get_monitors({}, {{component, variable}});
    for (auto& result : existing_monitors) {
        std::vector<std::int32_t> ids;
        for (auto& monitor : result.variableMonitoring) {
            ids.push_back(monitor.id);
        }
        dm->clear_monitors(ids, true);
    }

    SetMonitoringData upper_threshold;
    upper_threshold.value = 950.0;
    upper_threshold.type = MonitorEnum::UpperThreshold;
    upper_threshold.severity = 3;
    upper_threshold.component = component;
    upper_threshold.variable = variable;

    SetMonitoringData lower_threshold;
    lower_threshold.value = 10.0;
    lower_threshold.type = MonitorEnum::LowerThreshold;
    lower_threshold.severity = 3;
    lower_threshold.component = component;
    lower_threshold.variable = variable;

    SetMonitoringData delta;
    delta.value = 30.0;
    delta.type = MonitorEnum::Delta;
    delta.severity = 3;
    delta.component = component;
    delta.variable = variable;

    // Non-integral values remain invalid for integer-typed variables
    SetMonitoringData non_integral;
    non_integral.value = 4.579;
    non_integral.type = MonitorEnum::UpperThreshold;
    non_integral.severity = 4;
    non_integral.component = component;
    non_integral.variable = variable;

    auto results = dm->set_monitors({upper_threshold, lower_threshold, delta, non_integral});
    ASSERT_EQ(results.size(), 4);

    EXPECT_EQ(results[0].status, SetMonitoringStatusEnum::Accepted);
    EXPECT_EQ(results[1].status, SetMonitoringStatusEnum::Accepted);
    EXPECT_EQ(results[2].status, SetMonitoringStatusEnum::Accepted);
    EXPECT_EQ(results[3].status, SetMonitoringStatusEnum::Rejected);
}

TEST_F(DeviceModelTest, test_get_monitors) {
    // Set 'Interval' to not support monitoring.
    VariableCharacteristics c;
    c.minLimit = 10;
    c.dataType = DataEnum::integer;
    c.supportsMonitoring = false;
    c.unit = "s";

    device_model_test_helper.update_variable_characteristics(c, "AlignedDataCtrlr", std::nullopt, std::nullopt,
                                                             std::nullopt, "Interval", std::nullopt);

    dm = device_model_test_helper.get_device_model();

    std::vector<MonitoringCriterionEnum> criteria = {
        MonitoringCriterionEnum::DeltaMonitoring,
        MonitoringCriterionEnum::PeriodicMonitoring,
        MonitoringCriterionEnum::ThresholdMonitoring,
    };

    EVSE evse;
    evse.id = 1;
    evse.connectorId = 1;

    Component component1;
    component1.name = "Connector";
    component1.evse = evse;

    Component component2;
    component2.name = "AlignedDataCtrlr";

    Variable variable_comp1;
    variable_comp1.name = "SupplyPhases";
    Variable variable_comp2;
    variable_comp2.name = "Interval";

    std::vector<ComponentVariable> components = {
        {component1, variable_comp1},
        {component2, variable_comp2},
    };

    SetMonitoringData req_one;
    req_one.value = 0.0;
    req_one.type = MonitorEnum::PeriodicClockAligned;
    req_one.severity = 7;
    req_one.component = component1;
    req_one.variable = variable_comp1;
    SetMonitoringData req_two;
    req_two.value = 4.579;
    req_two.type = MonitorEnum::UpperThreshold;
    req_two.severity = 3;
    req_two.component = component2;
    req_two.variable = variable_comp2;

    std::vector<SetMonitoringData> requests;
    requests.push_back(req_one);
    requests.push_back(req_two);

    auto results_set = dm->set_monitors(requests);
    ASSERT_EQ(results_set.size(), requests.size());

    auto results_get = dm->get_monitors(criteria, components);
    ASSERT_EQ(results_get.size(), 1);

    ASSERT_EQ(results_get[0].variableMonitoring.size(), 1);
    auto monitor1 = results_get[0].variableMonitoring[0];

    ASSERT_EQ(monitor1.severity, 7);
    ASSERT_EQ(monitor1.type, MonitorEnum::PeriodicClockAligned);
}

TEST_F(DeviceModelTest, test_clear_monitors) {
    std::vector<MonitoringCriterionEnum> criteria = {
        MonitoringCriterionEnum::DeltaMonitoring,
        MonitoringCriterionEnum::PeriodicMonitoring,
        MonitoringCriterionEnum::ThresholdMonitoring,
    };

    EVSE evse;
    evse.id = 1;
    evse.connectorId = 1;

    Component component1;
    component1.name = "Connector";
    component1.evse = evse;
    Component component2;
    component2.name = "AlignedDataCtrlr";

    Variable variable_comp1;
    variable_comp1.name = "SupplyPhases";
    Variable variable_comp2;
    variable_comp2.name = "Interval";

    std::vector<ComponentVariable> components = {
        {component1, variable_comp1},
        {component2, variable_comp2},
    };

    SetMonitoringData req_one;
    req_one.value = 0.0;
    req_one.type = MonitorEnum::PeriodicClockAligned;
    req_one.severity = 7;
    req_one.component = component1;
    req_one.variable = variable_comp1;
    SetMonitoringData req_two;
    req_two.value = 4.579;
    req_two.type = MonitorEnum::UpperThreshold;
    req_two.severity = 3;
    req_two.component = component2;
    req_two.variable = variable_comp2;

    std::vector<SetMonitoringData> requests;
    requests.push_back(req_one);
    requests.push_back(req_two);

    auto results_set = dm->set_monitors(requests);

    // Insert some monitors that are hard-wired
    SetMonitoringData hardwired_one;
    hardwired_one.value = 0.0;
    hardwired_one.type = MonitorEnum::PeriodicClockAligned;
    hardwired_one.severity = 5;
    hardwired_one.component = component1;
    hardwired_one.variable = variable_comp1;
    SetMonitoringData hardwired_two;
    hardwired_two.value = 8.579;
    hardwired_two.type = MonitorEnum::UpperThreshold;
    hardwired_two.severity = 2;
    hardwired_two.component = component2;
    hardwired_two.variable = variable_comp2;

    std::vector<SetMonitoringData> requests2;
    requests2.push_back(hardwired_one);
    requests2.push_back(hardwired_two);

    auto set_result = dm->set_monitors(requests2, VariableMonitorType::HardWiredMonitor);
    std::vector<int> hardwired_monitor_ids;

    ASSERT_EQ(set_result.size(), 2);
    ASSERT_EQ(set_result[0].status, SetMonitoringStatusEnum::Accepted);
    ASSERT_EQ(set_result[1].status, SetMonitoringStatusEnum::Rejected);

    for (auto& res : set_result) {
        if (res.status == SetMonitoringStatusEnum::Accepted) {
            hardwired_monitor_ids.push_back(res.id.value());
        }
    }

    auto current_results = dm->get_monitors(criteria, components);

    // Delete all found IDs
    std::vector<int> to_delete;
    for (auto& result : current_results) {
        for (auto& monitor : result.variableMonitoring) {
            to_delete.push_back(monitor.id);
        }
    }

    auto clear_result = dm->clear_custom_monitors();
    ASSERT_EQ(clear_result, 1); // 1 custom should be deleted, since 1 is rejected

    auto results = dm->get_monitors(criteria, components);
    ASSERT_EQ(results.size(), 1);

    for (auto& result : results) {
        // Each have 1 hardwired monitor
        ASSERT_EQ(result.variableMonitoring.size(), 1);
    }

    // All must be rejected
    auto res_clear = dm->clear_monitors(hardwired_monitor_ids);

    for (auto& result : res_clear) {
        ASSERT_EQ(result.status, ClearMonitoringStatusEnum::Rejected);
    }

    // Clear all for next test iteration
    dm->clear_monitors(hardwired_monitor_ids, true);
}

/// \brief Tests check_integrity does not raise error for valid database
TEST_F(DeviceModelTest, test_check_integrity_valid) {
    EXPECT_NO_THROW(dm->check_integrity(evse_connector_structure));
}

/// \brief Tests check_integrity raises exception for invalid database
TEST_F(DeviceModelTest, test_check_integrity_invalid_missing_required_variable) {
    // Remove a required variable from the databsae.
    device_model_test_helper.remove_variable_from_db("DisplayMessageCtrlr", std::nullopt, std::nullopt, std::nullopt,
                                                     "DisplayMessages", std::nullopt);
    dm = device_model_test_helper.get_device_model();
    // Set the display message ctrlr to available.
    dm->set_value(ControllerComponentVariables::DisplayMessageCtrlrAvailable.component,
                  ControllerComponentVariables::DisplayMessageCtrlrAvailable.variable.value(), AttributeEnum::Actual,
                  "true", "test", true);
    // This should throw an exception as the display message ctrlr is available, but there is a required variable
    // missing.
    EXPECT_THROW(dm->check_integrity(evse_connector_structure), DeviceModelError);

    // Set display message ctrlr to unavailable.
    dm->set_value(ControllerComponentVariables::DisplayMessageCtrlrAvailable.component,
                  ControllerComponentVariables::DisplayMessageCtrlrAvailable.variable.value(), AttributeEnum::Actual,
                  "false", "test", true);

    // This should now pass.
    EXPECT_NO_THROW(dm->check_integrity(evse_connector_structure));

    // If we completely remove the variable.
    device_model_test_helper.remove_variable_from_db("DisplayMessageCtrlr", std::nullopt, std::nullopt, std::nullopt,
                                                     "Available", std::nullopt);
    dm = device_model_test_helper.get_device_model();
    // Then it should pass as well.
    EXPECT_NO_THROW(dm->check_integrity(evse_connector_structure));
}

TEST_F(DeviceModelTest, test_check_integrity_invalid_missing_required_variable_value) {
    // Remove a required variable value from the database
    device_model_test_helper.set_variable_attribute_value_null("SecurityCtrlr", std::nullopt, std::nullopt,
                                                               std::nullopt, "OrganizationName", std::nullopt,
                                                               AttributeEnum::Actual);
    dm = device_model_test_helper.get_device_model();
    // This should throw an exception.
    EXPECT_THROW(dm->check_integrity(evse_connector_structure), DeviceModelError);
}

TEST_F(DeviceModelTest, test_check_integrity_serial_number_either_value_is_enough) {
    const auto& box = ControllerComponentVariables::ChargeBoxSerialNumber;
    const auto& point = ControllerComponentVariables::ChargePointSerialNumber;

    device_model_test_helper.set_variable_attribute_value_null("InternalCtrlr", std::nullopt, std::nullopt,
                                                               std::nullopt, "ChargeBoxSerialNumber", std::nullopt,
                                                               AttributeEnum::Actual);
    dm = device_model_test_helper.get_device_model();
    EXPECT_THROW(dm->check_integrity(evse_connector_structure), DeviceModelError);

    dm->set_value(point.component, point.variable.value(), AttributeEnum::Actual, "cpserial", "test", true);
    EXPECT_NO_THROW(dm->check_integrity(evse_connector_structure));

    dm->set_value(box.component, box.variable.value(), AttributeEnum::Actual, "boxserial", "test", true);
    EXPECT_NO_THROW(dm->check_integrity(evse_connector_structure));
}

// A registration cannot provide a reserved variable, so the error points at the component config
TEST_F(DeviceModelTest, test_check_integrity_missing_reserved_variable_names_the_component_config) {
    device_model_test_helper.remove_variable_from_db("OCPPCommCtrlr", std::nullopt, std::nullopt, std::nullopt,
                                                     "MessageTimeout", "Default");
    dm = device_model_test_helper.get_device_model();
    try {
        dm->check_integrity(evse_connector_structure);
        FAIL() << "The missing MessageTimeout did not fail the integrity check";
    } catch (const DeviceModelError& e) {
        const std::string message = e.what();
        EXPECT_NE(message.find("OCPPCommCtrlr/MessageTimeout"), std::string::npos) << message;
        EXPECT_NE(message.find("define it with a value in the component config"), std::string::npos) << message;
    }
}

TEST_F(DeviceModelTest, test_get_variable_unset_as_empty_string_is_accepted_and_empty) {
    const auto& organization_name = ControllerComponentVariables::OrganizationName;
    ASSERT_TRUE(device_model_test_helper.set_variable_attribute_value_null("SecurityCtrlr", std::nullopt, std::nullopt,
                                                                           std::nullopt, "OrganizationName",
                                                                           std::nullopt, AttributeEnum::Actual));
    dm = device_model_test_helper.get_device_model();

    std::string value = "stale";
    EXPECT_EQ(dm->get_variable(organization_name.component, organization_name.variable.value(), AttributeEnum::Actual,
                               value, false, UnsetValue::EmptyString),
              GetVariableStatusEnum::Accepted);
    EXPECT_EQ(value, "");

    // internal reads keep treating a missing value as absent
    EXPECT_EQ(dm->get_variable(organization_name.component, organization_name.variable.value(), AttributeEnum::Actual,
                               value, false, UnsetValue::NotSupported),
              GetVariableStatusEnum::NotSupportedAttributeType);
    EXPECT_FALSE(dm->get_optional_value<std::string>(organization_name).has_value());
}

TEST_F(DeviceModelTest, test_get_variable_unset_as_empty_string_unknown_attribute_type_is_not_supported) {
    const auto& organization_name = ControllerComponentVariables::OrganizationName;
    std::string value;
    EXPECT_EQ(dm->get_variable(organization_name.component, organization_name.variable.value(), AttributeEnum::Target,
                               value, false, UnsetValue::EmptyString),
              GetVariableStatusEnum::NotSupportedAttributeType);
}

TEST_F(DeviceModelTest, test_get_variable_unset_as_empty_string_write_only_without_value_is_rejected) {
    const auto& basic_auth_password = ControllerComponentVariables::BasicAuthPassword;
    ASSERT_TRUE(device_model_test_helper.set_variable_attribute_value_null("SecurityCtrlr", std::nullopt, std::nullopt,
                                                                           std::nullopt, "BasicAuthPassword",
                                                                           std::nullopt, AttributeEnum::Actual));
    dm = device_model_test_helper.get_device_model();

    std::string value;
    EXPECT_EQ(dm->get_variable(basic_auth_password.component, basic_auth_password.variable.value(),
                               AttributeEnum::Actual, value, false, UnsetValue::EmptyString),
              GetVariableStatusEnum::Rejected);
}

TEST_F(DeviceModelTest, test_custom_report_leaves_out_the_value_of_a_write_only_variable) {
    const auto& basic_auth_password = ControllerComponentVariables::BasicAuthPassword;
    ASSERT_EQ(dm->set_value(basic_auth_password.component, basic_auth_password.variable.value(), AttributeEnum::Actual,
                            "0123456789abcdef0123", "csms"),
              SetVariableStatusEnum::Accepted);

    const auto report = dm->get_custom_report_data(std::vector<ComponentVariable>{basic_auth_password});
    ASSERT_EQ(report.size(), 1);
    ASSERT_FALSE(report.at(0).variableAttribute.empty());
    for (const auto& attribute : report.at(0).variableAttribute) {
        EXPECT_EQ(attribute.mutability, MutabilityEnum::WriteOnly);
        EXPECT_FALSE(attribute.value.has_value());
    }
}

TEST_F(DeviceModelTest, test_get_variable_write_only_without_value_is_rejected_before_unset_check) {
    const auto& basic_auth_password = ControllerComponentVariables::BasicAuthPassword;
    ASSERT_TRUE(device_model_test_helper.set_variable_attribute_value_null("SecurityCtrlr", std::nullopt, std::nullopt,
                                                                           std::nullopt, "BasicAuthPassword",
                                                                           std::nullopt, AttributeEnum::Actual));
    dm = device_model_test_helper.get_device_model();

    std::string value;
    EXPECT_EQ(dm->get_variable(basic_auth_password.component, basic_auth_password.variable.value(),
                               AttributeEnum::Actual, value, false, UnsetValue::NotSupported),
              GetVariableStatusEnum::Rejected);
    EXPECT_EQ(dm->request_value<std::string>(basic_auth_password.component, basic_auth_password.variable.value(),
                                             AttributeEnum::Actual)
                  .status,
              GetVariableStatusEnum::Rejected);
    EXPECT_EQ(dm->get_variable(basic_auth_password.component, basic_auth_password.variable.value(),
                               AttributeEnum::Actual, value, true, UnsetValue::NotSupported),
              GetVariableStatusEnum::NotSupportedAttributeType);
}

TEST_F(DeviceModelTest, test_check_integrity_no_supported_versions_found) {
    // There are no known supported ocpp versions.
    dm->set_value(ControllerComponentVariables::SupportedOcppVersions.component,
                  ControllerComponentVariables::SupportedOcppVersions.variable.value(), AttributeEnum::Actual, "",
                  "test", true);

    // This should throw an exception.
    EXPECT_THROW(dm->check_integrity(evse_connector_structure), DeviceModelError);
}

TEST_F(DeviceModelTest, test_check_integrity_wrong_connector_structure) {
    std::map<std::int32_t, std::int32_t> evse_connector_structure{{1, 3}, {2, 1}, {3, 1}};
    EXPECT_THROW(dm->check_integrity(evse_connector_structure), DeviceModelError);

    evse_connector_structure = std::map<std::int32_t, std::int32_t>{{1, 3}, {2, 1}};
    EXPECT_THROW(dm->check_integrity(evse_connector_structure), DeviceModelError);

    evse_connector_structure = std::map<std::int32_t, std::int32_t>{{1, 1}};
    EXPECT_THROW(dm->check_integrity(evse_connector_structure), DeviceModelError);
}

TEST_F(DeviceModelTest, test_check_integrity_missing_required_evse_variable) {
    // Set required EVSE variable value to NULL.
    device_model_test_helper.set_variable_attribute_value_null("EVSE", std::nullopt, 1, std::nullopt, "SupplyPhases",
                                                               std::nullopt, AttributeEnum::Actual);
    dm = device_model_test_helper.get_device_model();
    // This should throw an exception.
    EXPECT_THROW(dm->check_integrity(evse_connector_structure), DeviceModelError);

    // Now remove the complete variable.
    device_model_test_helper.remove_variable_from_db("EVSE", std::nullopt, 1, std::nullopt, "SupplyPhases",
                                                     std::nullopt);
    dm = device_model_test_helper.get_device_model();
    // This should also throw an exception.
    EXPECT_THROW(dm->check_integrity(evse_connector_structure), DeviceModelError);
}

TEST_F(DeviceModelTest, test_check_integrity_missing_required_connector_variable) {
    // Set required EVSE variable value to NULL.
    device_model_test_helper.set_variable_attribute_value_null("Connector", std::nullopt, 1, 1, "ConnectorType",
                                                               std::nullopt, AttributeEnum::Actual);
    dm = device_model_test_helper.get_device_model();
    // This should throw an exception.
    EXPECT_THROW(dm->check_integrity(evse_connector_structure), DeviceModelError);

    // Now remove the complete variable.
    device_model_test_helper.remove_variable_from_db("Connector", std::nullopt, 1, 1, "ConnectorType", std::nullopt);
    dm = device_model_test_helper.get_device_model();
    // This should also throw an exception.
    EXPECT_THROW(dm->check_integrity(evse_connector_structure), DeviceModelError);
}

TEST_F(DeviceModelTest, test_check_integrity_missing_required_evse_power) {
    // Remove maxLimit of 'Power' variable of EVSE.
    VariableCharacteristics c;
    c.maxLimit = std::nullopt;
    c.dataType = DataEnum::decimal;
    c.supportsMonitoring = true;
    c.unit = "W";
    device_model_test_helper.update_variable_characteristics(c, "EVSE", std::nullopt, 1, std::nullopt, "Power",
                                                             std::nullopt);
    dm = device_model_test_helper.get_device_model();
    // This should throw an exception.
    EXPECT_THROW(dm->check_integrity(evse_connector_structure), DeviceModelError);

    // Now remove the complete variable.
    device_model_test_helper.remove_variable_from_db("EVSE", std::nullopt, 1, std::nullopt, "Power", std::nullopt);
    dm = device_model_test_helper.get_device_model();
    // This should also throw an exception.
    EXPECT_THROW(dm->check_integrity(evse_connector_structure), DeviceModelError);
}

namespace {
void clear_all_monitors(DeviceModel& dm, const Component& component, const Variable& variable) {
    for (const auto& result : dm.get_monitors({}, {{component, variable}})) {
        std::vector<std::int32_t> ids;
        for (const auto& monitor : result.variableMonitoring) {
            ids.push_back(monitor.id);
        }
        dm.clear_monitors(ids, true);
    }
}

SetMonitoringData make_monitor_request(const Component& component, const Variable& variable, const MonitorEnum type,
                                       const float value, const std::int32_t severity) {
    SetMonitoringData request;
    request.component = component;
    request.variable = variable;
    request.type = type;
    request.value = value;
    request.severity = severity;
    return request;
}

/// \brief Forwards to a DeviceModel and keeps the variable listeners, so a test can report a value that the
/// DeviceModel would reject
class VariableChangeInjector : public DeviceModelMonitoringInterface {
public:
    using VariableListener = std::function<void(
        const std::unordered_map<std::int64_t, VariableMonitoringMeta>& monitors, const Component& component,
        const Variable& variable, const VariableCharacteristics& characteristics, const VariableAttribute& attribute,
        const std::string& value_previous, const std::string& value_current)>;

    explicit VariableChangeInjector(DeviceModel& dm) : dm(dm) {
    }

    void report_actual_change(const Component& component, const Variable& variable, const std::string& value_previous,
                              const std::string& value_current) {
        const auto meta_data = dm.get_variable_meta_data(component, variable).value();
        auto attribute = *std::find_if(meta_data.attributes.begin(), meta_data.attributes.end(),
                                       [](const auto& a) { return a.type == AttributeEnum::Actual; });
        attribute.value = value_current;
        for (const auto& listener : listeners) {
            listener(meta_data.monitors, component, variable, meta_data.characteristics, attribute, value_previous,
                     value_current);
        }
    }

    GetVariableStatusEnum get_variable(const Component& component_id, const Variable& variable_id,
                                       const AttributeEnum& attribute_enum, std::string& value, bool allow_write_only,
                                       UnsetValue unset_value) const override {
        return dm.get_variable(component_id, variable_id, attribute_enum, value, allow_write_only, unset_value);
    }
    SetVariableStatusEnum set_value(const Component& component_id, const Variable& variable_id,
                                    const AttributeEnum& attribute_enum, const std::string& value,
                                    const std::string& source, bool allow_read_only) override {
        return dm.set_value(component_id, variable_id, attribute_enum, value, source, allow_read_only);
    }
    SetVariableStatusEnum set_read_only_value(const Component& component_id, const Variable& variable_id,
                                              const AttributeEnum& attribute_enum, const std::string& value,
                                              const std::string& source) override {
        return dm.set_read_only_value(component_id, variable_id, attribute_enum, value, source);
    }
    SetVariableStatusEnum clear_value(const Component& component_id, const Variable& variable_id,
                                      const AttributeEnum& attribute_enum, const std::string& source) override {
        return dm.clear_value(component_id, variable_id, attribute_enum, source);
    }
    std::optional<MutabilityEnum> get_mutability(const Component& component_id, const Variable& variable_id,
                                                 const AttributeEnum& attribute_enum) override {
        return dm.get_mutability(component_id, variable_id, attribute_enum);
    }
    std::optional<VariableMetaData> get_variable_meta_data(const Component& component_id,
                                                           const Variable& variable_id) override {
        return dm.get_variable_meta_data(component_id, variable_id);
    }
    std::vector<ReportData> get_base_report_data(const ReportBaseEnum& report_base) override {
        return dm.get_base_report_data(report_base);
    }
    std::vector<ReportData>
    get_custom_report_data(const std::optional<std::vector<ComponentVariable>>& component_variables,
                           const std::optional<std::vector<ComponentCriterionEnum>>& component_criteria) override {
        return dm.get_custom_report_data(component_variables, component_criteria);
    }
    void register_variable_listener(VariableListener&& listener) override {
        listeners.push_back(listener);
        dm.register_variable_listener(std::move(listener));
    }
    std::vector<SetMonitoringResult> set_monitors(const std::vector<SetMonitoringData>& requests,
                                                  const VariableMonitorType type) override {
        return dm.set_monitors(requests, type);
    }
    bool update_monitor_reference(std::int32_t monitor_id, const std::string& reference_value) override {
        return dm.update_monitor_reference(monitor_id, reference_value);
    }
    std::vector<VariableMonitoringPeriodic> get_periodic_monitors() override {
        return dm.get_periodic_monitors();
    }
    std::vector<MonitoringData> get_monitors(const std::vector<MonitoringCriterionEnum>& criteria,
                                             const std::vector<ComponentVariable>& component_variables) override {
        return dm.get_monitors(criteria, component_variables);
    }
    std::vector<ClearMonitoringResult> clear_monitors(const std::vector<int>& request_ids,
                                                      bool allow_protected) override {
        return dm.clear_monitors(request_ids, allow_protected);
    }
    std::int32_t clear_custom_monitors() override {
        return dm.clear_custom_monitors();
    }
    void register_monitor_listener(
        std::function<void(const VariableMonitoringMeta& updated_monitor, const Component& component,
                           const Variable& variable, const VariableCharacteristics& characteristics,
                           const VariableAttribute& attribute, const std::string& current_value)>&& listener) override {
        dm.register_monitor_listener(std::move(listener));
    }

private:
    DeviceModel& dm;
    std::vector<VariableListener> listeners;
};
} // namespace

/// N04.FR.16: an id that belongs to a monitor on another variable is rejected, and that monitor stays where it is
TEST_F(DeviceModelTest, test_set_monitor_with_id_of_other_variable_is_rejected) {
    const auto& interval = ControllerComponentVariables::AlignedDataInterval;
    const auto& tx_ended_interval = ControllerComponentVariables::AlignedDataTxEndedInterval;
    clear_all_monitors(*dm, interval.component, interval.variable.value());
    clear_all_monitors(*dm, tx_ended_interval.component, tx_ended_interval.variable.value());

    const auto set_results = dm->set_monitors(
        {make_monitor_request(interval.component, interval.variable.value(), MonitorEnum::UpperThreshold, 1000.0F, 3)});
    ASSERT_EQ(set_results.size(), 1);
    ASSERT_EQ(set_results[0].status, SetMonitoringStatusEnum::Accepted);
    const auto monitor_id = set_results[0].id.value();

    auto move_request = make_monitor_request(tx_ended_interval.component, tx_ended_interval.variable.value(),
                                             MonitorEnum::UpperThreshold, 100.0F, 3);
    move_request.id = monitor_id;
    const auto move_results = dm->set_monitors({move_request});
    ASSERT_EQ(move_results.size(), 1);
    EXPECT_EQ(move_results[0].status, SetMonitoringStatusEnum::Rejected);

    const auto interval_meta = dm->get_variable_meta_data(interval.component, interval.variable.value());
    ASSERT_TRUE(interval_meta.has_value());
    ASSERT_EQ(interval_meta->monitors.count(monitor_id), 1);
    EXPECT_EQ(interval_meta->monitors.at(monitor_id).monitor.value, 1000.0F);
    const auto tx_meta = dm->get_variable_meta_data(tx_ended_interval.component, tx_ended_interval.variable.value());
    ASSERT_TRUE(tx_meta.has_value());
    EXPECT_TRUE(tx_meta->monitors.empty());

    // The same id on its own variable is still an update
    auto update_request =
        make_monitor_request(interval.component, interval.variable.value(), MonitorEnum::UpperThreshold, 1200.0F, 3);
    update_request.id = monitor_id;
    const auto update_results = dm->set_monitors({update_request});
    ASSERT_EQ(update_results.size(), 1);
    EXPECT_EQ(update_results[0].status, SetMonitoringStatusEnum::Accepted);
}

/// N04.FR.18: an id that belongs to a hardwired monitor is rejected, and the monitor is not replaced
TEST_F(DeviceModelTest, test_set_monitor_with_id_of_hardwired_monitor_is_rejected) {
    const auto& interval = ControllerComponentVariables::AlignedDataInterval;
    clear_all_monitors(*dm, interval.component, interval.variable.value());

    const auto set_results = dm->set_monitors(
        {make_monitor_request(interval.component, interval.variable.value(), MonitorEnum::UpperThreshold, 1000.0F, 3)},
        VariableMonitorType::HardWiredMonitor);
    ASSERT_EQ(set_results.size(), 1);
    ASSERT_EQ(set_results[0].status, SetMonitoringStatusEnum::Accepted);
    const auto monitor_id = set_results[0].id.value();

    auto update_request =
        make_monitor_request(interval.component, interval.variable.value(), MonitorEnum::UpperThreshold, 1200.0F, 3);
    update_request.id = monitor_id;
    const auto update_results = dm->set_monitors({update_request});
    ASSERT_EQ(update_results.size(), 1);
    EXPECT_EQ(update_results[0].status, SetMonitoringStatusEnum::Rejected);

    const auto meta = dm->get_variable_meta_data(interval.component, interval.variable.value());
    ASSERT_TRUE(meta.has_value());
    ASSERT_EQ(meta->monitors.count(monitor_id), 1);
    EXPECT_EQ(meta->monitors.at(monitor_id).type, VariableMonitorType::HardWiredMonitor);
    EXPECT_EQ(meta->monitors.at(monitor_id).monitor.value, 1000.0F);
}

/// N04.FR.10: an update that gives a monitor the type and severity of another monitor on the same variable is
/// answered with Duplicate and leaves the stored monitors unchanged
TEST_F(DeviceModelTest, test_set_monitor_with_id_reports_duplicate) {
    const auto& interval = ControllerComponentVariables::AlignedDataInterval;
    const auto& variable = interval.variable.value();

    clear_all_monitors(*dm, interval.component, variable);

    const auto update_status = [&](const std::int32_t id, const MonitorEnum type, const float value,
                                   const std::int32_t severity) -> std::optional<SetMonitoringStatusEnum> {
        auto request = make_monitor_request(interval.component, variable, type, value, severity);
        request.id = id;
        const auto results = dm->set_monitors({request});
        if (results.size() != 1) {
            return std::nullopt;
        }
        return results[0].status;
    };

    const auto get_meta = [&]() -> std::optional<VariableMetaData> {
        return dm->get_variable_meta_data(interval.component, variable);
    };

    const auto set_results =
        dm->set_monitors({make_monitor_request(interval.component, variable, MonitorEnum::UpperThreshold, 1000.0F, 3),
                          make_monitor_request(interval.component, variable, MonitorEnum::UpperThreshold, 1100.0F, 5),
                          make_monitor_request(interval.component, variable, MonitorEnum::Delta, 50.0F, 3)});

    ASSERT_EQ(set_results.size(), 3);
    for (const auto& result : set_results) {
        ASSERT_EQ(result.status, SetMonitoringStatusEnum::Accepted);
        ASSERT_TRUE(result.id.has_value());
    }

    const auto upper5_id = set_results[1].id.value();
    const auto delta3_id = set_results[2].id.value();

    EXPECT_EQ(update_status(upper5_id, MonitorEnum::UpperThreshold, 1200.0F, 3), SetMonitoringStatusEnum::Duplicate);
    EXPECT_EQ(update_status(delta3_id, MonitorEnum::UpperThreshold, 60.0F, 3), SetMonitoringStatusEnum::Duplicate);

    auto meta = get_meta();
    ASSERT_TRUE(meta.has_value());
    ASSERT_EQ(meta->monitors.size(), 3);
    EXPECT_EQ(meta->monitors.at(upper5_id).monitor.severity, 5);
    EXPECT_EQ(meta->monitors.at(upper5_id).monitor.value, 1100.0F);
    EXPECT_EQ(meta->monitors.at(delta3_id).monitor.severity, 3);
    EXPECT_EQ(meta->monitors.at(delta3_id).monitor.type, MonitorEnum::Delta);
    EXPECT_EQ(meta->monitors.at(delta3_id).monitor.value, 50.0F);

    EXPECT_EQ(update_status(upper5_id, MonitorEnum::UpperThreshold, 1000.0F, 5), SetMonitoringStatusEnum::Accepted);
    meta = get_meta();
    ASSERT_TRUE(meta.has_value());
    ASSERT_EQ(meta->monitors.size(), 3);
    EXPECT_EQ(meta->monitors.at(upper5_id).monitor.severity, 5);
    EXPECT_EQ(meta->monitors.at(upper5_id).monitor.value, 1000.0F);

    EXPECT_EQ(update_status(upper5_id, MonitorEnum::UpperThreshold, 1000.0F, 6), SetMonitoringStatusEnum::Accepted);
    meta = get_meta();
    ASSERT_TRUE(meta.has_value());
    ASSERT_EQ(meta->monitors.size(), 3);
    EXPECT_EQ(meta->monitors.at(upper5_id).monitor.severity, 6);
    EXPECT_EQ(meta->monitors.at(upper5_id).monitor.value, 1000.0F);
}

/// N04.FR.10: a new monitor with the type and severity of an existing monitor on the same variable is answered with
/// Duplicate and is not stored
TEST_F(DeviceModelTest, test_set_monitor_without_id_reports_duplicate) {
    const auto& interval = ControllerComponentVariables::AlignedDataInterval;
    const auto& variable = interval.variable.value();
    clear_all_monitors(*dm, interval.component, variable);

    const auto created =
        dm->set_monitors({make_monitor_request(interval.component, variable, MonitorEnum::UpperThreshold, 1000.0F, 3)});
    ASSERT_EQ(created.size(), 1);
    ASSERT_EQ(created[0].status, SetMonitoringStatusEnum::Accepted);
    ASSERT_TRUE(created[0].id.has_value());
    const auto existing_id = created[0].id.value();

    const auto duplicate =
        dm->set_monitors({make_monitor_request(interval.component, variable, MonitorEnum::UpperThreshold, 1200.0F, 3)});
    ASSERT_EQ(duplicate.size(), 1);
    EXPECT_EQ(duplicate[0].status, SetMonitoringStatusEnum::Duplicate);

    const auto meta = dm->get_variable_meta_data(interval.component, variable);
    ASSERT_TRUE(meta.has_value());
    ASSERT_EQ(meta->monitors.size(), 1);
    ASSERT_EQ(meta->monitors.count(existing_id), 1);
    EXPECT_EQ(meta->monitors.at(existing_id).monitor.value, 1000.0F);
}

/// N07.FR.18: a numeric Delta monitor measures from the value of its last trigger
TEST_F(DeviceModelTest, test_numeric_delta_monitor_reference_follows_trigger) {
    const auto& interval = ControllerComponentVariables::AlignedDataInterval;
    const auto& enabled = ControllerComponentVariables::MonitoringCtrlrEnabled;
    clear_all_monitors(*dm, interval.component, interval.variable.value());
    ASSERT_EQ(dm->set_value(interval.component, interval.variable.value(), AttributeEnum::Actual, "900", "test"),
              SetVariableStatusEnum::Accepted);
    ASSERT_EQ(dm->set_value(enabled.component, enabled.variable.value(), AttributeEnum::Actual, "true", "test"),
              SetVariableStatusEnum::Accepted);

    everest::lib::util::monitor<std::vector<EventData>> sent_events;
    const auto sent = [&sent_events]() { return *sent_events.handle(); };
    MonitoringUpdater updater(
        *dm,
        [&sent_events](const std::vector<EventData>& events) {
            auto handle = sent_events.handle();
            handle->insert(handle->end(), events.begin(), events.end());
        },
        []() { return false; });
    updater.start_monitoring();

    const auto results = dm->set_monitors(
        {make_monitor_request(interval.component, interval.variable.value(), MonitorEnum::Delta, 50.0F, 3)});
    ASSERT_EQ(results.size(), 1);
    ASSERT_EQ(results[0].status, SetMonitoringStatusEnum::Accepted);
    const auto monitor_id = results[0].id.value();

    const auto reference = [&]() {
        return dm->get_variable_meta_data(interval.component, interval.variable.value())
            ->monitors.at(monitor_id)
            .reference_value;
    };
    EXPECT_EQ(reference(), "900");

    // 960 deviates 60 from 900: triggers, and becomes the reference once the event is sent
    ASSERT_EQ(dm->set_value(interval.component, interval.variable.value(), AttributeEnum::Actual, "960", "test"),
              SetVariableStatusEnum::Accepted);
    updater.process_triggered_monitors();
    ASSERT_EQ(sent().size(), 1);
    EXPECT_EQ(sent()[0].actualValue, "960");
    EXPECT_EQ(reference(), "960");

    // 1000 deviates only 40 from 960: no trigger, although it deviates 100 from the initial value
    ASSERT_EQ(dm->set_value(interval.component, interval.variable.value(), AttributeEnum::Actual, "1000", "test"),
              SetVariableStatusEnum::Accepted);
    EXPECT_EQ(reference(), "960");
    updater.process_triggered_monitors();
    EXPECT_EQ(sent().size(), 1);

    updater.stop_monitoring();
    clear_all_monitors(*dm, interval.component, interval.variable.value());
}

/// N07.FR.18: a numeric Delta monitor set while the variable has no value triggers on its first value
TEST_F(DeviceModelTest, test_numeric_delta_monitor_without_value_triggers_on_first_value) {
    const auto& interval = ControllerComponentVariables::AlignedDataInterval;
    const auto& enabled = ControllerComponentVariables::MonitoringCtrlrEnabled;
    ASSERT_TRUE(device_model_test_helper.set_variable_attribute_value_null(
        interval.component.name, std::nullopt, std::nullopt, std::nullopt, interval.variable->name, std::nullopt,
        AttributeEnum::Actual));
    dm = device_model_test_helper.get_device_model();
    clear_all_monitors(*dm, interval.component, interval.variable.value());
    ASSERT_EQ(dm->set_value(enabled.component, enabled.variable.value(), AttributeEnum::Actual, "true", "test"),
              SetVariableStatusEnum::Accepted);

    everest::lib::util::monitor<std::vector<EventData>> sent_events;
    const auto sent = [&sent_events]() { return *sent_events.handle(); };
    MonitoringUpdater updater(
        *dm,
        [&sent_events](const std::vector<EventData>& events) {
            auto handle = sent_events.handle();
            handle->insert(handle->end(), events.begin(), events.end());
        },
        []() { return false; });
    updater.start_monitoring();

    const auto results = dm->set_monitors(
        {make_monitor_request(interval.component, interval.variable.value(), MonitorEnum::Delta, 50.0F, 3)});
    ASSERT_EQ(results.size(), 1);
    ASSERT_EQ(results[0].status, SetMonitoringStatusEnum::Accepted);
    const auto monitor_id = results[0].id.value();

    EXPECT_EQ(dm->set_value(interval.component, interval.variable.value(), AttributeEnum::Actual, "900", "test"),
              SetVariableStatusEnum::Accepted);
    updater.process_triggered_monitors();
    ASSERT_EQ(sent().size(), 1);
    EXPECT_EQ(sent()[0].actualValue, "900");
    EXPECT_EQ(dm->get_variable_meta_data(interval.component, interval.variable.value())
                  ->monitors.at(monitor_id)
                  .reference_value,
              "900");

    updater.stop_monitoring();
    clear_all_monitors(*dm, interval.component, interval.variable.value());
}

/// A pending event reports the current value, also when that value cannot be evaluated
TEST_F(DeviceModelTest, test_pending_monitor_event_reports_a_value_that_cannot_be_evaluated) {
    const auto& interval = ControllerComponentVariables::AlignedDataInterval;
    const auto& enabled = ControllerComponentVariables::MonitoringCtrlrEnabled;
    clear_all_monitors(*dm, interval.component, interval.variable.value());
    ASSERT_EQ(dm->set_value(interval.component, interval.variable.value(), AttributeEnum::Actual, "900", "test"),
              SetVariableStatusEnum::Accepted);
    ASSERT_EQ(dm->set_value(enabled.component, enabled.variable.value(), AttributeEnum::Actual, "true", "test"),
              SetVariableStatusEnum::Accepted);

    everest::lib::util::monitor<std::vector<EventData>> sent_events;
    const auto sent = [&sent_events]() { return *sent_events.handle(); };
    MonitoringUpdater updater(
        *dm,
        [&sent_events](const std::vector<EventData>& events) {
            auto handle = sent_events.handle();
            handle->insert(handle->end(), events.begin(), events.end());
        },
        []() { return false; });
    updater.start_monitoring();

    const auto results = dm->set_monitors(
        {make_monitor_request(interval.component, interval.variable.value(), MonitorEnum::UpperThreshold, 1000.0F, 3)});
    ASSERT_EQ(results.size(), 1);
    ASSERT_EQ(results[0].status, SetMonitoringStatusEnum::Accepted);

    ASSERT_EQ(dm->set_value(interval.component, interval.variable.value(), AttributeEnum::Actual, "1200", "test"),
              SetVariableStatusEnum::Accepted);
    // clear_value bypasses the validation, so the threshold monitor cannot evaluate the empty value
    ASSERT_EQ(dm->clear_value(interval.component, interval.variable.value(), AttributeEnum::Actual, "test"),
              SetVariableStatusEnum::Accepted);
    updater.process_triggered_monitors();

    ASSERT_EQ(sent().size(), 1);
    EXPECT_EQ(sent()[0].trigger, EventTriggerEnum::Alerting);
    EXPECT_EQ(sent()[0].actualValue, "");

    updater.stop_monitoring();
    clear_all_monitors(*dm, interval.component, interval.variable.value());
}

/// N07.FR.18: the reference is the value when the last event notice was sent. An empty value reported by a pending
/// Delta event leaves the monitor without a reference, so the next value that can be evaluated is reported
TEST_F(DeviceModelTest, test_numeric_delta_monitor_triggers_on_the_first_value_after_an_empty_value_was_reported) {
    const auto& interval = ControllerComponentVariables::AlignedDataInterval;
    const auto& enabled = ControllerComponentVariables::MonitoringCtrlrEnabled;
    clear_all_monitors(*dm, interval.component, interval.variable.value());
    ASSERT_EQ(dm->set_value(interval.component, interval.variable.value(), AttributeEnum::Actual, "900", "test"),
              SetVariableStatusEnum::Accepted);
    ASSERT_EQ(dm->set_value(enabled.component, enabled.variable.value(), AttributeEnum::Actual, "true", "test"),
              SetVariableStatusEnum::Accepted);

    everest::lib::util::monitor<std::vector<EventData>> sent_events;
    const auto sent = [&sent_events]() { return *sent_events.handle(); };
    MonitoringUpdater updater(
        *dm,
        [&sent_events](const std::vector<EventData>& events) {
            auto handle = sent_events.handle();
            handle->insert(handle->end(), events.begin(), events.end());
        },
        []() { return false; });
    updater.start_monitoring();

    const auto results = dm->set_monitors(
        {make_monitor_request(interval.component, interval.variable.value(), MonitorEnum::Delta, 50.0F, 3)});
    ASSERT_EQ(results.size(), 1);
    ASSERT_EQ(results[0].status, SetMonitoringStatusEnum::Accepted);
    const auto monitor_id = results[0].id.value();
    const auto reference = [&]() {
        return dm->get_variable_meta_data(interval.component, interval.variable.value())
            ->monitors.at(monitor_id)
            .reference_value;
    };

    // 960 triggers; the empty value of clear_value cannot be evaluated but is what the pending event reports
    ASSERT_EQ(dm->set_value(interval.component, interval.variable.value(), AttributeEnum::Actual, "960", "test"),
              SetVariableStatusEnum::Accepted);
    ASSERT_EQ(dm->clear_value(interval.component, interval.variable.value(), AttributeEnum::Actual, "test"),
              SetVariableStatusEnum::Accepted);
    updater.process_triggered_monitors();
    ASSERT_EQ(sent().size(), 1);
    EXPECT_EQ(sent()[0].actualValue, "");
    EXPECT_EQ(reference(), "");

    // The CSMS was told of an empty value: 1000 is reported and becomes the reference
    ASSERT_EQ(dm->set_value(interval.component, interval.variable.value(), AttributeEnum::Actual, "1000", "test"),
              SetVariableStatusEnum::Accepted);
    updater.process_triggered_monitors();
    ASSERT_EQ(sent().size(), 2);
    EXPECT_EQ(sent()[1].actualValue, "1000");
    EXPECT_EQ(reference(), "1000");

    // 1020 deviates only 20 from 1000: no trigger
    ASSERT_EQ(dm->set_value(interval.component, interval.variable.value(), AttributeEnum::Actual, "1020", "test"),
              SetVariableStatusEnum::Accepted);
    updater.process_triggered_monitors();
    EXPECT_EQ(sent().size(), 2);

    updater.stop_monitoring();
    clear_all_monitors(*dm, interval.component, interval.variable.value());
}

/// N07.FR.18: a pending Delta event that reports a value that cannot be evaluated leaves the monitor without a
/// reference, so the next value that can be evaluated is reported
TEST_F(DeviceModelTest, test_numeric_delta_monitor_triggers_on_the_first_value_after_an_unparsable_value_was_reported) {
    const auto& interval = ControllerComponentVariables::AlignedDataInterval;
    const auto& enabled = ControllerComponentVariables::MonitoringCtrlrEnabled;
    clear_all_monitors(*dm, interval.component, interval.variable.value());
    ASSERT_EQ(dm->set_value(interval.component, interval.variable.value(), AttributeEnum::Actual, "900", "test"),
              SetVariableStatusEnum::Accepted);
    ASSERT_EQ(dm->set_value(enabled.component, enabled.variable.value(), AttributeEnum::Actual, "true", "test"),
              SetVariableStatusEnum::Accepted);

    VariableChangeInjector injector(*dm);
    everest::lib::util::monitor<std::vector<EventData>> sent_events;
    const auto sent = [&sent_events]() { return *sent_events.handle(); };
    MonitoringUpdater updater(
        injector,
        [&sent_events](const std::vector<EventData>& events) {
            auto handle = sent_events.handle();
            handle->insert(handle->end(), events.begin(), events.end());
        },
        []() { return false; });
    updater.start_monitoring();

    const auto results = dm->set_monitors(
        {make_monitor_request(interval.component, interval.variable.value(), MonitorEnum::Delta, 50.0F, 3)});
    ASSERT_EQ(results.size(), 1);
    ASSERT_EQ(results[0].status, SetMonitoringStatusEnum::Accepted);
    const auto monitor_id = results[0].id.value();
    const auto reference = [&]() {
        return dm->get_variable_meta_data(interval.component, interval.variable.value())
            ->monitors.at(monitor_id)
            .reference_value;
    };

    // 960 triggers; the pending event reports N/A, which cannot be evaluated and so is no reference
    ASSERT_EQ(dm->set_value(interval.component, interval.variable.value(), AttributeEnum::Actual, "960", "test"),
              SetVariableStatusEnum::Accepted);
    injector.report_actual_change(interval.component, interval.variable.value(), "960", "N/A");
    updater.process_triggered_monitors();
    ASSERT_EQ(sent().size(), 1);
    EXPECT_EQ(sent()[0].actualValue, "N/A");
    EXPECT_EQ(reference(), "");

    // 1000 is the first value that can be evaluated: it is reported and becomes the reference
    ASSERT_EQ(dm->set_value(interval.component, interval.variable.value(), AttributeEnum::Actual, "1000", "test"),
              SetVariableStatusEnum::Accepted);
    updater.process_triggered_monitors();
    ASSERT_EQ(sent().size(), 2);
    EXPECT_EQ(sent()[1].actualValue, "1000");
    EXPECT_EQ(reference(), "1000");

    // 1020 deviates only 20 from 1000: no trigger
    ASSERT_EQ(dm->set_value(interval.component, interval.variable.value(), AttributeEnum::Actual, "1020", "test"),
              SetVariableStatusEnum::Accepted);
    updater.process_triggered_monitors();
    EXPECT_EQ(sent().size(), 2);

    updater.stop_monitoring();
    clear_all_monitors(*dm, interval.component, interval.variable.value());
}

/// N07.FR.18: a stored reference that cannot be evaluated is ignored, so the next value that can be evaluated is
/// reported and becomes the reference
TEST_F(DeviceModelTest, test_numeric_delta_monitor_triggers_on_the_first_value_after_an_unparsable_reference) {
    const auto& interval = ControllerComponentVariables::AlignedDataInterval;
    const auto& enabled = ControllerComponentVariables::MonitoringCtrlrEnabled;
    clear_all_monitors(*dm, interval.component, interval.variable.value());
    ASSERT_EQ(dm->set_value(interval.component, interval.variable.value(), AttributeEnum::Actual, "900", "test"),
              SetVariableStatusEnum::Accepted);
    ASSERT_EQ(dm->set_value(enabled.component, enabled.variable.value(), AttributeEnum::Actual, "true", "test"),
              SetVariableStatusEnum::Accepted);

    everest::lib::util::monitor<std::vector<EventData>> sent_events;
    const auto sent = [&sent_events]() { return *sent_events.handle(); };
    MonitoringUpdater updater(
        *dm,
        [&sent_events](const std::vector<EventData>& events) {
            auto handle = sent_events.handle();
            handle->insert(handle->end(), events.begin(), events.end());
        },
        []() { return false; });
    updater.start_monitoring();

    const auto results = dm->set_monitors(
        {make_monitor_request(interval.component, interval.variable.value(), MonitorEnum::Delta, 50.0F, 3)});
    ASSERT_EQ(results.size(), 1);
    ASSERT_EQ(results[0].status, SetMonitoringStatusEnum::Accepted);
    const auto monitor_id = results[0].id.value();
    const auto reference = [&]() {
        return dm->get_variable_meta_data(interval.component, interval.variable.value())
            ->monitors.at(monitor_id)
            .reference_value;
    };
    ASSERT_TRUE(dm->update_monitor_reference(monitor_id, "N/A"));

    // 920 deviates only 20 from 900, but the reference N/A cannot be evaluated: 920 is the first value
    ASSERT_EQ(dm->set_value(interval.component, interval.variable.value(), AttributeEnum::Actual, "920", "test"),
              SetVariableStatusEnum::Accepted);
    updater.process_triggered_monitors();
    ASSERT_EQ(sent().size(), 1);
    EXPECT_EQ(sent()[0].actualValue, "920");
    EXPECT_EQ(reference(), "920");

    // 940 deviates only 20 from 920: no trigger
    ASSERT_EQ(dm->set_value(interval.component, interval.variable.value(), AttributeEnum::Actual, "940", "test"),
              SetVariableStatusEnum::Accepted);
    updater.process_triggered_monitors();
    EXPECT_EQ(sent().size(), 1);

    updater.stop_monitoring();
    clear_all_monitors(*dm, interval.component, interval.variable.value());
}

/// N07.FR.18: a Delta event dropped while offline does not move the reference, so the CSMS still learns of the change
TEST_F(DeviceModelTest, test_numeric_delta_monitor_reference_kept_when_event_dropped_offline) {
    const auto& interval = ControllerComponentVariables::AlignedDataInterval;
    const auto& enabled = ControllerComponentVariables::MonitoringCtrlrEnabled;
    const auto& offline_severity = ControllerComponentVariables::OfflineQueuingSeverity;
    clear_all_monitors(*dm, interval.component, interval.variable.value());
    ASSERT_EQ(dm->set_value(interval.component, interval.variable.value(), AttributeEnum::Actual, "900", "test"),
              SetVariableStatusEnum::Accepted);
    ASSERT_EQ(dm->set_value(enabled.component, enabled.variable.value(), AttributeEnum::Actual, "true", "test"),
              SetVariableStatusEnum::Accepted);
    ASSERT_EQ(dm->set_value(offline_severity.component, offline_severity.variable.value(), AttributeEnum::Actual, "2",
                            "test"),
              SetVariableStatusEnum::Accepted);

    everest::lib::util::monitor<std::vector<EventData>> sent_events;
    const auto sent = [&sent_events]() { return *sent_events.handle(); };
    std::atomic<bool> offline{false};
    MonitoringUpdater updater(
        *dm,
        [&sent_events](const std::vector<EventData>& events) {
            auto handle = sent_events.handle();
            handle->insert(handle->end(), events.begin(), events.end());
        },
        [&offline]() { return offline.load(); });
    updater.start_monitoring();

    const auto results = dm->set_monitors(
        {make_monitor_request(interval.component, interval.variable.value(), MonitorEnum::Delta, 50.0F, 5)});
    ASSERT_EQ(results.size(), 1);
    ASSERT_EQ(results[0].status, SetMonitoringStatusEnum::Accepted);
    const auto monitor_id = results[0].id.value();

    const auto reference = [&]() {
        return dm->get_variable_meta_data(interval.component, interval.variable.value())
            ->monitors.at(monitor_id)
            .reference_value;
    };

    // Severity 5 is above OfflineQueuingSeverity 2: the event is dropped and the reference stays
    offline = true;
    ASSERT_EQ(dm->set_value(interval.component, interval.variable.value(), AttributeEnum::Actual, "960", "test"),
              SetVariableStatusEnum::Accepted);
    updater.process_triggered_monitors();
    EXPECT_TRUE(sent().empty());
    EXPECT_EQ(reference(), "900");

    // 1000 deviates only 40 from 960, but 100 from the last value the CSMS was told about
    offline = false;
    ASSERT_EQ(dm->set_value(interval.component, interval.variable.value(), AttributeEnum::Actual, "1000", "test"),
              SetVariableStatusEnum::Accepted);
    updater.process_triggered_monitors();
    ASSERT_EQ(sent().size(), 1);
    EXPECT_EQ(sent()[0].actualValue, "1000");
    EXPECT_EQ(reference(), "1000");

    updater.stop_monitoring();
    clear_all_monitors(*dm, interval.component, interval.variable.value());
}

/// A Delta reference that does not parse, e.g. empty or of a former data type, is replaced by the next value
TEST_F(DeviceModelTest, test_numeric_delta_monitor_with_unparsable_reference_triggers) {
    const auto& interval = ControllerComponentVariables::AlignedDataInterval;
    const auto& enabled = ControllerComponentVariables::MonitoringCtrlrEnabled;
    clear_all_monitors(*dm, interval.component, interval.variable.value());
    ASSERT_EQ(dm->set_value(interval.component, interval.variable.value(), AttributeEnum::Actual, "900", "test"),
              SetVariableStatusEnum::Accepted);
    ASSERT_EQ(dm->set_value(enabled.component, enabled.variable.value(), AttributeEnum::Actual, "true", "test"),
              SetVariableStatusEnum::Accepted);

    everest::lib::util::monitor<std::vector<EventData>> sent_events;
    const auto sent = [&sent_events]() { return *sent_events.handle(); };
    MonitoringUpdater updater(
        *dm,
        [&sent_events](const std::vector<EventData>& events) {
            auto handle = sent_events.handle();
            handle->insert(handle->end(), events.begin(), events.end());
        },
        []() { return false; });
    updater.start_monitoring();

    const auto results = dm->set_monitors(
        {make_monitor_request(interval.component, interval.variable.value(), MonitorEnum::Delta, 50.0F, 3)});
    ASSERT_EQ(results.size(), 1);
    ASSERT_EQ(results[0].status, SetMonitoringStatusEnum::Accepted);
    const auto monitor_id = results[0].id.value();
    ASSERT_TRUE(dm->update_monitor_reference(monitor_id, "abc"));

    ASSERT_EQ(dm->set_value(interval.component, interval.variable.value(), AttributeEnum::Actual, "905", "test"),
              SetVariableStatusEnum::Accepted);
    updater.process_triggered_monitors();
    ASSERT_EQ(sent().size(), 1);
    EXPECT_EQ(sent()[0].actualValue, "905");
    EXPECT_EQ(dm->get_variable_meta_data(interval.component, interval.variable.value())
                  ->monitors.at(monitor_id)
                  .reference_value,
              "905");

    updater.stop_monitoring();
    clear_all_monitors(*dm, interval.component, interval.variable.value());
}

/// Variable changes evaluate monitors while concurrent processing runs deliver the events in the order they were
/// generated
TEST_F(DeviceModelTest, test_monitoring_updater_concurrent_changes_and_processing) {
    const auto& interval = ControllerComponentVariables::AlignedDataInterval;
    const auto& enabled = ControllerComponentVariables::MonitoringCtrlrEnabled;
    clear_all_monitors(*dm, interval.component, interval.variable.value());
    ASSERT_EQ(dm->set_value(enabled.component, enabled.variable.value(), AttributeEnum::Actual, "true", "test"),
              SetVariableStatusEnum::Accepted);

    everest::lib::util::monitor<std::vector<EventData>> sent_events;
    MonitoringUpdater updater(
        *dm,
        [&sent_events](const std::vector<EventData>& events) {
            // Widens the window between collecting and delivering events
            std::this_thread::sleep_for(std::chrono::microseconds(200));
            auto handle = sent_events.handle();
            handle->insert(handle->end(), events.begin(), events.end());
        },
        []() { return false; });
    updater.start_monitoring();

    const auto results = dm->set_monitors(
        {make_monitor_request(interval.component, interval.variable.value(), MonitorEnum::Delta, 1.0F, 3),
         make_monitor_request(interval.component, interval.variable.value(), MonitorEnum::UpperThreshold, 500.0F, 4)});
    ASSERT_EQ(results.size(), 2);
    ASSERT_EQ(results[0].status, SetMonitoringStatusEnum::Accepted);
    ASSERT_EQ(results[1].status, SetMonitoringStatusEnum::Accepted);

    std::atomic<bool> done{false};
    const auto process = [&]() {
        while (!done) {
            updater.process_triggered_monitors();
        }
    };
    std::thread processor(process);
    std::thread other_processor(process);
    for (int i = 0; i < 500; i++) {
        dm->set_value(interval.component, interval.variable.value(), AttributeEnum::Actual,
                      std::to_string(i % 2 == 0 ? 100 + i : 900 + i), "test");
    }
    done = true;
    processor.join();
    other_processor.join();
    updater.process_triggered_monitors();
    updater.stop_monitoring();

    const auto events = *sent_events.handle();
    ASSERT_FALSE(events.empty());
    for (std::size_t i = 1; i < events.size(); i++) {
        EXPECT_LT(events.at(i - 1).eventId, events.at(i).eventId);
    }
    clear_all_monitors(*dm, interval.component, interval.variable.value());
}

namespace {
bool reports_component(const std::vector<ReportData>& report, const std::string& component) {
    return std::any_of(report.begin(), report.end(),
                       [&component](const ReportData& data) { return data.component.name.get() == component; });
}
} // namespace

/// B08.FR.09: a component is reported if one of the instances of its Enabled variable is true, or if it has no such
/// variable at all
TEST_F(DeviceModelTest, test_custom_report_enabled_criterion_considers_instances) {
    const Component component{"TariffCostCtrlr"};
    const Variable tariff{"Enabled", "Tariff"};
    const Variable cost{"Enabled", "Cost"};
    const std::vector<ComponentCriterionEnum> enabled{ComponentCriterionEnum::Enabled};

    ASSERT_EQ(dm->set_value(component, tariff, AttributeEnum::Actual, "false", "test", true),
              SetVariableStatusEnum::Accepted);
    ASSERT_EQ(dm->set_value(component, cost, AttributeEnum::Actual, "false", "test", true),
              SetVariableStatusEnum::Accepted);
    EXPECT_FALSE(reports_component(dm->get_custom_report_data(std::nullopt, enabled), "TariffCostCtrlr"));

    ASSERT_EQ(dm->set_value(component, cost, AttributeEnum::Actual, "true", "test", true),
              SetVariableStatusEnum::Accepted);
    const auto report = dm->get_custom_report_data(std::nullopt, enabled);
    EXPECT_TRUE(reports_component(report, "TariffCostCtrlr"));
    // has no Enabled variable
    EXPECT_TRUE(reports_component(report, "OCPPCommCtrlr"));
}

/// The summary inventory describes its variables as the other base reports do
TEST_F(DeviceModelTest, test_summary_inventory_has_variable_characteristics) {
    const auto report = dm->get_base_report_data(ReportBaseEnum::SummaryInventory);
    ASSERT_FALSE(report.empty());
    for (const auto& data : report) {
        EXPECT_TRUE(data.variableCharacteristics.has_value()) << data.component.name << "." << data.variable.name;
    }
}

/// N07.FR.11: a modified threshold that is exceeded already is reported, also when the monitor never triggered before
TEST_F(DeviceModelTest, test_modified_threshold_monitor_triggers_when_it_did_not_trigger_before) {
    const auto& interval = ControllerComponentVariables::AlignedDataInterval;
    const auto& enabled = ControllerComponentVariables::MonitoringCtrlrEnabled;
    const auto& variable = interval.variable.value();
    clear_all_monitors(*dm, interval.component, variable);
    ASSERT_EQ(dm->set_value(enabled.component, enabled.variable.value(), AttributeEnum::Actual, "true", "test"),
              SetVariableStatusEnum::Accepted);

    everest::lib::util::monitor<std::vector<EventData>> sent_events;
    const auto sent = [&sent_events]() { return *sent_events.handle(); };
    MonitoringUpdater updater(
        *dm,
        [&sent_events](const std::vector<EventData>& events) {
            auto handle = sent_events.handle();
            handle->insert(handle->end(), events.begin(), events.end());
        },
        []() { return false; });
    updater.start_monitoring();

    // the value is 900
    auto request = make_monitor_request(interval.component, variable, MonitorEnum::UpperThreshold, 1000.0F, 3);
    auto results = dm->set_monitors({request});
    ASSERT_EQ(results.size(), 1);
    ASSERT_EQ(results[0].status, SetMonitoringStatusEnum::Accepted);
    updater.process_triggered_monitors();
    EXPECT_TRUE(sent().empty());

    request.id = results[0].id;
    request.value = 950.0F; // still not exceeded
    ASSERT_EQ(dm->set_monitors({request}).at(0).status, SetMonitoringStatusEnum::Accepted);
    updater.process_triggered_monitors();
    EXPECT_TRUE(sent().empty());

    request.value = 800.0F;
    ASSERT_EQ(dm->set_monitors({request}).at(0).status, SetMonitoringStatusEnum::Accepted);
    updater.process_triggered_monitors();
    ASSERT_EQ(sent().size(), 1);
    EXPECT_EQ(sent()[0].actualValue, "900");
    EXPECT_FALSE(sent()[0].cleared.value_or(false));

    updater.stop_monitoring();
    clear_all_monitors(*dm, interval.component, variable);
}

/// The CSMS can switch monitoring on at runtime: triggered monitors are reported from then on without a restart
TEST_F(DeviceModelTest, test_monitoring_enabled_after_start) {
    const auto& interval = ControllerComponentVariables::AlignedDataInterval;
    const auto& enabled = ControllerComponentVariables::MonitoringCtrlrEnabled;
    const auto& variable = interval.variable.value();
    clear_all_monitors(*dm, interval.component, variable);
    ASSERT_EQ(dm->set_value(enabled.component, enabled.variable.value(), AttributeEnum::Actual, "false", "test"),
              SetVariableStatusEnum::Accepted);

    std::atomic<int> sent{0};
    MonitoringUpdater updater(
        *dm, [&sent](const std::vector<EventData>& events) { sent += static_cast<int>(events.size()); },
        []() { return false; });
    updater.start_monitoring();
    ASSERT_EQ(dm->set_monitors({make_monitor_request(interval.component, variable, MonitorEnum::Delta, 50.0F, 3)})
                  .at(0)
                  .status,
              SetMonitoringStatusEnum::Accepted);

    ASSERT_EQ(dm->set_value(interval.component, variable, AttributeEnum::Actual, "1000", "test"),
              SetVariableStatusEnum::Accepted);
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    EXPECT_EQ(sent, 0);

    ASSERT_EQ(dm->set_value(enabled.component, enabled.variable.value(), AttributeEnum::Actual, "true", "test"),
              SetVariableStatusEnum::Accepted);
    ASSERT_EQ(dm->set_value(interval.component, variable, AttributeEnum::Actual, "1100", "test"),
              SetVariableStatusEnum::Accepted);
    for (int i = 0; i < 50 and sent == 0; i++) {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    EXPECT_GE(sent, 1);

    updater.stop_monitoring();
    clear_all_monitors(*dm, interval.component, variable);
}

} // namespace v2
} // namespace ocpp
