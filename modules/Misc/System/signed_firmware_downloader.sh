#!/bin/bash

#
# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest
#

. "${1}"
. "$(dirname "${BASH_SOURCE[0]}")/curl_tls.sh"

SIGNATURE_VALIDATION_DIR=$(mktemp -d /tmp/signature_validation_XXXXX)
sleep 2
echo "$DOWNLOADING"

sleep 2
protocols=ftp,ftps,http,https
if curl --version | grep -qE '^Protocols:(.* )?sftp( |$)'; then
    protocols+=,sftp
fi
curl_tls --ssl --proto "=$protocols" --proto-default https --connect-timeout "$CONNECTION_TIMEOUT" -o "${3}" -- "${2}"
curl_exit_code=$?
sleep 2
if [[ $curl_exit_code -eq 0 ]]; then
    echo "$DOWNLOADED"
    echo -e "${4}" >"$SIGNATURE_VALIDATION_DIR/firmware_signature.base64"
    echo -e "${5}" >"$SIGNATURE_VALIDATION_DIR/firmware_cert.pem"
    openssl x509 -pubkey -noout -in "$SIGNATURE_VALIDATION_DIR/firmware_cert.pem" >"$SIGNATURE_VALIDATION_DIR/pubkey.pem"
    openssl base64 -d -in "$SIGNATURE_VALIDATION_DIR/firmware_signature.base64" -out "$SIGNATURE_VALIDATION_DIR/firmware_signature.bin"

    verified=false
    for digest in sha256 sha384; do # OCPP does not transmit the hash algorithm of the signature
        if openssl dgst "-$digest" -verify "$SIGNATURE_VALIDATION_DIR/pubkey.pem" -signature "$SIGNATURE_VALIDATION_DIR/firmware_signature.bin" "${3}" &>/dev/null; then
            verified=true
            break
        fi
    done

    if [ "$verified" = true ]; then
        echo "$SIGNATURE_VERIFIED"
    else
        echo "$INVALID_SIGNATURE"
    fi
else
    echo "$DOWNLOAD_FAILED"
fi

rm -rf "$SIGNATURE_VALIDATION_DIR"
