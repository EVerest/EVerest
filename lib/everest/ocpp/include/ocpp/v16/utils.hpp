// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#ifndef V16_UTILS_HPP
#define V16_UTILS_HPP

#include <ocpp/common/call_types.hpp>
#include <ocpp/v16/messages/StopTransaction.hpp>
#include <ocpp/v16/ocpp_types.hpp>
#include <ocpp/v16/types.hpp>

#include <cstddef>
#include <map>
#include <string>
#include <vector>

namespace ocpp::v16::utils {

size_t get_message_size(const ocpp::Call<StopTransactionRequest>& call);

/// \brief Drops every second entry from transactionData as long as the message size of the \p call is greater than the
/// \p max_message_size
void drop_transaction_data(size_t max_message_size, ocpp::Call<StopTransactionRequest>& call);

/// \brief Determines if a given \p security_event is critical as defined in the OCPP 1.6 security whitepaper
bool is_critical(const std::string& security_event);

/// \brief split a string into a vector of strings
/// \note will contain empty strings where a separator is repeated
std::vector<std::string> split_string(char separator, const std::string& csl);

/// \brief convert a vector into a comma separated list in a string
std::string to_csl(const std::vector<std::string>& vec);
/// \brief convert a comma separated list in a string to a vector of strings
/// \note will not contain empty strings when a comma is repeated
std::vector<std::string> from_csl(const std::string& csl);

/// \brief Converts an AuthorizationKey to the text it is stored as. A key of 16 to 20 bytes that are not all printable
/// becomes "0x" followed by its hexadecimal digits, because neither the JSON config nor the device model can hold
/// arbitrary bytes. Any other key is stored as it is.
std::string authorization_key_to_text(const std::string& key);
/// \brief Converts the stored text of an AuthorizationKey back to the key, see authorization_key_to_text()
std::string authorization_key_from_text(const std::string& text);

/// \brief List that maintains insertion order and prevents duplicates
class OrderedUniqueStringList {
private:
    using Store = std::map<std::string, std::size_t>;
    std::size_t count{0};
    Store list{};

    void do_insert(std::string&& s);

public:
    /// \brief Add to list assuming not a duplicate
    /// \param s - the string to add
    void insert(const std::string& s) {
        do_insert(std::string{s});
    }
    /// \brief Add to list assuming not a duplicate
    /// \param s - the string to add
    void insert(std::string&& s) {
        do_insert(std::move(s));
    }

    /// \brief Clear the list
    void clear() {
        count = 0;
        list.clear();
    }

    /// \brief obtain an ordered vector of the unique strings
    std::vector<std::string> get() const;

    /// \brief is the list empty
    /// \returns true when empty
    bool empty() const {
        return list.empty();
    }

    /// \brief how many strings are in the list
    /// \returns the size of the list
    auto size() const {
        return list.size();
    }
};

} // namespace ocpp::v16::utils

#endif
