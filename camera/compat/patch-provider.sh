#!/bin/bash
set -euo pipefail

cd "$(dirname "$(realpath "$0")")/../../../../.."

NAME=vendor.somc.hardware.camera.provider@1.0-service
SRC="vendor/sony/sm8350-common/proprietary/vendor/bin/hw/$NAME"
DST=vendor/sony/pdx217/camera/compat

TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

SYMBOL=$(nm -D --undefined-only "$SRC" |
    awk '/ICameraProvider17registerAsService/ {print $NF}')

test -n "$SYMBOL"

mkdir -p "$DST"

cp "$SRC" "$TMP/provider"

printf '%s %s\n' \
    "$SYMBOL" pdx217_register_provider > "$TMP/symbols"

patchelf --rename-dynamic-symbols "$TMP/symbols" "$TMP/provider"
patchelf --add-needed libpdx217_camera_compat.so "$TMP/provider"

nm -D --undefined-only "$TMP/provider" |
    grep -w pdx217_register_provider

patchelf --print-needed "$TMP/provider" |
    grep -Fx libpdx217_camera_compat.so

install -m 0755 "$TMP/provider" "$DST/provider-pdx217"

echo "PASS: PDX217 camera provider generated"
