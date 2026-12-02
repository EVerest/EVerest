// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <charge_bridge/firmware_update/update_refusal.hpp>
#include <charge_bridge/utilities/filesystem.hpp>
#include <charge_bridge/utilities/sync_udp_client.hpp>

#include <fstream>
#include <functional>

namespace charge_bridge::firmware_update {

/// Request/reply budget every request of the firmware management socket uses unless it passes its
/// own: the reply is awaited for default_udp_timeout_ms and the datagram is retransmitted
/// default_udp_retries times, so a request to an unreachable device takes retries * timeout to fail.
/// Sized for the slow, one-shot firmware operations (a device in bootloader mode is answering while
/// it erases flash); periodic callers pass a short budget of their own instead.
constexpr std::uint16_t default_udp_retries = 3;
constexpr std::uint16_t default_udp_timeout_ms = 3000;

/// Outcome of an upload step. A cancelled upload is reported separately from a failed one because
/// the two are indistinguishable to the caller otherwise, while only \ref aborted is an expected,
/// non-error result (see the abort_requested note on \ref sync_fw_updater).
///
/// \ref refused_at_start and \ref refused_at_finish mean that the module answered and said no
/// (AUR_Bad), as opposed to not answering: that is how a refusal of the update is signalled on the
/// wire, see update_refusal.hpp.
enum class upload_result {
    ok,
    failed,
    aborted,
    refused_at_start,
    refused_at_finish,
};

struct fw_update_config {
    std::string cb;
    std::uint16_t cb_port;
    std::string cb_remote;
    std::string fw_path;
    bool fw_update_on_start;
};

class sync_fw_updater {
public:
    /// @param abort_requested Optional cancellation check, polled before every firmware chunk is
    /// sent and while any request waits for its reply (version probe, upload start, chunk, connection
    /// check). Returning true aborts the (potentially multi-minute) upload and bounds every probe to
    /// a fraction of a second, so a shutdown does not have to wait for the flash or for a full retry
    /// budget to expire. The abort is reported like any other failure; it happens before the finish
    /// packet, so the device keeps running its previous firmware. The finish handshake itself is
    /// intentionally not cancellable. Defaults to an empty check, i.e. no cancellation at all.
    sync_fw_updater(fw_update_config const& config, std::function<bool()> abort_requested = {});
    ~sync_fw_updater() = default;

    std::optional<std::string> get_fw_version();
    bool switch_bank();
    /// Silent management-port ping: unlike quick_check_connection()/check_connection() it reports
    /// nothing, which makes it usable as a periodic liveness probe.
    /// @param timeout_ms How long a single attempt waits for the reply.
    /// @param retries How often the ping is retransmitted after an unanswered attempt, so an
    /// unanswered ping costs retries * timeout_ms (the abort check, if armed, cuts that short). A
    /// reachable device answers the first attempt, so its cost is one round trip regardless.
    /// The defaults are the slow firmware budget (3 x 3000 ms = 9 s); a caller on a fixed cadence
    /// must pass a budget that fits its cycle.
    bool ping(std::uint16_t timeout_ms = default_udp_timeout_ms, std::uint16_t retries = default_udp_retries);
    /// Uploads the bundle and reports the outcome on the console. ok means that the module
    /// acknowledged the whole upload, not that it runs the bundle: the bank swap follows the last
    /// reply, see installed_fw_differs_from_bundle().
    upload_result upload_fw();
    /// The version in the header of the bundle file; empty if the file cannot be read.
    std::string bundle_version();
    /// The version the module runs, if it answers and it is not the version of the bundle. Used
    /// after an acknowledged upload to find an update the module did not activate.
    std::optional<std::string> installed_fw_differs_from_bundle();

    void print_fw_version();
    bool print_switch_bank();
    bool quick_check_connection();
    bool check_connection();
    bool check_if_correct_fw_installed();

private:
    bool check_reply(utilities::sync_udp_client::reply const& val);
    status_reply classify(utilities::sync_udp_client::reply const& val);
    bool is_abort_requested() const;
    std::string connection_result_message(bool connected) const;

    upload_result upload_firmware();

    status_reply upload_init(const fs::path& file_path, std::uint32_t& offset,
                             charge_bridge::filesystem_utils::CryptSignedHeader& hdr);
    upload_result upload_transfer(const fs::path& file_path, std::uint16_t& sector, std::uint32_t offset,
                                  std::uint32_t& total_bytes);
    status_reply upload_finish(const fs::path& file_path, std::uint32_t total_bytes,
                               const charge_bridge::filesystem_utils::CryptSignedHeader& hdr);

    everest::lib::io::udp::udp_payload make_fw_chunk(std::uint16_t sector, std::uint8_t last_chunk,
                                                     std::vector<std::uint8_t> const& data);

    utilities::sync_udp_client m_udp;
    fw_update_config m_config;
    std::function<bool()> m_abort_requested;
    static const std::uint32_t app_udp_sector_size;
    static const std::uint16_t sub_chunk_size;
};
} // namespace charge_bridge::firmware_update
