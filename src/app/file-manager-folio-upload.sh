#!/bin/sh
# Upload with put.gd (#1105) and Upload encrypted with put.gd (#2119): Folio
# plugin helper for the AppImage.
# put.gd writes this file and rewrites it at every start; edits are replaced.
# X-putgd-Managed=true
set -u
launcher=__PUTGD_LAUNCHER__
record=__PUTGD_RECORD__
manifest=__PUTGD_MANIFEST__
self=__PUTGD_SELF__

[ ! -x "$launcher" ] || exec "$launcher" "$@"

# If the launcher is gone but the ownership record remains, remove both files
# only when every present copy matches its recorded hash, then prune if empty.
matches_record() {
    [ ! -e "$1" ] && [ ! -L "$1" ] && return 0
    [ -f "$1" ] && [ ! -L "$1" ] && [ -O "$1" ] && grep -Fq -- 'X-putgd-Managed=true' "$1" || return 1
    actual=$(sha256sum <"$1" 2>/dev/null | cut -d ' ' -f 1)
    [ -n "$actual" ] && grep -Fxq -- "hash $actual $1" "$record"
}

if [ -f "$record" ] && [ ! -L "$record" ] && [ -O "$record" ] &&
    grep -Fxq -- '# X-putgd-Managed=true' "$record" &&
    command -v sha256sum >/dev/null 2>&1 &&
    matches_record "$manifest" && matches_record "$self"; then
    rm -f -- "$manifest" "$self"
    folio_dir=${self%/*}
    plugins_dir=${folio_dir%/*}
    folio_root=${plugins_dir%/*}
    [ -d "$folio_root" ] && [ ! -L "$folio_root" ] &&
        [ -d "$plugins_dir" ] && [ ! -L "$plugins_dir" ] &&
        [ -d "$folio_dir" ] && [ ! -L "$folio_dir" ] && [ -O "$folio_dir" ] &&
        rmdir -- "$folio_dir" 2>/dev/null || :
fi
exit 0
