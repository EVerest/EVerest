// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#include <gtest/gtest.h>

#include <string>

#include <ocpp/common/cistring.hpp>
#include <ocpp/common/string.hpp>

namespace ocpp {
namespace {

// 20 characters, 38 bytes in UTF-8
const std::string NON_ASCII_20 = "ModelÄÖÜßΩμ€✓ÄÖÜßΩμ€";

} // namespace

TEST(StringTest, LengthIsCountedInCharactersNotBytes) {
    ASSERT_EQ(NON_ASCII_20.size(), 38U);
    EXPECT_EQ(String<20>(NON_ASCII_20).get(), NON_ASCII_20);
    EXPECT_EQ(CiString<20>(NON_ASCII_20).get(), NON_ASCII_20);
    EXPECT_EQ(String<20>("Model-0123456789-ABC").get(), "Model-0123456789-ABC");
}

TEST(StringTest, MoreCharactersThanPermittedAreRefused) {
    EXPECT_THROW(String<19>{NON_ASCII_20}, StringConversionException);
    EXPECT_THROW(String<19>{"Model-0123456789-ABC"}, StringConversionException);
    try {
        String<19> s(NON_ASCII_20);
    } catch (const StringConversionException& e) {
        EXPECT_STREQ(e.what(), "String length (20) exceeds permitted length (19)");
    }
}

TEST(StringTest, TruncateKeepsWholeCharacters) {
    EXPECT_EQ(String<7>(NON_ASCII_20, StringTooLarge::Truncate).get(), "ModelÄÖ");
    EXPECT_EQ(String<20>(NON_ASCII_20 + "x", StringTooLarge::Truncate).get(), NON_ASCII_20);
    EXPECT_EQ(String<3>("abcdef", StringTooLarge::Truncate).get(), "abc");
}

} // namespace ocpp
