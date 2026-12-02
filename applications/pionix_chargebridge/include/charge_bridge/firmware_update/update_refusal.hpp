// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <protocol/cb_management.h>
#include <string>

// A firmware update the module refuses.
//
// The module accepts an update only while all relays are off, and its Secure firmware activates a
// bundle only if it belongs to the same firmware generation (ChargeBridge safety document, chapter
// 13 and 17.2). The protocol has no reason code: a refusal is the same AUR_Bad every other failure
// of that step gives, or - at the bank swap, which happens after the last reply - nothing at all.
// What can be told apart is the step, and that the module answered at all. The functions here do
// that, as pure functions of their arguments so that the tests can run them.
namespace charge_bridge::firmware_update {

// What a status reply (CbStructType tag followed by one AppUDPResponse) says.
enum class status_reply {
    none, // no reply, or not a status reply
    ok,   // AUR_Ok
    bad,  // AUR_Bad: the module answered and said no
};

inline status_reply classify_status_reply(std::uint8_t const* data, std::size_t size) {
    if (data == nullptr or size != (sizeof(CbStructType) + sizeof(AppUDPResponse))) {
        return status_reply::none;
    }
    AppUDPResponse response{};
    std::memcpy(&response, data + sizeof(CbStructType), sizeof(response));
    if (response == AppUDPResponse::AUR_Ok) {
        return status_reply::ok;
    }
    if (response == AppUDPResponse::AUR_Bad) {
        return status_reply::bad;
    }
    return status_reply::none;
}

// --- operator texts ------------------------------------------------------------------------------

// AUR_Bad to CbFirmwareStart: the module did not erase its inactive bank.
constexpr auto refused_at_start_text =
    "Firmware update refused by the module at the start of the upload. The module accepts an update only while all "
    "relays are off and no switch-off delay runs; an update during a charging session is refused. End the session "
    "and try again. (The module gives no reason: a failed erase of its flash is answered in the same way.)";

// AUR_Bad to CbFirmwareFinish: the image is on the inactive bank and the module will not use it.
constexpr auto refused_at_finish_text =
    "Firmware update refused by the module at the end of the upload: the image failed the check of its length, "
    "hash or signature, or the bundle belongs to another firmware generation (the size of its Secure zone differs: "
    "downgrade barrier). The module keeps running the installed firmware. (The module gives no reason.)";

// The upload was acknowledged, the module answers again and still runs another version.
inline std::string not_activated_text(std::string const& installed, std::string const& bundle) {
    return "Firmware update not activated by the module: the upload of \"" + bundle +
           "\" was accepted, but the module still runs \"" + installed +
           "\". The Secure firmware refuses to activate a bundle while a relay is on or a switch-off delay runs, "
           "and a bundle that it does not permit to replace the installed firmware (downgrade). The module gives "
           "no reason. Its relays stay off for 60 s after the last step of an update.";
}

inline std::string given_up_text(std::string const& bundle) {
    return "Firmware update to \"" + bundle +
           "\" is not tried again: the module refused it. The module keeps the installed firmware. It is tried again "
           "when "
           "this tool connects to the module again or is restarted.";
}

// --- how often a refused update is tried ----------------------------------------------------------

enum class update_outcome {
    installed,     // the module runs the bundle
    refused,       // the module said no at the start or at the end of the upload
    not_activated, // upload acknowledged, the module still runs another version
    failed,        // no answer, file error, aborted: says nothing about the module's decision
};

// An update that the module refuses is not started again with every connection cycle: the upload
// takes minutes and each attempt holds the relays of the module off for 60 s. A refusal at the start
// costs nothing and has a cause that passes (a relay still on), so it is tried max_start_refusals
// times; an update that was uploaded and then not activated is not tried again. Counted per bundle
// version: another bundle, or a successful installation, starts anew.
//
// A re-connect starts anew as well (reset()): a module that was connected, was lost and comes back
// gets the full number of attempts again, like after a restart of the tool. "Connected" is the
// state in which the manager of charge_bridge has its runtime up; the re-connect is the moment it
// has torn the runtime down after the loss, which is the event that makes it call the update again.
// Attempts made before the runtime was up - the refusals themselves - are not a re-connect, so a
// module cannot earn new attempts by refusing. What a module that refuses and drops the link in a
// loop gets is therefore one cycle of attempts per established and lost connection: at most one
// upload of the image per such connection (an update that was uploaded gives up at once), which is
// what the tool did before this policy existed, and at most max_start_refusals start requests,
// which carry no image.
class update_attempt_policy {
public:
    static constexpr int max_start_refusals = 3;

    bool may_attempt(std::string const& bundle) const {
        return bundle != m_bundle or not m_given_up;
    }

    void record(std::string const& bundle, update_outcome outcome) {
        if (bundle != m_bundle) {
            m_bundle = bundle;
            m_refusals = 0;
            m_given_up = false;
        }
        switch (outcome) {
        case update_outcome::installed:
            m_refusals = 0;
            m_given_up = false;
            break;
        case update_outcome::refused:
            m_refusals += 1;
            m_given_up = m_refusals >= max_start_refusals;
            break;
        case update_outcome::not_activated:
            m_given_up = true;
            break;
        case update_outcome::failed:
            break;
        }
    }

    // The connection to the module was established and lost: what was counted belongs to the
    // connection before.
    void reset() {
        m_bundle.clear();
        m_refusals = 0;
        m_given_up = false;
    }

    int refusals() const {
        return m_refusals;
    }

private:
    std::string m_bundle;
    int m_refusals{0};
    bool m_given_up{false};
};

} // namespace charge_bridge::firmware_update
