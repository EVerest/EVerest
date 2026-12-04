#!/bin/sh
# Download the normative ISO 15118-202 ASN.1 schemas (not included in EVerest) and verify them.
# ISO licence: electronic inserts may only be used in their original format; they are used unmodified.
set -eu
cd "$(dirname "$0")"
base=https://standards.iso.org/iso/pas/15118/-202/ed-1/en
for f in ESDPExtensions.asn ENPExtensions.asn; do
    [ -f "$f" ] || curl -sSf -o "$f" "$base/$f"
done
sha256sum -c SHA256SUMS
