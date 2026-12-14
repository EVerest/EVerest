// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <gtest/gtest.h>

#include <string>

#include <everest/ocpp_module_common/conversions.hpp>

namespace {

using ocpp_module_common::conversions::truncate_utf8;

TEST(TruncateUtf8, text_within_the_limit_is_unchanged) {
    EXPECT_EQ(truncate_utf8("", 3), "");
    EXPECT_EQ(truncate_utf8("abc", 3), "abc");
    EXPECT_EQ(truncate_utf8("a\u00fc", 3), "a\u00fc");
}

TEST(TruncateUtf8, ascii_is_cut_at_the_limit) {
    EXPECT_EQ(truncate_utf8("abcd", 3), "abc");
    EXPECT_EQ(truncate_utf8("abcd", 0), "");
}

TEST(TruncateUtf8, a_character_that_does_not_fit_is_dropped_as_a_whole) {
    EXPECT_EQ(truncate_utf8("ab\u00fcd", 3), "ab");
    EXPECT_EQ(truncate_utf8("a\u20acd", 2), "a");
    EXPECT_EQ(truncate_utf8("a\u20acd", 3), "a");
    EXPECT_EQ(truncate_utf8("\U0001f50cd", 3), "");
}

TEST(TruncateUtf8, a_character_that_ends_at_the_limit_is_kept) {
    EXPECT_EQ(truncate_utf8("a\u00fcd", 3), "a\u00fc");
    EXPECT_EQ(truncate_utf8("\U0001f50cd", 4), "\U0001f50c");
}

} // namespace
