// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include "systemImpl.hpp"
#include "everest/logging.hpp"
#include "generated/types/system.hpp"

#include <chrono>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <iomanip>
#include <sstream>
#include <thread>
#include <vector>

#include <unistd.h>

#include <utils/date.hpp>

#include <everest/run_application/run_application.hpp>

using namespace everest::run_application;

namespace module {
namespace main {

const std::string CONSTANTS = "constants.env";
const std::string DIAGNOSTICS_UPLOADER = "diagnostics_uploader.sh";
const std::string FIRMWARE_UPDATER = "firmware_updater.sh";
const std::string SIGNED_FIRMWARE_DOWNLOADER = "signed_firmware_downloader.sh";
const std::string SIGNED_FIRMWARE_METADATA_PARSER = "signed_firmware_metadata_parser.sh";
const std::string SIGNED_FIRMWARE_INSTALLER = "signed_firmware_installer.sh";

// A published status cannot be observed reaching its consumers, so it gets this long before the reset stops the stack.
constexpr auto INSTALL_REBOOTING_NOTIFICATION_GRACE = std::chrono::seconds(2);

namespace fs = std::filesystem;

std::string systemImpl::create_logs_filename(const std::string& type) {
    const auto now = std::chrono::system_clock::now();
    const std::time_t t = std::chrono::system_clock::to_time_t(now);

    std::tm tm{};
    gmtime_r(&t, &tm);

    std::ostringstream oss;
    oss << std::put_time(&tm, "%Y-%m-%dT%H-%M-%SZ");

    return type + "-" + oss.str();
}

// FIXME (aw): this function needs to be refactored into some kind of utility library
fs::path create_temp_file(const fs::path& dir, const std::string& prefix) {
    const std::string fn_template = (dir / prefix).string() + "XXXXXX" + std::string(1, '\0');
    std::vector<char> fn_template_buffer{fn_template.begin(), fn_template.end()};

    // mkstemp needs to have at least 6 XXXXXX at the end and it will replace these
    // with a valid file name
    auto fd = mkstemp(fn_template_buffer.data());

    if (fd == -1) {
        EVLOG_error << "Failed to create temporary file at: " << fn_template;
        return {};
    }

    // close the file descriptor
    close(fd);

    return fn_template_buffer.data();
}

bool split_key_value(const std::string& key_value, std::string& key, std::string& value) {
    std::stringstream line_stream(key_value);
    bool split_ok = !std::getline(line_stream, key, '=').fail();
    split_ok = split_ok && !std::getline(line_stream, value, '=').fail();
    return split_ok;
}

namespace {
bool is_option_like(const std::string& location) {
    return !location.empty() && location.front() == '-';
}
} // namespace

bool systemImpl::handle_weak_curves(const std::string& output_line) {
    const std::string prefix = "WeakCurves:"; // printed by curl_tls.sh
    if (output_line.compare(0, prefix.size(), prefix) != 0) {
        return false;
    }
    if (!this->weak_curves_logged.exchange(true)) {
        EVLOG_warning << "A file transfer uses elliptic curves that the Open Charge Alliance recommends phasing out ("
                      << output_line.substr(prefix.size())
                      << "). Migrate the server to P-384, see OCA-SecAdv-2026-001: "
                         "https://openchargealliance.org/"
                         "oca-security-advisory-phase-out-of-p-256-in-ocpp-implementations/";
    }
    return true;
}

void systemImpl::init() {
    this->scripts_path = mod->info.paths.libexec;
    this->firmware_installation_running = false;
    this->standard_firmware_update_running = false;
    this->boot_reason_key = "ocpp_boot_reason";
    this->pending_installed_request_id_key = "ocpp_pending_installed_request_id";
}

void systemImpl::ready() {
    if (!this->mod->r_store.empty() && this->mod->r_store.at(0)->call_exists(pending_installed_request_id_key)) {
        const auto request_id = this->mod->r_store.at(0)->call_load(pending_installed_request_id_key);
        this->mod->r_store.at(0)->call_delete(pending_installed_request_id_key);
        if (std::holds_alternative<int>(request_id)) {
            this->publish_firmware_update_status(
                {types::system::FirmwareUpdateStatusEnum::Installed, std::get<int>(request_id)});
        } else {
            EVLOG_error << "Invalid request ID stored at key " << pending_installed_request_id_key;
        }
    }
}

void systemImpl::standard_firmware_update(const types::system::FirmwareUpdateRequest& firmware_update_request) {

    this->standard_firmware_update_running = true;
    EVLOG_info << "Starting firmware update";
    // create temporary file
    const auto date_time = Everest::Date::to_rfc3339(date::utc_clock::now());

    const auto firmware_file_path = create_temp_file(fs::temp_directory_path(), "firmware-" + date_time);

    if (firmware_file_path.empty()) {
        EVLOG_error << "Firmware update ignored, cannot write temporary file.";
        publish_firmware_update_status({types::system::FirmwareUpdateStatusEnum::DownloadFailed});
        return;
    }

    const auto constants = this->scripts_path / CONSTANTS;

    this->update_firmware_thread = std::thread([this, firmware_update_request, firmware_file_path, constants]() {
        const auto firmware_updater = this->scripts_path / FIRMWARE_UPDATER;

        const auto separator = firmware_update_request.location.find('#');
        const auto location = firmware_update_request.location.substr(0, separator);
        const auto metadata_fragment =
            separator == std::string::npos ? std::string() : firmware_update_request.location.substr(separator + 1);

        const std::vector<std::string> args = {constants.string(), location, firmware_file_path.string()};
        int32_t retries = 0;
        const auto total_retries = firmware_update_request.retries.value_or(this->mod->config.DefaultRetries);
        const auto retry_interval =
            firmware_update_request.retry_interval_s.value_or(this->mod->config.DefaultRetryInterval);

        auto firmware_status_enum = types::system::FirmwareUpdateStatusEnum::DownloadFailed;
        types::system::FirmwareUpdateStatus firmware_status;
        firmware_status.request_id = -1;
        firmware_status.firmware_update_status = firmware_status_enum;

        std::map<std::string, std::string> parsed_fragment;
        std::stringstream fragment_stream(metadata_fragment);
        std::string fragment_key_value;
        while (std::getline(fragment_stream, fragment_key_value, '&')) {
            std::string key;
            std::string value;
            if (split_key_value(fragment_key_value, key, value)) {
                parsed_fragment[key] = value;
            }
        }
        if (parsed_fragment.count("disable_connectors_during_install") != 0) {
            types::system::FirmwareUpdateMetadata metadata;
            metadata.disable_connectors_during_install = parsed_fragment["disable_connectors_during_install"] == "true";
            firmware_status.firmware_update_metadata.emplace(metadata);
        }

        while (firmware_status.firmware_update_status == types::system::FirmwareUpdateStatusEnum::DownloadFailed &&
               retries < total_retries) {
            retries += 1;
            run_application(firmware_updater.string(), args, [this, &firmware_status](const std::string& output_line) {
                if (this->handle_weak_curves(output_line)) {
                    return CmdControl::Continue;
                }
                firmware_status.firmware_update_status =
                    types::system::string_to_firmware_update_status_enum(output_line);
                this->publish_firmware_update_status(firmware_status);
                return CmdControl::Continue;
            });
            if (firmware_status.firmware_update_status == types::system::FirmwareUpdateStatusEnum::DownloadFailed &&
                retries < total_retries) {
                std::this_thread::sleep_for(std::chrono::seconds(retry_interval));
            }
            if (firmware_status.firmware_update_status == types::system::FirmwareUpdateStatusEnum::Installed and
                !this->mod->r_store.empty()) {
                this->mod->r_store.at(0)->call_store(boot_reason_key,
                                                     boot_reason_to_string(types::system::BootReason::FirmwareUpdate));
            }
        }
        this->standard_firmware_update_running = false;
    });
    this->update_firmware_thread.detach();
}

types::system::UpdateFirmwareResponse
systemImpl::handle_standard_firmware_update(const types::system::FirmwareUpdateRequest& firmware_update_request) {

    if (!this->standard_firmware_update_running) {
        if (firmware_update_request.retrieve_timestamp.has_value() &&
            Everest::Date::from_rfc3339(firmware_update_request.retrieve_timestamp.value()) > date::utc_clock::now()) {
            const auto retrieve_timestamp =
                Everest::Date::from_rfc3339(firmware_update_request.retrieve_timestamp.value());
            this->standard_update_firmware_timer.at(
                [this, retrieve_timestamp, firmware_update_request]() {
                    this->standard_firmware_update(firmware_update_request);
                },
                retrieve_timestamp);
            EVLOG_info << "Download for firmware scheduled for: " << Everest::Date::to_rfc3339(retrieve_timestamp);
        } else {
            // start download immediately
            this->update_firmware_thread = std::thread(
                [this, firmware_update_request]() { this->standard_firmware_update(firmware_update_request); });
            this->update_firmware_thread.detach();
        }
        return types::system::UpdateFirmwareResponse::Accepted;
    } else {
        EVLOG_info << "Not starting firmware update because firmware update process already running";
        return types::system::UpdateFirmwareResponse::Rejected;
    }
}

types::system::UpdateFirmwareResponse
systemImpl::handle_signed_fimware_update(const types::system::FirmwareUpdateRequest& firmware_update_request) {

    if (!firmware_update_request.signing_certificate.has_value()) {
        EVLOG_warning << "Signing certificate is missing in FirmwareUpdateRequest";
        return types::system::UpdateFirmwareResponse::Rejected;
    }
    if (!firmware_update_request.signature.has_value()) {
        EVLOG_warning << "Signature is missing in FirmwareUpdateRequest";
        return types::system::UpdateFirmwareResponse::Rejected;
    }

    EVLOG_info << "Executing signed firmware update download callback";

    // Capture the running state before (potentially) launching the worker thread. The
    // worker (download_signed_firmware) sets firmware_download_state once it starts;
    // deciding the response from the value captured here - rather than re-reading the
    // state after the thread is spawned - avoids a race in which the worker flips the
    // state first and we report AcceptedCanceled for what is actually a fresh request.
    bool download_already_running = false;
    bool installation_running = false;
    {
        auto state = this->firmware_download_state.handle();
        download_already_running = *state == FirmwareDownloadState::Downloading;
        installation_running = this->firmware_installation_running.load();

        if (download_already_running) {
            EVLOG_info
                << "Received Firmware update request and firmware update already running, cancelling firmware update";
            this->interrupt_firmware_download->store(true);
        }
    }

    if (firmware_update_request.retrieve_timestamp.has_value() &&
        Everest::Date::from_rfc3339(firmware_update_request.retrieve_timestamp.value()) > date::utc_clock::now()) {
        const auto retrieve_timestamp = Everest::Date::from_rfc3339(firmware_update_request.retrieve_timestamp.value());
        this->signed_firmware_update_download_timer.at(
            [this, retrieve_timestamp, firmware_update_request]() {
                this->download_signed_firmware(firmware_update_request);
            },
            retrieve_timestamp);
        EVLOG_info << "Download for firmware scheduled for: " << Everest::Date::to_rfc3339(retrieve_timestamp);
        types::system::FirmwareUpdateStatus firmware_update_status;
        firmware_update_status.request_id = firmware_update_request.request_id;
        firmware_update_status.firmware_update_status = types::system::FirmwareUpdateStatusEnum::DownloadScheduled;
        this->publish_firmware_update_status(firmware_update_status);
    } else {
        // start download immediately
        this->update_firmware_thread =
            std::thread([this, firmware_update_request]() { this->download_signed_firmware(firmware_update_request); });
        this->update_firmware_thread.detach();
    }

    if (download_already_running) {
        return types::system::UpdateFirmwareResponse::AcceptedCanceled;
    } else if (installation_running) {
        return types::system::UpdateFirmwareResponse::Rejected;
    } else {
        return types::system::UpdateFirmwareResponse::Accepted;
    }
}

void systemImpl::download_signed_firmware(const types::system::FirmwareUpdateRequest& firmware_update_request) {

    if (!firmware_update_request.signing_certificate.has_value()) {
        EVLOG_warning << "Signing certificate is missing in FirmwareUpdateRequest";
        this->publish_firmware_update_status(
            {types::system::FirmwareUpdateStatusEnum::DownloadFailed, firmware_update_request.request_id});
        return;
    }
    if (!firmware_update_request.signature.has_value()) {
        EVLOG_warning << "Signature is missing in FirmwareUpdateRequest";
        this->publish_firmware_update_status(
            {types::system::FirmwareUpdateStatusEnum::DownloadFailed, firmware_update_request.request_id});
        return;
    }

    {
        auto state = this->firmware_download_state.handle();
        if (*state != FirmwareDownloadState::Idle) {
            EVLOG_info << "Waiting for other firmware download to finish...";
            state.wait([&state]() { return *state == FirmwareDownloadState::Idle; });
            EVLOG_info << "Previous Firmware download finished!";
        }
        *state = FirmwareDownloadState::Downloading;
        this->interrupt_firmware_download->store(false);
    }
    EVLOG_info << "Starting Firmware update";

    // // create temporary file
    const auto date_time = Everest::Date::to_rfc3339(date::utc_clock::now());
    const auto firmware_file_path = create_temp_file(fs::temp_directory_path(), "signed_firmware-" + date_time);

    const auto firmware_downloader = this->scripts_path / SIGNED_FIRMWARE_DOWNLOADER;
    const auto firmware_metadata_parser = this->scripts_path / SIGNED_FIRMWARE_METADATA_PARSER;
    const auto constants = this->scripts_path / CONSTANTS;

    const std::vector<std::string> download_args = {
        constants.string(), firmware_update_request.location, firmware_file_path.string(),
        firmware_update_request.signature.value(), firmware_update_request.signing_certificate.value()};
    int32_t retries = 0;
    const auto total_retries = firmware_update_request.retries.value_or(this->mod->config.DefaultRetries);
    const auto retry_interval =
        firmware_update_request.retry_interval_s.value_or(this->mod->config.DefaultRetryInterval);

    auto firmware_status_enum = types::system::FirmwareUpdateStatusEnum::DownloadFailed;
    types::system::FirmwareUpdateStatus firmware_status;
    firmware_status.request_id = firmware_update_request.request_id;
    firmware_status.firmware_update_status = firmware_status_enum;

    bool download_failed_published = false;
    bool verdict_published = false;
    RunOptions options;
    options.stop_requested = this->interrupt_firmware_download;
    options.callback = [this, &firmware_status, &download_failed_published,
                        &verdict_published](const std::string& output_line) {
        if (this->interrupt_firmware_download->load()) {
            return CmdControl::Terminate;
        }
        if (this->handle_weak_curves(output_line)) {
            return CmdControl::Continue;
        }
        firmware_status.firmware_update_status = types::system::string_to_firmware_update_status_enum(output_line);
        // Defer sending the SignatureVerified message because it needs to have the metadata attached to it
        if (firmware_status.firmware_update_status != types::system::FirmwareUpdateStatusEnum::SignatureVerified) {
            this->publish_firmware_update_status(firmware_status);
            download_failed_published =
                firmware_status.firmware_update_status == types::system::FirmwareUpdateStatusEnum::DownloadFailed;
            if (firmware_status.firmware_update_status == types::system::FirmwareUpdateStatusEnum::InvalidSignature) {
                verdict_published = true;
            }
        }
        return CmdControl::Continue;
    };
    bool cancelled = false;
    while (retries < total_retries) {
        retries += 1;
        download_failed_published = false;
        run_application(firmware_downloader.string(), download_args, options);
        if (verdict_published) {
            break;
        }
        cancelled = this->interrupt_firmware_download->load();
        if (!cancelled &&
            firmware_status.firmware_update_status == types::system::FirmwareUpdateStatusEnum::SignatureVerified) {
            break;
        }
        if (!cancelled && retries < total_retries) {
            const auto retry_at = std::chrono::steady_clock::now() + std::chrono::seconds(retry_interval);
            while (!cancelled && std::chrono::steady_clock::now() < retry_at) {
                std::this_thread::sleep_for(std::chrono::milliseconds(100));
                cancelled = this->interrupt_firmware_download->load();
            }
        }
        if (cancelled) {
            EVLOG_info << "Firmware download was interrupted, requestId: " << firmware_status.request_id;
            break;
        }
    }
    const bool parse_metadata = !cancelled && firmware_status.firmware_update_status ==
                                                  types::system::FirmwareUpdateStatusEnum::SignatureVerified;
    std::map<std::string, std::string> parsed_metadata;
    bool metadata_parsed = false;
    if (parse_metadata) {
        const std::vector<std::string> parser_args = {constants.string(), firmware_update_request.location,
                                                      firmware_file_path.string()};
        auto terminated = false;
        run_application(firmware_metadata_parser.string(), parser_args,
                        [&parsed_metadata, &terminated](const std::string& output_line) {
                            if (output_line.rfind('#', 0) == 0) {
                                return CmdControl::Continue;
                            }

                            std::string key;
                            std::string value;
                            if (!split_key_value(output_line, key, value)) {
                                EVLOG_error << "Firmware metadata parser returned invalid data: " << output_line;
                                terminated = true;
                                return CmdControl::Terminate;
                            }
                            parsed_metadata[key] = value;
                            return CmdControl::Continue;
                        });
        metadata_parsed = !terminated;
    }

    bool handed_over = false;
    {
        auto state = this->firmware_download_state.handle();
        cancelled = this->interrupt_firmware_download->load();
        // Handed over to installation, a later request no longer cancels it
        handed_over = !cancelled && metadata_parsed;
        *state = FirmwareDownloadState::Reporting;
    }

    if (handed_over) {
        types::system::FirmwareUpdateMetadata metadata;
        if (parsed_metadata.count("disable_connectors_during_install") != 0) {
            metadata.disable_connectors_during_install = parsed_metadata["disable_connectors_during_install"] == "true";
        }
        firmware_status.firmware_update_metadata.emplace(metadata);
        this->publish_firmware_update_status(firmware_status);
        verdict_published = true;
        this->initialize_firmware_installation(firmware_update_request, firmware_file_path);
    } else if (parse_metadata && cancelled) {
        EVLOG_info << "Firmware download was interrupted before SignatureVerified, requestId: "
                   << firmware_status.request_id;
    }
    if (!verdict_published && !download_failed_published) {
        firmware_status.firmware_update_status = types::system::FirmwareUpdateStatusEnum::DownloadFailed;
        this->publish_firmware_update_status(firmware_status);
    }

    {
        auto state = this->firmware_download_state.handle();
        *state = FirmwareDownloadState::Idle;
    }
    this->firmware_download_state.notify_all();

    EVLOG_info << "Firmware update thread finished";
}

void systemImpl::initialize_firmware_installation(const types::system::FirmwareUpdateRequest& firmware_update_request,
                                                  const fs::path& firmware_file_path) {
    if (firmware_update_request.install_timestamp.has_value() &&
        Everest::Date::from_rfc3339(firmware_update_request.install_timestamp.value()) > date::utc_clock::now()) {
        const auto install_timestamp = Everest::Date::from_rfc3339(firmware_update_request.install_timestamp.value());
        this->signed_firmware_update_install_timer.at(
            [this, firmware_update_request, firmware_file_path]() {
                this->install_signed_firmware(firmware_update_request, firmware_file_path);
            },
            install_timestamp);
        EVLOG_info << "Installation for firmware scheduled for: " << Everest::Date::to_rfc3339(install_timestamp);
        types::system::FirmwareUpdateStatus firmware_update_status;
        firmware_update_status.request_id = firmware_update_request.request_id;
        firmware_update_status.firmware_update_status = types::system::FirmwareUpdateStatusEnum::InstallScheduled;
        this->publish_firmware_update_status(firmware_update_status);
    } else {
        // start installation immediately
        this->update_firmware_thread = std::thread([this, firmware_update_request, firmware_file_path]() {
            this->install_signed_firmware(firmware_update_request, firmware_file_path);
        });
        this->update_firmware_thread.detach();
    }
}

void systemImpl::install_signed_firmware(const types::system::FirmwareUpdateRequest& firmware_update_request,
                                         const fs::path& firmware_file_path) {
    auto firmware_status_enum = types::system::FirmwareUpdateStatusEnum::Installing;
    types::system::FirmwareUpdateStatus firmware_status;
    firmware_status.request_id = firmware_update_request.request_id;
    firmware_status.firmware_update_status = firmware_status_enum;
    if (!this->firmware_installation_running) {
        this->firmware_installation_running = true;
        const auto firmware_installer = this->scripts_path / SIGNED_FIRMWARE_INSTALLER;
        const auto constants = this->scripts_path / CONSTANTS;
        const std::vector<std::string> install_args = {constants.string(), firmware_update_request.location,
                                                       firmware_file_path.string()};
        run_application(
            firmware_installer.string(), install_args, [this, &firmware_status](const std::string& output_line) {
                firmware_status.firmware_update_status =
                    types::system::string_to_firmware_update_status_enum(output_line);
                if (firmware_status.firmware_update_status != types::system::FirmwareUpdateStatusEnum::Installed ||
                    !this->mod->config.ResetAfterUpdate || this->mod->r_store.empty()) {
                    this->publish_firmware_update_status(firmware_status);
                }
                return CmdControl::Continue;
            });
        if (firmware_status.firmware_update_status == types::system::FirmwareUpdateStatusEnum::Installed) {
            if (this->mod->config.ResetAfterUpdate) {
                if (!this->mod->r_store.empty()) {
                    this->mod->r_store.at(0)->call_store(
                        boot_reason_key, boot_reason_to_string(types::system::BootReason::FirmwareUpdate));
                    this->mod->r_store.at(0)->call_store(pending_installed_request_id_key, firmware_status.request_id);
                    firmware_status.firmware_update_status = types::system::FirmwareUpdateStatusEnum::InstallRebooting;
                    this->publish_firmware_update_status(firmware_status);
                }
                std::this_thread::sleep_for(INSTALL_REBOOTING_NOTIFICATION_GRACE);

                auto reset_type = types::system::ResetType::Hard;
                bool firmware_installation_running_copy = this->firmware_installation_running;
                this->handle_reset(reset_type, firmware_installation_running_copy);
            } else {
                EVLOG_info << "Firmware installed but ResetAfterUpdate is false - skipping reset.";
                this->firmware_installation_running = false;
            }
        } else {
            // Installation finished without reaching Installed, so no reset is triggered.
            // Clear the flag so that a subsequent firmware update request is not rejected
            // by the firmware_installation_running guard above.
            this->firmware_installation_running = false;
        }
    } else {
        firmware_status.firmware_update_status = types::system::FirmwareUpdateStatusEnum::InstallationFailed;
        this->publish_firmware_update_status(firmware_status);
    }
}

types::system::UpdateFirmwareResponse
systemImpl::handle_update_firmware(types::system::FirmwareUpdateRequest& firmware_update_request) {
    if (is_option_like(firmware_update_request.location)) {
        EVLOG_warning << "Rejecting firmware update, location must not start with '-'";
        return types::system::UpdateFirmwareResponse::Rejected;
    }
    if (firmware_update_request.request_id == -1) {
        return this->handle_standard_firmware_update(firmware_update_request);
    } else {
        return this->handle_signed_fimware_update(firmware_update_request);
    }
};

void systemImpl::handle_allow_firmware_installation() {
    // TODO: implement me
}

types::system::UploadLogsResponse
systemImpl::handle_upload_logs(types::system::UploadLogsRequest& upload_logs_request) {

    types::system::UploadLogsResponse response;

    if (is_option_like(upload_logs_request.location)) {
        EVLOG_warning << "Rejecting log upload, location must not start with '-'";
        response.upload_logs_status = types::system::UploadLogsStatus::Rejected;
        return response;
    }

    {
        auto state = this->log_upload_state.handle();
        if (*state == LogUploadState::Uploading) {
            EVLOG_info << "Received Log upload request and log upload already running - cancelling current upload";
            this->interrupt_log_upload->store(true);
            response.upload_logs_status = types::system::UploadLogsStatus::AcceptedCanceled;
        } else {
            response.upload_logs_status = types::system::UploadLogsStatus::Accepted;
        }
    }

    // TODO(piet): consider start time and end time
    const auto diagnostics_file_path =
        create_temp_file(fs::temp_directory_path(), this->create_logs_filename("diagnostics"));
    const auto diagnostics_file_name = diagnostics_file_path.filename().string();

    response.file_name = diagnostics_file_name;

    const auto fake_diagnostics_file = json({{"diagnostics", {{"key", "value"}}}});
    std::ofstream diagnostics_file(diagnostics_file_path.c_str());
    diagnostics_file << fake_diagnostics_file.dump();

    this->upload_logs_thread = std::thread([this, upload_logs_request, diagnostics_file_name, diagnostics_file_path]() {
        {
            auto state = this->log_upload_state.handle();
            if (*state != LogUploadState::Idle) {
                EVLOG_info << "Waiting for other log upload to finish...";
                state.wait([&state]() { return *state == LogUploadState::Idle; });
                EVLOG_info << "Previous Log upload finished!";
            }
            *state = LogUploadState::Uploading;
            this->interrupt_log_upload->store(false);
        }
        EVLOG_info << "Starting upload of log file";
        const auto diagnostics_uploader = this->scripts_path / DIAGNOSTICS_UPLOADER;
        const auto constants = this->scripts_path / CONSTANTS;

        std::vector<std::string> args = {constants.string(), upload_logs_request.location, diagnostics_file_name,
                                         diagnostics_file_path.string()};
        int32_t retries = 0;
        const auto total_retries = upload_logs_request.retries.value_or(this->mod->config.DefaultRetries);
        const auto retry_interval =
            upload_logs_request.retry_interval_s.value_or(this->mod->config.DefaultRetryInterval);

        types::system::LogStatus log_status{types::system::LogStatusEnum::Idle,
                                            upload_logs_request.request_id.value_or(-1)};
        RunOptions options;
        options.stop_requested = this->interrupt_log_upload;
        options.callback = [this, &log_status](const std::string& output_line) {
            if (this->interrupt_log_upload->load()) {
                return CmdControl::Terminate;
            }
            if (this->handle_weak_curves(output_line)) {
                return CmdControl::Continue;
            }
            if (output_line == "Uploaded") {
                log_status.log_status = types::system::string_to_log_status_enum(output_line);
            } else if (output_line == "UploadFailure" || output_line == "PermissionDenied" ||
                       output_line == "BadMessage" || output_line == "NotSupportedOperation") {
                log_status.log_status = types::system::LogStatusEnum::UploadFailure;
            } else {
                log_status.log_status = types::system::LogStatusEnum::Uploading;
            }
            this->publish_log_status(log_status);
            return CmdControl::Continue;
        };
        while (retries < total_retries) {
            retries += 1;
            run_application(diagnostics_uploader.string(), args, options);
            if (log_status.log_status == types::system::LogStatusEnum::Uploaded) {
                break;
            }
            bool cancelled = this->interrupt_log_upload->load();
            if (!cancelled && retries < total_retries) {
                // command finished, but neither interrupted nor uploaded
                const auto retry_at = std::chrono::steady_clock::now() + std::chrono::seconds(retry_interval);
                while (!cancelled && std::chrono::steady_clock::now() < retry_at) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(100));
                    cancelled = this->interrupt_log_upload->load();
                }
            }
            if (cancelled) {
                break;
            }
        }
        bool cancelled = false;
        {
            auto state = this->log_upload_state.handle();
            cancelled =
                log_status.log_status != types::system::LogStatusEnum::Uploaded && this->interrupt_log_upload->load();
            *state = LogUploadState::Idle;
        }
        this->log_upload_state.notify_all();
        if (cancelled) {
            EVLOG_info << "Uploading Logs was interrupted, terminating upload script, requestId: "
                       << log_status.request_id;
            // N01.FR.20
            log_status.log_status = types::system::LogStatusEnum::AcceptedCanceled;
            this->publish_log_status(log_status);
        }
        EVLOG_info << "Log upload thread finished";
    });
    this->upload_logs_thread.detach();

    return response;
};

bool systemImpl::handle_is_reset_allowed(types::system::ResetType& type) {
    // Right now we dont want to reject a reset ever
    return true;
}

void systemImpl::handle_reset(types::system::ResetType& type, bool& scheduled) {
    // let the actual work be done by a worker thread, which can also delay it
    // a little bit (if configured) to allow e.g. clean shutdown of communication
    // channels in parallel when this call returns
    std::thread([this, type, scheduled] {
        EVLOG_info << "Reset request received: " << type << ", " << (scheduled ? "" : "not ") << "scheduled";
        if (!this->mod->r_store.empty() and !this->mod->r_store.at(0)->call_exists(boot_reason_key)) {
            const auto reason =
                scheduled ? types::system::BootReason::ScheduledReset : types::system::BootReason::RemoteReset;
            this->mod->r_store.at(0)->call_store(boot_reason_key, boot_reason_to_string(reason));
        }

        std::this_thread::sleep_for(std::chrono::seconds(this->mod->config.ResetDelay));

        if (type == types::system::ResetType::Soft) {
            EVLOG_info << "Performing soft reset now.";
            kill(getpid(), SIGTERM);
        } else {
            EVLOG_info << "Performing hard reset now.";
            kill(getpid(), SIGTERM); // FIXME(piet): Define appropriate behavior for hard reset
        }
    }).detach();
}

bool systemImpl::handle_set_system_time(std::string& timestamp) {
    // your code for cmd set_system_time goes here
    return true;
};

types::system::BootReason systemImpl::handle_get_boot_reason() {
    if (this->mod->r_store.empty()) {
        return types::system::BootReason::PowerUp;
    }
    auto reason_variant = this->mod->r_store.at(0)->call_load(boot_reason_key);
    auto* reason = std::get_if<std::string>(&reason_variant);
    std::string final_reason{boot_reason_to_string(types::system::BootReason::PowerUp)};
    if (reason != nullptr) {
        final_reason = *reason;
    }
    this->mod->r_store.at(0)->call_delete(boot_reason_key);
    return types::system::string_to_boot_reason(final_reason);
}

types::network::ConfigureNetworkResponse
systemImpl::handle_configure_network(types::network::ConfigureNetworkRequest& request) {
    types::network::ConfigureNetworkResponse response;
    response.status = types::network::ConfigureNetworkStatusEnum::NotSupported;
    return response;
}

} // namespace main
} // namespace module
