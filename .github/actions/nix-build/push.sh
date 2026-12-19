#!/usr/bin/env bash
set -euo pipefail

cache=$1
output=$(realpath -e "$RUNNER_TEMP/putgd-nix")
if log=$("$CACHIX_BIN" push "$cache" "$output" 2>&1); then
    printf '%s\n' "$log"
else
    status=$?
    printf '%s\n' "$log" >&2
    if grep -Eiq '\b(http(/[0-9.]+)?|status([[:space:]]*code)?)[[:space:]:=]+(401|403)\b|\bpermissions? to push\b' <<< "$log"; then
        echo "::error::Cachix rejected the upload. Check that CACHIX_AUTH_TOKEN can write to $cache."
    fi
    exit "$status"
fi
