// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include <ctl/load_ctl.hpp>
#include <evse_security/crypto/interface/crypto_types.hpp>

namespace evse_security::ctl {

std::vector<std::uint8_t> encode_der(const TrustList& ctl);
TrustList decode_der(const std::uint8_t* der, std::size_t len);
TrustList decode_der(const std::vector<std::uint8_t>& der);

std::string encode_pem(X509Handle* handle);

} // namespace evse_security::ctl