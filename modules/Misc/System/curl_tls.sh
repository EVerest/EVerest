#!/bin/bash

#
# SPDX-License-Identifier: Apache-2.0
# Copyright Pionix GmbH and Contributors to EVerest
#

# Prefer P-384 for the TLS key exchange of curl, see OCA-SecAdv-2026-001. Weaker curves stay available. The names and
# the option are only understood by curl with OpenSSL.
tls_curves=()
curl_version=$(curl --version)
if [[ $curl_version =~ OpenSSL/([0-9]+)\.([0-9]+) ]] && curl --help all 2>/dev/null | grep -q -- '--curves'; then
    curves=P-384:P-521:X448:X25519:P-256
    if ((BASH_REMATCH[1] > 3 || (BASH_REMATCH[1] == 3 && BASH_REMATCH[2] >= 5))); then
        curves=X25519MLKEM768:SecP384r1MLKEM1024:$curves
    fi
    tls_curves=(--curves "$curves")
fi

# Runs curl with the given arguments and returns its exit code. If the transfer used curves weaker than P-384, prints a
# line that starts with WeakCurves: and lists them. Needs the verbose output of curl 8.5 or newer.
curl_tls() {
    curl --silent --show-error --verbose "${tls_curves[@]}" "$@" 2>&1 >/dev/null | awk '
        function add(use, curve) {
            if (curve !~ /^(prime256v1|secp256r1|secp256k1|secp224r1|brainpoolP(224|256|320)[rt]1|[Xx]25519|ED25519)$/) {
                return
            }
            if (!seen[use, curve]++) {
                found = found (found == "" ? "" : "; ") use ": " curve
            }
        }
        /^curl: / { print > "/dev/stderr" }
        /^\* SSL connection using / { split($0, parts, " / "); add("key exchange", parts[3]) }
        /^\* +Certificate level / {
            if (match($0, /Public key type [^ ]+/)) {
                curve = substr($0, RSTART + 16, RLENGTH - 16)
                sub(/^EC\//, "", curve)
                add("certificate chain", curve)
            }
        }
        END { if (found != "") print "WeakCurves:" found }'
    return "${PIPESTATUS[0]}"
}
