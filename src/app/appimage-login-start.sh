#!/bin/sh
# put.gd start at login. put.gd writes this file while
# Launch at login is on and rewrites it at every start; edits are replaced.
# X-putgd-Managed=true
# X-putgd-StartupId=__PUTGD_ID__
#
# Updaters that follow the image's .zsync write the new version under the
# .zsync's versioned file name, beside the old image (AppImageLauncher), and may
# remove the old one (appimageupdatetool --remove-old). Gear Lever replaces the
# configured file in place on Update and may rename it to put.gd.appimage on
# Reload metadata (#2337). So start the newest put.gd AppImage in the configured
# image's folder that embeds the same update information. Only the user's own
# files in the user's own folder qualify as newer images.
set -u
configured=__PUTGD_CONFIGURED__
update_information=__PUTGD_UPDATE_INFORMATION__
kind=__PUTGD_KIND__
entry=__PUTGD_ENTRY__
script=__PUTGD_SCRIPT__
startup_id='__PUTGD_ID__'
watch_unit=__PUTGD_WATCH_UNIT__
user_runtime=__PUTGD_USER_RUNTIME__
watch_description="put.gd managed login startup $startup_id"
cleanup_only=false

say() {
    printf 'put.gd login start: %s\n' "$*" >&2
}

# The user manager listens in the login's runtime directory, and systemctl and
# systemd-run look for it only in XDG_RUNTIME_DIR (systemd 259 no longer falls
# back to the session bus). A process given a private XDG_RUNTIME_DIR still
# belongs to that manager, and the unit outlives the process anyway.
manager_runtime() {
    for directory in ${XDG_RUNTIME_DIR:+"$XDG_RUNTIME_DIR"} "$user_runtime"; do
        if [ -S "$directory/systemd/private" ]; then
            printf '%s' "$directory"
            return 0
        fi
    done
    return 1
}

# The user manager owns the watch, independently of the resident. No package
# hook visits home directories, and no extra process polls while the app is off.
manager() {
    runtime=$(manager_runtime) || return 1
    # A watch whose script is gone stops itself instead of holding one of the
    # user's inotify instances until logout (#2173).
    env -u LD_LIBRARY_PATH -u LD_PRELOAD XDG_RUNTIME_DIR="$runtime" systemctl --user "$@"
}

unit_exists() {
    load_state=$(manager show --property=LoadState --value "$1" 2>/dev/null) || return 1
    [ -n "$load_state" ] && [ "$load_state" != not-found ]
}

stop_watch() {
    [ -n "$watch_unit" ] || return 0
    for suffix in "$@"; do
        # Never stop a foreign unit.
        unit_exists "$watch_unit.$suffix" || continue
        description=$(manager show --property=Description --value "$watch_unit.$suffix" 2>/dev/null) || continue
        [ "$description" = "$watch_description" ] || return 1
        manager stop "$watch_unit.$suffix" >/dev/null 2>&1 || return 1
    done
}

# Only an installed package is watched. Someone who updates an AppImage by hand deletes it first and
# downloads the next one later, so its startup files stay until the next login: this script then starts
# the AppImage that is there, or removes them (#2969).
install_watch() {
    [ -n "$watch_unit" ] || return 0
    if [ "$kind" = appimage ]; then
        # An earlier build may have armed one.
        stop_watch path service
        return
    fi
    if unit_exists "$watch_unit.path"; then
        description=$(manager show --property=Description --value "$watch_unit.path" 2>/dev/null) || return 1
        [ "$description" = "$watch_description" ] || return 1
        # One armed by an earlier build is re-armed so it stops itself too (#2173).
        manager is-active --quiet "$watch_unit.path" &&
            manager show --property=ExecStart --value "$watch_unit.service" 2>/dev/null | grep -Fq 'stop "$2" putgd-watch ' && return 0
        stop_watch path service || return 1
    fi
    runtime=$(manager_runtime) || return 1
    # A watch whose script is gone stops itself instead of holding one of the
    # user's inotify instances until logout (#2173).
    env -u LD_LIBRARY_PATH -u LD_PRELOAD XDG_RUNTIME_DIR="$runtime" systemd-run --user --quiet --collect \
        --expand-environment=no --unit="$watch_unit" --description="$watch_description" \
        --path-property="PathChanged=$configured" --property=Type=oneshot \
        --property=SuccessExitStatus=SIGTERM \
        /bin/sh -c 'if [ -f "$1" ]; then exec /bin/sh "$1" --cleanup-if-missing; fi; exec systemctl --user --no-block stop "$2"' \
        putgd-watch "$script" "$watch_unit.path" >/dev/null 2>&1 || return 1
    # PathChanged does not trigger for an installation already removed before
    # the watch was armed. Check once after arming, with the same update grace.
    manager start --no-block "$watch_unit.service" >/dev/null 2>&1
}

cleanup_missing() {
    # Bind both files to this exact installation. A replaced or foreign entry,
    # symlink, or script belongs to its owner, not to this older callback.
    if [ -O "$entry" ] && [ ! -L "$entry" ] && [ -O "$script" ] && [ ! -L "$script" ] &&
        grep -Fxq -- 'X-putgd-Managed=true' "$entry" &&
        grep -Fxq -- "X-putgd-StartupId=$startup_id" "$entry" &&
        grep -Fxq -- '# X-putgd-Managed=true' "$script" &&
        grep -Fxq -- "# X-putgd-StartupId=$startup_id" "$script"; then
        rm -- "$entry" || return 1
        rm -- "$script" || return 1
        stop_watch path || return 1
    fi
}

start_target() {
    target=$1; shift
    [ "$cleanup_only" != true ] || exit 0
    install_watch || say 'cannot arm the user startup-removal monitor'
    exec "$target" "$@"
}

case ${1-} in
    --install-watch) install_watch; exit $? ;;
    --stop-watch) stop_watch path service; exit $? ;;
    --cleanup-if-missing)
        [ "$kind" != appimage ] || exit 0
        cleanup_only=true; shift
        # File replacements during an update must settle before checking.
        sleep 2
        ;;
esac

# A missing installation at login needs the same replacement grace as a watch
# callback. It also keeps this short-lived cleanup alive long enough for GNOME
# to attach its autostart scope before the process exits successfully.
if [ "$cleanup_only" != true ] && [ ! -e "$configured" ]; then
    sleep 2
fi

if [ "$kind" = native ]; then
    if [ -f "$configured" ] && [ -x "$configured" ]; then
        start_target "$configured" "$@"
    fi
    if [ ! -e "$configured" ]; then
        cleanup_missing
        exit $?
    fi
    say "cannot start $configured: it is not executable"
    exit 1
fi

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
# in AppImageLauncher's putgd-VERSION-x86_64_<md5>.AppImage, or in the numbered copy a
# browser saves beside an earlier download: "(1)" after x86_64, with a space or without.
name_version() {
    name=${1##*/}
    case $name in
        putgd-?*-x86_64.AppImage | putgd-?*-x86_64_*.AppImage | \
        putgd-?*-x86_64.appimage | putgd-?*-x86_64_*.appimage) ;;
        putgd-?*-x86_64\ \(*\).AppImage | putgd-?*-x86_64\(*\).AppImage | \
        putgd-?*-x86_64\ \(*\).appimage | putgd-?*-x86_64\(*\).appimage)
            number=${name#*-x86_64}
            number=${number#*\(}
            case ${number%\).*} in
                '' | *[!0-9]*) return 1 ;;
            esac
            ;;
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
# Remove only this installation's managed startup files, keeping configuration.
if [ ! -e "$configured" ]; then
    cleanup_missing
    exit $?
fi
say "cannot start $configured: it is missing or not executable, and no put.gd AppImage with its update information is beside it"
exit 1
