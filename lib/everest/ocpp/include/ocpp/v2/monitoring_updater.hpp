// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#pragma once

#include <mutex>
#include <unordered_map>

#include <everest/timer/timer.hpp>
#include <everest/util/async/monitor.hpp>

#include <ocpp/v2/enums.hpp>
#include <ocpp/v2/ocpp_enums.hpp>
#include <ocpp/v2/ocpp_types.hpp>

#include <ocpp/v2/device_model_interface.hpp>

namespace ocpp::v2 {

enum class UpdateMonitorMetaType {
    TRIGGER,
    PERIODIC
};

struct TriggerMetadata {
    /// \brief If we had at least one trigger event sent to the CSMS, which in turn results
    /// that we will only clear the trigger after the clear state was sent to the CSMS
    std::uint32_t is_csms_sent_triggered : 1;

    /// \brief If the event was generated for the current state, resets on each
    /// state change
    std::uint32_t is_event_generated : 1;

    /// \brief If the current state was was sent to the CSMS, resets on each state
    /// change
    std::uint32_t is_csms_sent : 1;

    /// \brief The trigger has been cleared, that is it returned to normal after a problem
    /// was detected. Can be removed from the map when it was cleared, but only after it
    /// was sent to the CSMS if and only if the previous trigger event WAS sent to the
    /// CSMS. If this happened only in our internal state, it can be directly removed from
    /// the map
    std::uint32_t is_cleared : 1;
};

struct PeriodicMetadata {
    /// \brief Last time this monitor was triggered
    std::chrono::time_point<std::chrono::steady_clock> last_trigger_steady;

    /// \brief Next time when we require to trigger a clock aligned value. Has meaning
    /// only for periodic monitors
    std::chrono::time_point<std::chrono::system_clock> next_trigger_clock_aligned;
};

/// \brief Meta data required for our internal keeping needs
struct UpdaterMonitorMeta {
    UpdateMonitorMetaType type;

    VariableMonitoringMeta monitor_meta;
    Component component;
    Variable variable;

    /// \brief Id of the monitor in the device model
    std::int32_t monitor_id;

    std::string value_previous;
    std::string value_current;

    /// \brief The reference a Delta monitor takes when its event is sent: \p value_current when it can be evaluated,
    /// otherwise empty, so the next value that can be evaluated triggers
    std::string delta_reference;

    /// \brief Write-only values will not have the value reported
    std::uint32_t is_writeonly : 1;

    TriggerMetadata meta_trigger;
    PeriodicMetadata meta_periodic;

    /// \brief Generated monitor events, that are related to this meta
    std::vector<EventData> generated_monitor_events;

public:
    /// \brief Can trigger/clear an event
    void set_trigger_clear_state(bool is_cleared) {
        if (type != UpdateMonitorMetaType::TRIGGER) {
            throw std::runtime_error("Clear state should never be used on a non-trigger meta!");
        }

        if (meta_trigger.is_cleared != static_cast<int>(is_cleared)) {
            meta_trigger.is_cleared = static_cast<int>(is_cleared);

            // On a state change reset the CSMS sent status and
            // event generation status
            meta_trigger.is_csms_sent = 0;
            meta_trigger.is_event_generated = 0;
        }
    }
};

using notify_events = std::function<void(const std::vector<EventData>&)>;
using is_offline = std::function<bool()>;

class MonitoringUpdater {

public:
    MonitoringUpdater() = delete;

    /// \brief Constructs a new variable monitor updater
    /// \param device_model Currently used variable device model
    /// \param notify_csms_events Function that can be invoked with a number of alert events
    /// \param is_chargepoint_offline Function that can be invoked in order to retrieve the
    /// status of the charging station connection to the CSMS
    /// \param timer_thread Runs the timer that processes the monitors; when null, the timer has a thread of its own
    MonitoringUpdater(DeviceModelMonitoringInterface& device_model, notify_events notify_csms_events,
                      is_offline is_chargepoint_offline, everest::lib::timer::TimerThread* timer_thread = nullptr);
    ~MonitoringUpdater();

    /// \brief Starts monitoring the variables, kicking the timer
    void start_monitoring();
    /// \brief Stops monitoring the variables, canceling the timer
    void stop_monitoring();

    /// \brief Processes the variable triggered monitors. Will be called
    /// after relevant variable modification operations or will be called
    /// periodically in case that processing can not be done at the current
    /// moment, for example in the case of an internal variable modification
    void process_triggered_monitors();

private:
    /// \brief Monitor state shared by the monitoring timer and the device model listeners
    struct State {
        // Charger to CSMS message unique ID for EventData
        std::int32_t unique_id{0};
        std::unordered_map<std::int32_t, UpdaterMonitorMeta> updater_monitors_meta;
    };

    /// \brief Callback that is registered to the 'device_model' that determines if any of
    /// the monitors are triggered for a certain variable when the internal value is used. Will
    /// delay the sending of the monitors to the CSMS until the charging station has
    /// finished any current operation. The reason is that a variable can change during an
    /// operation where the CSMS does NOT expect a message of type 'EventData' therefore
    /// the processing is delayed either until a manual call to 'process_triggered_monitors'
    /// or when the periodic monitoring timer is hit
    void on_variable_changed(const std::unordered_map<std::int64_t, VariableMonitoringMeta>& monitors,
                             const Component& component, const Variable& variable,
                             const VariableCharacteristics& characteristics, const VariableAttribute& attribute,
                             const std::string& value_previous, const std::string& value_current);

    /// \brief Callback that is registered to the 'device_model' that determines if any of
    /// the already existing monitors were updated. It is required for some spec requirements
    /// that must refresh monitor data in the case of a monitor update
    void on_monitor_updated(const VariableMonitoringMeta& updated_monitor, const Component& component,
                            const Variable& variable, const VariableCharacteristics& characteristics,
                            const VariableAttribute& attribute, const std::string& current_value);

    /// \brief Evaluates if an monitor was triggered, and if it is triggered
    /// it adds it to our internal list
    void evaluate_monitor(State& state, const VariableMonitoringMeta& monitor_meta, const Component& component,
                          const Variable& variable, const VariableCharacteristics& characteristics,
                          const VariableAttribute& attribute, const std::string& value_previous,
                          const std::string& value_current);

    /// \brief Processes the periodic monitors. Since this can be somewhat of a costly
    /// operation (DB query of each triggered monitor's actual value) the processing time
    /// can be configured using the 'VariableMonitoringProcessTime' internal variable. If
    // there are also any pending alert triggered monitors, those will be processed too
    void process_monitors_internal(bool allow_periodics, bool allow_trigger);

    /// \brief Processes the monitor meta, generating in it's internal list all the
    /// required events. It will generate the EventData for a notify regardless
    /// of the offline state
    void process_monitor_meta_internal(State& state, UpdaterMonitorMeta& updater_meta_data);

    /// \brief Moves the reference of a Delta monitor to the value of an event that is sent or queued
    /// for sending (N07.FR.18)
    void update_delta_reference(std::int32_t monitor_id, const std::string& reference_value);

    /// \brief Updates our internal monitors with the periodic monitors of the device model
    void update_periodic_monitors_internal(State& state);

    void get_monitoring_info(bool& out_is_offline, int& out_offline_severity, int& out_active_monitoring_level,
                             MonitoringBaseEnum& out_active_monitoring_base);

    bool is_monitoring_enabled();

    DeviceModelMonitoringInterface& device_model;

    notify_events notify_csms_events;
    is_offline is_chargepoint_offline;

    everest::lib::util::monitor<State> state;

    // Held from collecting events until they are handed to 'notify_csms_events', so that concurrent processing runs
    // deliver their events in the order they were generated
    std::mutex processing_mutex;

    // Declared last so it is destroyed first, joining a running callback while the members it uses still exist
    everest::lib::timer::Timer monitors_timer;
};

} // namespace ocpp::v2
