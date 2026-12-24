// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#ifndef OCPP_COMMON_STRING_HPP
#define OCPP_COMMON_STRING_HPP

#include <algorithm>
#include <cstddef>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>

namespace ocpp {

class StringConversionException : public std::runtime_error {
    using std::runtime_error::runtime_error;
};

enum class StringTooLarge {
    Throw,
    Truncate
};

/// \brief Contains a String impementation with a maximum length
template <size_t L> class String {
private:
    std::string data;
    static constexpr size_t length = L;

public:
    /// \brief Creates a string from the given \p data
    explicit String(const std::string& data, StringTooLarge to_large = StringTooLarge::Throw) {
        this->set(data, to_large);
    }

    explicit String(const char* data, StringTooLarge to_large = StringTooLarge::Throw) {
        this->set(data, to_large);
    }

    /// \brief Creates a string
    String() = default;

    /// \brief Provides a std::string representation of the string
    /// \returns a std::string
    std::string get() const {
        return data;
    }

    /// \brief Sets the content of the string to the given \p data
    /// The length is counted in characters (Unicode code points of the UTF-8 \p data), as the maxLength of the
    /// OCPP JSON schemas counts it, not in bytes
    void set(const std::string& data, StringTooLarge to_large = StringTooLarge::Throw) {
        std::string_view view = data;
        const auto characters = character_count(view);
        if (characters > String<L>::length) {
            if (to_large == StringTooLarge::Throw) {
                throw StringConversionException("String length (" + std::to_string(characters) +
                                                ") exceeds permitted length (" + std::to_string(String<L>::length) +
                                                ")");
            }
            // Truncate after the first L characters
            view = view.substr(0, byte_offset_of_character(view, length));
        }

        if (this->is_valid(view)) {
            this->data = view;
        } else {
            throw StringConversionException("String has invalid format");
        }
    }

    /// \brief Returns the number of characters of the UTF-8 string \p view: every byte that is not a UTF-8
    /// continuation byte (10xxxxxx) starts a character
    static std::size_t character_count(std::string_view view) {
        return static_cast<std::size_t>(std::count_if(
            view.begin(), view.end(), [](char c) { return (static_cast<unsigned char>(c) & 0xC0) != 0x80; }));
    }

    /// \brief Returns the byte offset in the UTF-8 string \p view at which character number \p index starts, or
    /// the size of \p view if it has no more than \p index characters
    static std::size_t byte_offset_of_character(std::string_view view, std::size_t index) {
        std::size_t characters = 0;
        for (std::size_t offset = 0; offset < view.size(); ++offset) {
            if ((static_cast<unsigned char>(view[offset]) & 0xC0) != 0x80) {
                if (characters == index) {
                    return offset;
                }
                ++characters;
            }
        }
        return view.size();
    }

    /// \brief Override this to check for a specific format
    bool is_valid(std::string_view data) {
        (void)data; // not needed here
        return true;
    }

    /// \brief Conversion operator to turn a String into std::string
    operator std::string() {
        return this->get();
    }
};

/// \brief Case insensitive compare for a case insensitive (Ci)String
template <size_t L> bool operator==(const String<L>& lhs, const char* rhs) {
    return lhs.get() == rhs;
}

/// \brief Case insensitive compare for a case insensitive (Ci)String
template <size_t L> bool operator==(const String<L>& lhs, const String<L>& rhs) {
    return lhs.get() == rhs.get();
}

/// \brief Case insensitive compare for a case insensitive (Ci)String
template <size_t L> bool operator!=(const String<L>& lhs, const char* rhs) {
    return !(lhs.get() == rhs);
}

/// \brief Case insensitive compare for a case insensitive (Ci)String
template <size_t L> bool operator!=(const String<L>& lhs, const String<L>& rhs) {
    return !(lhs.get() == rhs.get());
}

/// \brief Writes the given string \p str to the given output stream \p os
/// \returns an output stream with the case insensitive string written to
template <size_t L> std::ostream& operator<<(std::ostream& os, const String<L>& str) {
    os << str.get();
    return os;
}

} // namespace ocpp

#endif
