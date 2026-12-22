# The user's private group: named after the user, with no other members. With
# umask 002 (the desktop default on Debian 13, Kubuntu 26.04 and Mint 22.3) the
# user's files are group-writable.
own_group=
user=$(id -un 2>/dev/null) && group=$(id -g 2>/dev/null) && group_entry=$(getent group "$group" 2>/dev/null) &&
    case $group_entry in
        "$user":*:"$group": | "$user":*:"$group":"$user") own_group=$group ;;
    esac

# Owned by the user and writable by nobody else.
private() {
    [ -O "$1" ] || return 1
    set -- $(stat -L -c '%a %g' -- "$1" 2>/dev/null)
    [ $# -eq 2 ] || return 1
    case $1 in
        *[2367]) return 1 ;;
        *[2367]?) [ "$2" = "$own_group" ] || return 1 ;;
    esac
}

# A private executable regular file, not a symbolic link, with the AppImage
# type 2 magic at offset 8.
appimage() {
    [ -f "$1" ] && [ ! -L "$1" ] && [ -x "$1" ] && private "$1" || return 1
    [ "$(head -c 11 -- "$1" 2>/dev/null | tail -c 3 | od -An -tx1 | tr -d ' \n')" = 414902 ]
}

bounded() {
    if command -v timeout >/dev/null 2>&1; then
        timeout 20 "$@"
    else
        "$@"
    fi
}

valid_version() {
    case $1 in
        [0-9]*) ;;
        *) return 1 ;;
    esac
    case $1 in
        *[!0-9A-Za-z.+-]*) return 1 ;;
    esac
}

# The version in putgd-VERSION-x86_64.AppImage, as the .zsync names the image,
# or in AppImageLauncher's putgd-VERSION-x86_64_<md5>.AppImage.
name_version() {
    name=${1##*/}
    case $name in
        putgd-?*-x86_64.AppImage | putgd-?*-x86_64_*.AppImage | \
        putgd-?*-x86_64.appimage | putgd-?*-x86_64_*.appimage) ;;
        *) return 1 ;;
    esac
    version=${name#putgd-}
    version=${version%%-x86_64*}
    valid_version "$version" || return 1
    printf '%s\n' "$version"
}

image_version() {
    version=$(bounded "$1" --version 2>/dev/null | sed -n '1s/^putgd //p')
    valid_version "$version" || return 1
    printf '%s\n' "$version"
}

# Prereleases order before their release: 26.1101.960-nightly < 26.1101.960 (sort -V, ~).
sortable() {
    case $1 in
        *-*) printf '%s~%s\n' "${1%%-*}" "${1#*-}" ;;
        *) printf '%s\n' "$1" ;;
    esac
}

# Is version $1 newer than version $2?
newer() {
    [ "$1" != "$2" ] && [ "$(printf '%s\n%s\n' "$1" "$2" | sort -V | tail -n 1)" = "$1" ]
}

if [ "$cleanup_only" = true ] && [ -f "$configured" ] && [ -x "$configured" ]; then
    exit 0
fi

best=
best_version=
directory=${configured%/*}
if [ -n "$update_information" ] && [ -d "$directory" ] && private "$directory"; then
    for candidate in "$directory"/putgd-*.AppImage "$directory"/putgd-*.appimage; do
        [ "$candidate" != "$configured" ] || continue
        fallback_version=$(name_version "$candidate") || continue
        appimage "$candidate" || continue
        [ "$(bounded "$candidate" --appimage-updateinformation 2>/dev/null)" = "$update_information" ] || continue
        [ "$cleanup_only" != true ] || exit 0
        # An in-place update (#293) keeps the older file name, so ask the verified
        # image for its actual version and fall back to its file name.
        version=$(image_version "$candidate") || version=$fallback_version
        version=$(sortable "$version")
        if [ -z "$best" ] || [ -z "$best_version" ] || newer "$version" "$best_version"; then
            best=$candidate
            best_version=$version
        fi
    done
    # Gear Lever installs put.gd under put.gd.appimage (or put.gd_<ver>/<n>.appimage,
    # put.gd.appimage_<n>.appimage) and trashes the previous name on Reload metadata (#2337).
    # Only strict put.gd filenames are probed; third-party AppImages and dotfiles are never run.
    for candidate in "$directory"/put.gd.appimage "$directory"/put.gd.AppImage \
        "$directory"/put.gd[._-]?*.appimage "$directory"/put.gd[._-]?*.AppImage \
        "$directory"/putgd.appimage "$directory"/putgd.AppImage; do
        [ "$candidate" != "$configured" ] || continue
        appimage "$candidate" || continue
        [ "$(bounded "$candidate" --appimage-updateinformation 2>/dev/null)" = "$update_information" ] || continue
        [ "$cleanup_only" != true ] || exit 0
        version=$(image_version "$candidate") || version=
        if [ -n "$version" ]; then
            version=$(sortable "$version")
            if [ -z "$best" ] || [ -z "$best_version" ] || newer "$version" "$best_version"; then
                best=$candidate
                best_version=$version
            fi
        elif [ -z "$best" ]; then
            best=$candidate
            best_version=
        fi
    done
fi
# The configured image is the one put.gd last ran from; like the autostart entry
# before #307, it only has to be an executable file.
if [ -f "$configured" ] && [ -x "$configured" ]; then
    [ -n "$best" ] && [ -n "$best_version" ] || start_target "$configured" "$@"
    # Ask the image which version it is. put.gd's own update (#293) and Gear
    # Lever replace the file in place, so its name can be older than what it
    # holds, or carry no version; the name is only the fallback.
    version=$(image_version "$configured") || version=$(name_version "$configured") || version=
    if [ -z "$version" ] || ! newer "$best_version" "$(sortable "$version")"; then
        start_target "$configured" "$@"
    fi
    [ "$cleanup_only" = true ] || say "starting $best, which is newer than $configured"
    start_target "$best" "$@"
fi
if [ -n "$best" ]; then
    [ "$cleanup_only" = true ] || say "$configured is missing; starting $best"
    start_target "$best" "$@"
fi
