// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "PacketSniffer.hpp"

#include <fmt/format.h>

#include <fmt/chrono.h>

namespace module {

const bool PROMISC_MODE = true;
// Packets are handed over at the latest after this time. It also bounds how long stopping a capture takes, as the
// capture thread is not interrupted but left to collect what was received until the stop request
const int PACKET_BUFFER_TIMEOUT_MS = 100;
const int ALL_PACKETS_PROCESSED = -1;
const int WAIT_FOR_MS = 10;
const int BUFFERSIZE = 8192;

PacketSniffer::~PacketSniffer() {
    stop_capture();
}

void PacketSniffer::init() {
    // The device is opened again for every session, this only checks that it can be captured from
    char errbuf[PCAP_ERRBUF_SIZE]{""};
    pcap_t* handle = pcap_open_live(config.device.c_str(), BUFFERSIZE, PROMISC_MODE, PACKET_BUFFER_TIMEOUT_MS, errbuf);
    std::string errb{errbuf};
    if (handle == nullptr) {
        EVLOG_error << fmt::format("Could not open device \"{}\", Sniffing disabled.{}", config.device,
                                   errb.size() > 0 ? (std::string(" Error: ") + errb) : "");
        return;
    }

    EVLOG_info << fmt::format("Sniffing on device \"{}\" with data link type {}", config.device,
                              pcap_datalink_val_to_name(pcap_datalink(handle)));
    pcap_close(handle);

    r_evse_manager->subscribe_session_event([this](types::evse_manager::SessionEvent session_event) {
        if (session_event.event == types::evse_manager::SessionEventEnum::SessionStarted) {
            if (!session_event.session_started.has_value()) {
                EVLOG_warning << "SessionStarted event type doesn't contain session_started data. Ignoring this event.";
                return;
            }

            std::string logging_path;
            if (!config.session_logging_path.empty()) {
                logging_path = config.session_logging_path;
            } else if (session_event.session_started->logging_path.has_value()) {
                logging_path = session_event.session_started->logging_path.value();
            } else {
                EVLOG_warning << "No logging path configured and none provided in SessionStarted event. "
                                 "Skipping capture.";
                return;
            }

            start_capture(logging_path, session_event.uuid);
        } else if (session_event.event == types::evse_manager::SessionEventEnum::SessionFinished) {
            stop_capture();
        }
    });
}

void PacketSniffer::ready() {
}

void PacketSniffer::start_capture(const std::string& logpath, const std::string& session_id) {
    const std::lock_guard<std::mutex> lock(capture_mutex);

    if (capture_running) {
        EVLOG_warning << fmt::format("Capturing already started. Ignoring this SessionStarted event");
        return;
    }
    // in case the previous capture ended on its own (read error) and no SessionFinished followed
    finish_capture();

    std::string fn = fmt::format("{}/{}-traffic.pcap", logpath, config.device);
    if (not config.session_logging_path.empty()) {
        const auto now = std::chrono::system_clock::now();
        const auto time_t_now = std::chrono::system_clock::to_time_t(now);
        std::tm local_tm{};
        localtime_r(&time_t_now, &local_tm);
        const auto timestamp = fmt::format("{:%Y-%m-%d_%H-%M-%S%z}", local_tm);
        fn = fmt::format("{}/{}_{}_{}.pcap", logpath, timestamp, session_id, config.device);
    }

    // A handle per session: packets buffered while no session was active and a device that was re-created do not carry
    // over to the next session
    char errbuf[PCAP_ERRBUF_SIZE]{""};
    p_handle = pcap_open_live(config.device.c_str(), BUFFERSIZE, PROMISC_MODE, PACKET_BUFFER_TIMEOUT_MS, errbuf);
    if (p_handle == nullptr) {
        EVLOG_error << fmt::format("Could not open device \"{}\", not capturing to {}. Error: {}", config.device, fn,
                                   errbuf);
        return;
    }

    EVLOG_info << fmt::format("Starting capturing to {}", fn);

    if ((pdumpfile = pcap_dump_open(p_handle, fn.c_str())) == nullptr) {
        EVLOG_error << fmt::format("Error opening savefile {} for writing: {}", fn, pcap_geterr(p_handle));
        pcap_close(p_handle);
        p_handle = nullptr;
        return;
    }

    dump_filename = fn;
    capturing_stopped = false;
    capture_running = true;
    capture_thread = std::thread(&PacketSniffer::capture, this, p_handle, pdumpfile);
}

void PacketSniffer::stop_capture() {
    const std::lock_guard<std::mutex> lock(capture_mutex);
    finish_capture();
}

void PacketSniffer::finish_capture() {
    if (not capture_thread.joinable()) {
        // SessionFinished without a capture
        return;
    }

    // No pcap_breakloop() here: it would drop the packets that are buffered but not handed over yet, and a request
    // that is not consumed by a pcap_dispatch() call stays pending in the handle. The capture thread returns within
    // the packet buffer timeout.
    capturing_stopped = true;
    capture_thread.join();

    pcap_dump_close(pdumpfile);
    pdumpfile = nullptr;
    pcap_close(p_handle);
    p_handle = nullptr;
    EVLOG_info << fmt::format("Stopped capturing to {}", dump_filename);
}

void PacketSniffer::capture(pcap_t* handle, pcap_dumper_t* dumpfile) {
    bool stop_requested = false;
    while (true) {
        const int ret = pcap_dispatch(handle, ALL_PACKETS_PROCESSED, &pcap_dump, reinterpret_cast<u_char*>(dumpfile));
        if (ret <= PCAP_ERROR) {
            const std::string base_msg = fmt::format("Error reading packets from interface \"{}\"", config.device);
            if (ret == PCAP_ERROR) {
                EVLOG_error << fmt::format("{}, error: {}", base_msg, pcap_geterr(handle));
            } else {
                EVLOG_error << fmt::format("{}, unexpected error: {}", base_msg, ret);
            }
            break;
        }
        if (stop_requested) {
            break;
        }
        // after the stop request, read once more to get the packets received up to it
        stop_requested = capturing_stopped;
        if (not stop_requested) {
            std::this_thread::sleep_for(std::chrono::milliseconds(WAIT_FOR_MS));
        }
    }

    capture_running = false;
}

} // namespace module
