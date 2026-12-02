// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

// A firmware update the module refuses: how it is recognised on the wire, what the operator is
// told, and that it is not tried again without end.
//
// The module accepts an update only while its relays are off and activates only a bundle its Secure
// firmware permits (ChargeBridge safety document, chapter 13 and 17.2). The protocol has no reason
// code, so the one thing that can be recognised is that the module answered and said no.

#include <charge_bridge/firmware_update/update_refusal.hpp>

#include <gtest/gtest.h>

#include <cstring>
#include <string>
#include <vector>

namespace {

using namespace charge_bridge::firmware_update;

std::vector<std::uint8_t> status_packet(AppUDPResponse response) {
    std::vector<std::uint8_t> buffer(sizeof(CbStructType) + sizeof(AppUDPResponse));
    auto const type = CbStructType::CST_CbFirmwareReply;
    std::memcpy(buffer.data(), &type, sizeof(type));
    std::memcpy(buffer.data() + sizeof(type), &response, sizeof(response));
    return buffer;
}

bool contains(std::string const& where, std::string const& what) {
    return where.find(what) != std::string::npos;
}

TEST(update_refusal, a_bad_reply_is_told_from_no_reply) {
    auto const ok = status_packet(AppUDPResponse::AUR_Ok);
    auto const bad = status_packet(AppUDPResponse::AUR_Bad);
    EXPECT_EQ(classify_status_reply(ok.data(), ok.size()), status_reply::ok);
    EXPECT_EQ(classify_status_reply(bad.data(), bad.size()), status_reply::bad);
    EXPECT_EQ(classify_status_reply(nullptr, 0), status_reply::none);
}

TEST(update_refusal, anything_that_is_not_a_status_reply_counts_as_no_reply) {
    auto bad = status_packet(AppUDPResponse::AUR_Bad);
    // One byte short, one byte long: not the shape of a status reply.
    EXPECT_EQ(classify_status_reply(bad.data(), bad.size() - 1), status_reply::none);
    bad.push_back(0);
    EXPECT_EQ(classify_status_reply(bad.data(), bad.size()), status_reply::none);
    // The right size with a value that is neither answer (a version string of that length).
    std::vector<std::uint8_t> other = {0xF9, 0xFF, 'v', '1', '.', '2'};
    EXPECT_EQ(classify_status_reply(other.data(), other.size()), status_reply::none);
}

TEST(update_refusal, the_texts_name_the_refusal_and_its_causes) {
    std::string const start = refused_at_start_text;
    EXPECT_TRUE(contains(start, "refused by the module"));
    EXPECT_TRUE(contains(start, "all relays are off"));
    EXPECT_TRUE(contains(start, "charging session"));

    std::string const finish = refused_at_finish_text;
    EXPECT_TRUE(contains(finish, "refused by the module"));
    EXPECT_TRUE(contains(finish, "signature"));
    EXPECT_TRUE(contains(finish, "downgrade"));

    auto const not_activated = not_activated_text("v2.0", "v1.0");
    EXPECT_TRUE(contains(not_activated, "not activated by the module"));
    EXPECT_TRUE(contains(not_activated, "\"v1.0\""));
    EXPECT_TRUE(contains(not_activated, "still runs \"v2.0\""));
    EXPECT_TRUE(contains(not_activated, "relay is on"));
    EXPECT_TRUE(contains(not_activated, "downgrade"));
    EXPECT_TRUE(contains(not_activated, "60 s"));

    EXPECT_TRUE(contains(given_up_text("v1.0"), "not tried again"));
    EXPECT_TRUE(contains(given_up_text("v1.0"), "connects to the module again"));
}

TEST(update_refusal, a_refusal_at_the_start_is_tried_a_bounded_number_of_times) {
    update_attempt_policy policy;
    EXPECT_TRUE(policy.may_attempt("v1"));
    for (int i = 0; i < update_attempt_policy::max_start_refusals; ++i) {
        EXPECT_TRUE(policy.may_attempt("v1")) << i;
        policy.record("v1", update_outcome::refused);
    }
    EXPECT_FALSE(policy.may_attempt("v1"));
    EXPECT_EQ(policy.refusals(), update_attempt_policy::max_start_refusals);
}

TEST(update_refusal, an_update_that_was_not_activated_is_not_tried_again) {
    update_attempt_policy policy;
    policy.record("v1", update_outcome::not_activated);
    EXPECT_FALSE(policy.may_attempt("v1"));
}

TEST(update_refusal, another_bundle_starts_anew) {
    update_attempt_policy policy;
    policy.record("v1", update_outcome::not_activated);
    EXPECT_TRUE(policy.may_attempt("v2"));
    policy.record("v2", update_outcome::refused);
    EXPECT_TRUE(policy.may_attempt("v2"));
    EXPECT_EQ(policy.refusals(), 1);
}

TEST(update_refusal, a_re_connect_gives_the_full_number_of_attempts_again) {
    update_attempt_policy policy;
    for (int i = 0; i < update_attempt_policy::max_start_refusals; ++i) {
        policy.record("v1", update_outcome::refused);
    }
    ASSERT_FALSE(policy.may_attempt("v1"));

    policy.reset();
    EXPECT_EQ(policy.refusals(), 0);
    for (int i = 0; i < update_attempt_policy::max_start_refusals; ++i) {
        EXPECT_TRUE(policy.may_attempt("v1")) << i;
        policy.record("v1", update_outcome::refused);
    }
    EXPECT_FALSE(policy.may_attempt("v1"));
}

TEST(update_refusal, a_re_connect_allows_one_more_upload_of_an_update_that_was_not_activated) {
    update_attempt_policy policy;
    policy.record("v1", update_outcome::not_activated);
    ASSERT_FALSE(policy.may_attempt("v1"));
    policy.reset();
    EXPECT_TRUE(policy.may_attempt("v1"));
    // One upload per connection, not three: it gives up at once again.
    policy.record("v1", update_outcome::not_activated);
    EXPECT_FALSE(policy.may_attempt("v1"));
}

TEST(update_refusal, without_a_re_connect_nothing_gives_new_attempts) {
    // Neither asking again nor failures without an answer between the refusals: only reset(), which
    // the manager calls when a connection that was up has been lost.
    update_attempt_policy policy;
    for (int i = 0; i < update_attempt_policy::max_start_refusals; ++i) {
        policy.record("v1", update_outcome::refused);
        policy.record("v1", update_outcome::failed);
    }
    for (int i = 0; i < 100; ++i) {
        EXPECT_FALSE(policy.may_attempt("v1"));
        policy.record("v1", update_outcome::failed);
    }
}

TEST(update_refusal, a_failure_without_an_answer_and_a_success_do_not_count_as_refusals) {
    update_attempt_policy policy;
    for (int i = 0; i < 10; ++i) {
        policy.record("v1", update_outcome::failed);
    }
    EXPECT_TRUE(policy.may_attempt("v1"));
    policy.record("v1", update_outcome::refused);
    policy.record("v1", update_outcome::refused);
    policy.record("v1", update_outcome::installed);
    EXPECT_EQ(policy.refusals(), 0);
    EXPECT_TRUE(policy.may_attempt("v1"));
}

} // namespace
