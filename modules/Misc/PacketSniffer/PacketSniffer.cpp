// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include "PacketSniffer.hpp"

#include <fmt/format.h>

#include <fmt/chrono.h>

#include <cerrno>
#include <cstring>
#include <system_error>

#include <poll.h>

namespace module {

const int PROMISC_MODE = 1;
const int IMMEDIATE_MODE = 1;
const int NONBLOCKING = 1;
const int ALL_PACKETS_PROCESSED = -1;
// The capture thread waits at most this long for packets before it checks for a stop request
const int POLL_TIMEOUT_MS = 100;
const int BUFFERSIZE = 8192;

namespace {
/// Opens \p device for capturing. The handle is non-blocking and in immediate mode: the capture thread waits for
/// packets with poll() and a received packet can be read right away. pcap_dispatch() on a blocking handle does not
/// return while the device is idle, and packets that libpcap still buffers would be lost when the capture is stopped.
/// \returns nullptr and sets \p error on failure
pcap_t* open_device(const std::string& device, std::string& error) {
    char errbuf[PCAP_ERRBUF_SIZE]{""};
    pcap_t* handle = pcap_create(device.c_str(), errbuf);
    if (handle == nullptr) {
        error = errbuf;
        return nullptr;
    }

    pcap_set_snaplen(handle, BUFFERSIZE);
    pcap_set_promisc(handle, PROMISC_MODE);
    pcap_set_immediate_mode(handle, IMMEDIATE_MODE);

    const int status = pcap_activate(handle);
    if (status < 0) {
        // for some errors the status is generic and the handle has the reason; without one libpcap repeats the status
        error = pcap_statustostr(status);
        const std::string detail = pcap_geterr(handle);
        if (not detail.empty() and detail != error) {
            error += " (" + detail + ")";
        }
    } else if (pcap_setnonblock(handle, NONBLOCKING, errbuf) == PCAP_ERROR) {
        error = errbuf;
    } else if (pcap_get_selectable_fd(handle) == PCAP_ERROR) {
        error = "no file descriptor to wait for packets";
    } else {
        return handle;
    }

    pcap_close(handle);
    return nullptr;
}
} // namespace

PacketSniffer::~PacketSniffer() {
    stop_capture();
}

void PacketSniffer::init() {
    // The device is opened again for every session. A device that cannot be opened now may exist and be up when a
    // session starts, so this only reports the state at startup.
    std::string errb;
    pcap_t* handle = open_device(config.device, errb);
    if (handle == nullptr) {
        EVLOG_warning << fmt::format("Could not open device \"{}\", trying again when a session starts.{}",
                                     config.device, errb.size() > 0 ? (std::string(" Error: ") + errb) : "");
    } else {
        EVLOG_info << fmt::format("Sniffing on device \"{}\" with data link type {}", config.device,
                                  pcap_datalink_val_to_name(pcap_datalink(handle)));
        pcap_close(handle);
    }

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
    std::string error;
    p_handle = open_device(config.device, error);
    if (p_handle == nullptr) {
        EVLOG_error << fmt::format("Could not open device \"{}\", not capturing to {}. Error: {}", config.device, fn,
                                   error);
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
    try {
        capture_thread = std::thread(&PacketSniffer::capture, this, p_handle, pdumpfile);
    } catch (const std::system_error& e) {
        // without this the next SessionStarted would be ignored as "already started"
        capture_running = false;
        EVLOG_error << fmt::format("Could not start the capture thread, not capturing to {}. Error: {}", fn, e.what());
        pcap_dump_close(pdumpfile);
        pdumpfile = nullptr;
        pcap_close(p_handle);
        p_handle = nullptr;
    }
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

    // No pcap_breakloop() here: a request that is not consumed by a pcap_dispatch() call stays pending in the handle.
    // The capture thread notices the stop request within POLL_TIMEOUT_MS.
    capturing_stopped = true;
    capture_thread.join();

    pcap_dump_close(pdumpfile);
    pdumpfile = nullptr;
    pcap_close(p_handle);
    p_handle = nullptr;
    EVLOG_info << fmt::format("Stopped capturing to {}", dump_filename);
}

void PacketSniffer::capture(pcap_t* handle, pcap_dumper_t* dumpfile) {
    const std::string base_msg = fmt::format("Error reading packets from interface \"{}\"", config.device);
    pollfd pfd{pcap_get_selectable_fd(handle), POLLIN, 0};

    bool stop_requested = false;
    while (true) {
        // only what poll() reports in this iteration counts, it is not called for the last read and can be interrupted
        pfd.revents = 0;
        if (not stop_requested) {
            const int ready = poll(&pfd, 1, POLL_TIMEOUT_MS);
            if (ready < 0 and errno != EINTR) {
                EVLOG_error << fmt::format("{}, poll failed: {}", base_msg, std::strerror(errno));
                break;
            }
        }

        const int ret = pcap_dispatch(handle, ALL_PACKETS_PROCESSED, &pcap_dump, reinterpret_cast<u_char*>(dumpfile));
        if (ret <= PCAP_ERROR) {
            if (ret == PCAP_ERROR) {
                EVLOG_error << fmt::format("{}, error: {}", base_msg, pcap_geterr(handle));
            } else {
                EVLOG_error << fmt::format("{}, unexpected error: {}", base_msg, ret);
            }
            break;
        }
        if (ret == 0 and (pfd.revents & (POLLERR | POLLHUP | POLLNVAL)) != 0) {
            // a non-blocking pcap_dispatch() does not report this, poll() would return immediately from now on
            EVLOG_error << fmt::format("{}, the interface went down or disappeared", base_msg);
            break;
        }

        if (stop_requested) {
            break;
        }
        // after the stop request, read once more to get the packets received up to it
        stop_requested = capturing_stopped;
    }

    // the file is closed when the capture is stopped; if the capture ended on its own that can be much later
    pcap_dump_flush(dumpfile);
    capture_running = false;
}

} // namespace module
