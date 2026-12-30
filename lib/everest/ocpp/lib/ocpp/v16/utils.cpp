// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest

#include <ocpp/common/utils.hpp>
#include <ocpp/v16/utils.hpp>

#include <algorithm>
#include <cctype>

namespace ocpp::v16::utils {

namespace {
constexpr auto HEX_KEY_PREFIX = "0x";
constexpr std::size_t HEX_KEY_PREFIX_LENGTH = 2;
constexpr std::size_t BINARY_KEY_MIN_BYTES = 16;
constexpr std::size_t BINARY_KEY_MAX_BYTES = 20;
constexpr auto HEX_DIGITS = "0123456789abcdef";
} // namespace

size_t get_message_size(const ocpp::Call<StopTransactionRequest>& call) {
    return json(call).at(CALL_PAYLOAD).dump().length();
}

void drop_transaction_data(size_t max_message_size, ocpp::Call<StopTransactionRequest>& call) {
    auto& transaction_data = call.msg.transactionData.value();
    while (get_message_size(call) > max_message_size && transaction_data.size() > 2) {
        // Drop every second message, keeping the first and last.
        // Iterate backwards so that erase() does not shift the indices
        // of elements we still need to remove.
        int last = static_cast<int>(transaction_data.size()) - 2;
        int start = (last % 2 == 0) ? last - 1 : last;
        for (int i = start; i >= 1; i -= 2) {
            transaction_data.erase(transaction_data.begin() + i);
        }
    }
}

bool is_critical(const std::string& security_event) {
    if (security_event == ocpp::security_events::FIRMWARE_UPDATED) {
        return true;
    }
    if (security_event == ocpp::security_events::SETTINGSYSTEMTIME) {
        return true;
    }
    if (security_event == ocpp::security_events::STARTUP_OF_THE_DEVICE) {
        return true;
    }
    if (security_event == ocpp::security_events::RESET_OR_REBOOT) {
        return true;
    }
    if (security_event == ocpp::security_events::SECURITYLOGWASCLEARED) {
        return true;
    }
    if (security_event == ocpp::security_events::MEMORYEXHAUSTION) {
        return true;
    }
    if (security_event == ocpp::security_events::TAMPERDETECTIONACTIVATED) {
        return true;
    }

    return false;
}

std::string to_csl(const std::vector<std::string>& vec) {
    std::string csl;
    for (const auto& i : vec) {
        csl += i;
        csl += ",";
    }
    if (!csl.empty()) {
        csl.pop_back();
    }
    return csl;
}

std::vector<std::string> from_csl(const std::string& csl) {
    std::vector<std::string> vec;
    auto start = csl.find_first_not_of(',');
    while (start != std::string::npos) {
        auto end = csl.find_first_of(',', start);
        if (end == std::string::npos) {
            vec.push_back(std::move(csl.substr(start)));
            start = std::string::npos;
        } else {
            vec.push_back(std::move(csl.substr(start, end - start)));
            start = csl.find_first_not_of(',', end);
        }
    }
    return vec;
}

std::vector<std::string> split_string(char separator, const std::string& csl) {
    std::vector<std::string> vec;
    std::size_t start{0};
    if (!csl.empty()) {
        while (start != std::string::npos) {
            auto end = csl.find_first_of(separator, start);
            if (end == std::string::npos) {
                vec.push_back(std::move(csl.substr(start)));
                start = std::string::npos;
            } else if (start == end) {
                vec.emplace_back();
                start++;
            } else {
                vec.push_back(std::move(csl.substr(start, end - start)));
                start = end + 1;
            }
        }
    }
    return vec;
}

std::string authorization_key_to_text(const std::string& key) {
    const bool printable = std::all_of(key.begin(), key.end(), [](unsigned char c) { return std::isprint(c) != 0; });
    if (printable or key.size() < BINARY_KEY_MIN_BYTES or key.size() > BINARY_KEY_MAX_BYTES) {
        return key;
    }
    std::string text = HEX_KEY_PREFIX;
    for (const unsigned char c : key) {
        text += HEX_DIGITS[c >> 4];
        text += HEX_DIGITS[c & 0x0F];
    }
    return text;
}

std::string authorization_key_from_text(const std::string& text) {
    const auto digits = text.size() - std::min(text.size(), HEX_KEY_PREFIX_LENGTH);
    if (text.rfind(HEX_KEY_PREFIX, 0) != 0 or digits % 2 != 0 or digits < 2 * BINARY_KEY_MIN_BYTES or
        digits > 2 * BINARY_KEY_MAX_BYTES or
        text.find_first_not_of(HEX_DIGITS, HEX_KEY_PREFIX_LENGTH) != std::string::npos) {
        return text;
    }
    std::string key;
    for (std::size_t i = HEX_KEY_PREFIX_LENGTH; i < text.size(); i += 2) {
        key += static_cast<char>(std::stoi(text.substr(i, 2), nullptr, 16));
    }
    return key;
}

void OrderedUniqueStringList::do_insert(std::string&& s) {
    if (const auto it = list.find(s); it == list.end()) {
        list.insert({std::move(s), count++});
    }
}
std::vector<std::string> OrderedUniqueStringList::get() const {
    std::vector<std::string> result(list.size());
    for (const auto& i : list) {
        result[i.second] = i.first;
    }
    return result;
}

} // namespace ocpp::v16::utils
