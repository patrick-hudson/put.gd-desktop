#!/bin/sh
# Upload with put.gd (#1105) and Upload encrypted with put.gd (#2119): Folio
# plugin helper for the AppImage.
# put.gd writes this file and rewrites it at every start; edits are replaced.
# X-putgd-Managed=true
set -u
launcher=__PUTGD_LAUNCHER__
self=__PUTGD_SELF__

# Removing put.gd leaves this per-user helper behind. Then it removes itself
# and does nothing, instead of running a missing launcher.
if [ ! -x "$launcher" ]; then
    if [ -f "$self" ] && [ ! -L "$self" ] && [ -O "$self" ] && grep -Fxq -- '# X-putgd-Managed=true' "$self"; then
        rm -f -- "$self"
        rmdir -- "${self%/*}" 2>/dev/null || :
    fi
    exit 0
fi

exec "$launcher" "$@"
