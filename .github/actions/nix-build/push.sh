#!/usr/bin/env bash
set -euo pipefail

cache=$1
output=$(realpath -e "$RUNNER_TEMP/putgd-nix")
if log=$("$CACHIX_BIN" push "$cache" "$output" 2>&1); then
    printf '%s\n' "$log"
else
    status=$?
    if grep -Eiq '\b(401|403|unauthorized|forbidden)\b|permission to push|access denied|not authori[sz]ed|invalid auth token' <<< "$log"; then
        echo "::error::Cachix rejected the upload. Check that CACHIX_AUTH_TOKEN can write to $cache."
    else
        printf '%s\n' "$log" >&2
    fi
    exit "$status"
fi
