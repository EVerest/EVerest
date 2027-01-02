// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <atomic>
#include <condition_variable>
#include <mutex>

#include "charge_point_test_base.hpp"

namespace ocpp::v16 {

namespace {

/// \brief Blocks callers of \ref wait until it is opened or \p timeout has passed
class Gate {
public:
    explicit Gate(std::chrono::milliseconds timeout) : timeout(timeout) {
    }

    void open() {
        {
            const std::lock_guard<std::mutex> lock(this->mtx);
            this->opened = true;
        }
        this->cv.notify_all();
    }

    void wait() {
        {
            const std::lock_guard<std::mutex> lock(this->mtx);
            this->waiting = true;
        }
        this->cv.notify_all();
        std::unique_lock<std::mutex> lock(this->mtx);
        this->cv.wait_for(lock, this->timeout, [this]() { return this->opened; });
    }

    bool wait_until_waiting(std::chrono::milliseconds timeout) {
        std::unique_lock<std::mutex> lock(this->mtx);
        return this->cv.wait_for(lock, timeout, [this]() { return this->waiting; });
    }

private:
    const std::chrono::milliseconds timeout;
    std::mutex mtx;
    std::condition_variable cv;
    bool opened{false};
    bool waiting{false};
};

constexpr std::int32_t HEARTBEAT_INTERVAL_S = 1;

} // namespace

class ChargePointCertificateTaskTest : public ChargePointTestBase {
protected:
    void SetUp() override {
        ChargePointTestBase::SetUp();

        // The OCSP update is part of the PnC feature profile, which the shared test config does not list.
        std::ifstream ifs(CONFIG_FILE_LOCATION_V16);
        auto config = nlohmann::json::parse(ifs);
        config["Core"]["SupportedFeatureProfiles"] =
            config["Core"]["SupportedFeatureProfiles"].get<std::string>() + ",PnC";
        this->configuration = std::make_unique<ChargePointConfiguration>(config.dump(), CONFIG_DIR_V16,
                                                                         this->tmp_dir / "user_config.json");
    }

    nlohmann::json response_payload_for_locked(const std::string& action) override {
        if (action == "BootNotification") {
            return nlohmann::json{{"currentTime", ocpp::DateTime().to_rfc3339()},
                                  {"interval", HEARTBEAT_INTERVAL_S},
                                  {"status", "Accepted"}};
        }
        return ChargePointTestBase::response_payload_for_locked(action);
    }

    /// \brief A CertificateSigned.req for the V2G certificate, which makes the charge point update its OCSP cache
    void send_v2g_certificate_signed(const std::string& message_id) {
        const nlohmann::json certificate_signed{{"certificateChain", "-----BEGIN CERTIFICATE-----"}};
        this->to_charge_point(nlohmann::json::array({2,
                                                     message_id,
                                                     "DataTransfer",
                                                     {{"vendorId", "org.openchargealliance.iso15118pnc"},
                                                      {"messageId", "CertificateSigned"},
                                                      {"data", certificate_signed.dump()}}})
                                  .dump());
    }
};

// EvseSecurity and, for every certificate, the CSMS may take long to answer during an OCSP update. The timers of the
// charge point keep running meanwhile.
TEST_F(ChargePointCertificateTaskTest, OcspUpdateDoesNotHoldUpTheTimers) {
    ON_CALL(*this->evse_security, update_leaf_certificate(::testing::_, ::testing::_))
        .WillByDefault(::testing::Return(InstallCertificateResult::Accepted));

    // Outlives the charge point, whose destruction waits for a running OCSP update
    Gate evse_security_answers{WAIT_TIMEOUT};
    ON_CALL(*this->evse_security, get_v2g_ocsp_request_data()).WillByDefault([&evse_security_answers]() {
        evse_security_answers.wait();
        return std::vector<OCSPRequestData>{};
    });
    auto charge_point = make_charge_point();

    charge_point->start({}, BootReasonEnum::PowerUp, {});
    charge_point->on_websocket_connected(0, ocpp::v2::NetworkConnectionProfile{}, ocpp::OcppProtocolVersion::v16);
    ASSERT_TRUE(wait_for_action_count("BootNotification", 1, WAIT_TIMEOUT));
    ASSERT_TRUE(wait_for_all_answered());

    send_v2g_certificate_signed("certificate-signed");
    const auto answer = wait_for_answer("certificate-signed");
    ASSERT_TRUE(answer.has_value());
    ASSERT_EQ(nlohmann::json::parse(answer->at(2).at("data").get<std::string>()).at("status"), "Accepted");
    ASSERT_TRUE(evse_security_answers.wait_until_waiting(WAIT_TIMEOUT)) << "the OCSP cache update did not start";

    const auto heartbeats = count_action("Heartbeat");
    EXPECT_TRUE(wait_for_action_count("Heartbeat", heartbeats + 2, std::chrono::seconds(5 * HEARTBEAT_INTERVAL_S)))
        << "no Heartbeat.req while the OCSP cache update waits for EvseSecurity";

    evse_security_answers.open();
    charge_point->stop();
}

} // namespace ocpp::v16
