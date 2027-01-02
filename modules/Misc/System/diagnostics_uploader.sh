#!/bin/bash

#
# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest
#

. "${1}"
. "$(dirname "${BASH_SOURCE[0]}")/curl_tls.sh"

echo "$UPLOADING"
protocols=ftp,ftps,http,https
if curl --version | grep -qE '^Protocols:(.* )?sftp( |$)'; then
    protocols+=,sftp
fi
curl_tls --ssl --proto "=$protocols" --proto-default https --connect-timeout "$CONNECTION_TIMEOUT" -T "${4}" -- "${2}"
curl_exit_code=$?
if [[ $curl_exit_code -eq 0 ]]; then
    echo "$UPLOADED"
elif [[ $curl_exit_code -eq 67 ]] || [[ $curl_exit_code -eq 35 ]] || [[ $curl_exit_code -eq 69 ]] ||
    [[ $curl_exit_code -eq 9 ]]; then
    echo "$PERMISSION_DENIED"
elif [[ $curl_exit_code -eq 3 ]] || [[ $curl_exit_code -eq 6 ]] || [[ $curl_exit_code -eq 10 ]] ||
    [[ $curl_exit_code -eq 87 ]]; then
    echo "$BAD_MESSAGE"
elif [[ $curl_exit_code -eq 1 ]]; then
    echo "$NOT_SUPPORTED_OPERATION"
else
    echo "$UPLOAD_FAILURE"
fi
