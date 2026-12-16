// SPDX-License-Identifier: Apache-2.0
// Copyright Pionix GmbH and Contributors to EVerest
#pragma once

#include <cstdint>
#include <optional>

#include <iso15118/d20/context.hpp>
#include <iso15118/d20/session.hpp>
#include <iso15118/message/certificate_installation.hpp>
#include <iso15118/message/common_types.hpp>

namespace iso15118::d20 {

template <typename Response, typename ResponseCode> void set_response_code(Response& res, ResponseCode code) {
    res.response_code = code;
}

// [V2G20-1534] SECC time at the microsecond resolution the message header is encoded in.
uint64_t now_in_secc_time();

std::optional<uint32_t> departure_time_offset(const std::optional<uint64_t>& departure_time, uint64_t header_timestamp);

bool validate_and_setup_header(message_20::Header&, const Session&, const decltype(message_20::Header::session_id)&);

void setup_header(message_20::Header&, const Session&);
void setup_header(message_20::Header&, const message_20::datatypes::SessionId&);

// [V2G20-2202]: schema-mandatory content for a locally built response; dhPublicKeyType and
// secp521_EncryptedPrivateKeyType are fixed-length, so the placeholders carry the full size.
void set_certificate_installation_placeholders(message_20::CertificateInstallationResponse&);

void send_sequence_error(const message_20::Type, d20::Context&);
// The response header carries the given SessionID instead of the one of the current session.
void send_sequence_error(const message_20::Type, d20::Context&, const message_20::datatypes::SessionId&);

} // namespace iso15118::d20
