#!/bin/sh
# put.gd file manager launcher (#1105). Every per-user "Upload with put.gd"
# entry of the AppImage runs this file, which starts the current put.gd
# AppImage. put.gd writes it and rewrites it at every start; edits are replaced.
# X-putgd-Managed=true
# X-putgd-IntegrationId=__PUTGD_ID__
set -u
configured=__PUTGD_CONFIGURED__
update_information=__PUTGD_UPDATE_INFORMATION__
script=__PUTGD_SCRIPT__
record=__PUTGD_RECORD__
own_directory=__PUTGD_DIRECTORY__
user_runtime=__PUTGD_USER_RUNTIME__
cgroup=__PUTGD_CGROUP__
integration_id='__PUTGD_ID__'
watch_unit=__PUTGD_WATCH_UNIT__
watch_description="put.gd file manager integration $integration_id"
cleanup_only=false

say() {
    printf 'put.gd file manager launcher: %s\n' "$*" >&2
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

# The user manager owns the removal watch, separately from login startup's: it
# exists while the integration is on, whether or not Launch at login is.
manager() {
    runtime=$(manager_runtime) || return 1
    env -u LD_LIBRARY_PATH -u LD_PRELOAD XDG_RUNTIME_DIR="$runtime" systemctl --user "$@"
}

unit_exists() {
    load_state=$(manager show --property=LoadState --value "$1" 2>/dev/null) || return 1
    [ -n "$load_state" ] && [ "$load_state" != not-found ]
}

# Stop this integration's units: the current one, or one armed for an earlier
# image path (the same unit name, another description). Never a foreign unit.
stop_watch() {
    for suffix in "$@"; do
        unit_exists "$watch_unit.$suffix" || continue
        description=$(manager show --property=Description --value "$watch_unit.$suffix" 2>/dev/null) || continue
        case $description in
            'put.gd file manager integration '*) ;;
            *)
                say "$watch_unit.$suffix belongs to something else: $description"
                return 1
                ;;
        esac
        # Its stderr stays: the resident logs why a watch could not be stopped.
        manager stop "$watch_unit.$suffix" >/dev/null || return 1
    done
}

# Exit status 3: no user manager to arm a watch in. Nothing is wrong then; a
# menu entry used after the image is gone removes the entries itself. Any other
# failure says why on stderr, which the resident logs.
install_watch() {
    runtime=$(manager_runtime) || {
        say "no user service manager is reachable"
        return 3
    }
    if unit_exists "$watch_unit.path"; then
        description=$(manager show --property=Description --value "$watch_unit.path") || {
            say "cannot read $watch_unit.path from the user manager"
            return 1
        }
        # One armed by an earlier build is re-armed so it stops itself too (#2173).
        if [ "$description" = "$watch_description" ] && manager is-active --quiet "$watch_unit.path" &&
            manager show --property=ExecStart --value "$watch_unit.service" 2>/dev/null | grep -Fq 'stop "$2" putgd-watch '; then
            return 0
        fi
        stop_watch path service || {
            say "cannot replace $watch_unit, described as: $description"
            return 1
        }
    fi
    # Updates write the next image beside this one and may remove the old one.
    # A watch whose launcher is gone (its data folder was deleted) can clean
    # nothing up, so it stops itself: left armed, each one keeps an inotify
    # instance of the user's 128 until logout, and enough of them make every
    # later watch fail (#2173).
    failure=$(env -u LD_LIBRARY_PATH -u LD_PRELOAD XDG_RUNTIME_DIR="$runtime" systemd-run --user --quiet --collect \
        --expand-environment=no --unit="$watch_unit" --description="$watch_description" \
        --path-property="PathChanged=${configured%/*}" --property=Type=oneshot \
        --property=SuccessExitStatus=SIGTERM \
        /bin/sh -c 'if [ -f "$1" ]; then exec /bin/sh "$1" --cleanup-if-missing; fi; exec systemctl --user --no-block stop "$2"' putgd-watch "$script" "$watch_unit.path" 2>&1 >/dev/null) || {
        # A watch that cannot arm fails its job silently and --collect unloads it,
        # so only the user manager's journal can name the cause.
        say "systemd-run: ${failure:-the watch did not start and gave no reason; the user manager's journal may say why, for example no inotify instances left}"
        return 1
    }
    # PathChanged does not report an image removed before the watch was armed.
    failure=$(manager start --no-block "$watch_unit.service" 2>&1 >/dev/null) || {
        say "systemctl start: $failure"
        return 1
    }
}

# A private regular file of ours, not a symbolic link.
ours() {
    [ -f "$1" ] && [ ! -L "$1" ] && [ -O "$1" ]
}

remove_owned() {
    case $1 in
        # The launcher's own folder holds only put.gd's files.
        "$own_directory"/*) ours "$1" && rm -f -- "$1" ;;
    esac
    return 0
}

prune_folio_dir() {
    # An empty per-user Folio plugin folder shadows /usr/share/folio/plugins/putgd.
    # Reject symlinked folio, plugins or putgd ancestors just as the C++ helper does.
    case $1 in
        */folio/plugins/putgd/*)
            folio_dir=${1%/*}
            plugins_dir=${folio_dir%/*}
            folio_root=${plugins_dir%/*}
            [ -d "$folio_root" ] && [ ! -L "$folio_root" ] &&
                [ -d "$plugins_dir" ] && [ ! -L "$plugins_dir" ] &&
                [ -d "$folio_dir" ] && [ ! -L "$folio_dir" ] && [ -O "$folio_dir" ] &&
                rmdir -- "$folio_dir" 2>/dev/null || :
            ;;
    esac
    return 0
}

# A menu entry elsewhere goes only while it still has the bytes put.gd wrote, which
# the record keeps as "hash <sha256> <path>" (#2132). An edited entry, one another
# install took over, or one without a recorded hash stays where it is.
remove_exact() {
    if [ ! -e "$2" ] && [ ! -L "$2" ]; then
        prune_folio_dir "$2"
        return 0
    fi
    ours "$2" && grep -Fq -- 'X-putgd-Managed=true' "$2" || return 0
    command -v sha256sum >/dev/null 2>&1 || return 0
    if [ "$(sha256sum <"$2" 2>/dev/null | cut -d ' ' -f 1)" = "$1" ]; then
        rm -f -- "$2"
        prune_folio_dir "$2"
    fi
    return 0
}

# Remove one of put.gd's COSMIC context actions: exactly a line put.gd wrote,
# found exactly once. COSMIC Files never rewrites the list itself; after a
# hand edit the line may differ, and the entry is left (its command then fails
# harmlessly).
remove_cosmic_line() {
    ours "$1" || return 0
    [ "$(grep -Fxc -- "$2" "$1" 2>/dev/null)" = 1 ] || return 0
    mode=$(stat -c '%a' -- "$1" 2>/dev/null) || return 0
    staged=$(mktemp -- "$1.putgd-XXXXXX") || return 0
    # The backup keeps the list as it was before this cleanup's first removal.
    if { [ "$cosmic_backed_up" = true ] || cp -- "$1" "$1.putgd-backup"; } && grep -Fxv -- "$2" "$1" >"$staged" &&
        chmod -- "$mode" "$staged" && mv -f -- "$staged" "$1"; then
        cosmic_backed_up=true
        return 0
    fi
    rm -f -- "$staged"
}

# The putgd and putgd-cli commands in ~/.local/bin (CommandLineTools), only while they
# are exactly what put.gd wrote for this image. An edited or foreign file stays.
remove_commands() {
    commands=${own_directory%/*}/cli-path/appimage.owned
    ours "$commands" && grep -Fxq -- '# X-putgd-Managed=true' "$commands" || return 0
    image=$(sed -n 's/^image //p' -- "$commands")
    # That record has links resolved, such as /var/home for /home.
    [ "$image" = "$configured" ] ||
        [ "$image" = "$(cd -P -- "${configured%/*}" && pwd -P)/${configured##*/}" ] || return 0
    target="target='$(printf '%s' "$image" | sed "s/'/'\\\\''/g")'"
    while IFS= read -r line; do
        case $line in
            'shim '*' '*' '*)
                line=${line#shim * }
                if ours "${line#* }" && grep -Fxq -- "$target" "${line#* }"; then
                    remove_exact "${line%% *}" "${line#* }"
                fi
                ;;
        esac
    done <"$commands"
    rm -f -- "$commands"
    rmdir -- "${commands%/*}" 2>/dev/null || :
}

# What else put.gd made for this image (#2939): its commands, AppRun's copy of the
# icon and put.gd's own notes. If the image's folder is gone too, it may be on a drive
# that isn't mounted now, so all of these stay.
remove_leftovers() {
    [ -d "${configured%/*}" ] || return 0
    remove_commands
    case ${XDG_CACHE_HOME:-} in
        /*) icon=$XDG_CACHE_HOME/putgd/putgd.svg ;;
        *) icon=${HOME:+$HOME/.cache/putgd/putgd.svg} ;;
    esac
    case $icon in
        /*) ! ours "$icon" || ! cmp -s -- "$own_directory/putgd.svg" "$icon" || rm -f -- "$icon" ;;
    esac
    remove_owned "$own_directory/appimage.stamp"
    # put.gd writes these two again at its next start. An installed package's menu
    # entries read them too, so they stay once one has run here.
    [ -e "$own_directory/system.stamp" ] || {
        remove_owned "$own_directory/encrypted-entry-hidden"
        remove_owned "$own_directory/upload-images-only"
    }
}

# Remove only what this integration's record says it owns, keeping settings.
cleanup_missing() {
    ours "$record" && grep -Fxq -- '# X-putgd-Managed=true' "$record" &&
        grep -Fxq -- "# X-putgd-IntegrationId=$integration_id" "$record" || return 0
    # Before the icon goes that the copy is compared with.
    remove_leftovers
    cosmic=
    cosmic_backed_up=false
    # The record lists the COSMIC file before its lines, one per entry (#2119).
    while IFS= read -r line; do
        case $line in
            'file '*) remove_owned "${line#file }" ;;
            'hash '*)
                line=${line#hash }
                remove_exact "${line%% *}" "${line#* }"
                ;;
            'cosmic '*) cosmic=${line#cosmic } ;;
            'cosmic-line '*) [ -z "$cosmic" ] || remove_cosmic_line "$cosmic" "${line#cosmic-line }" ;;
        esac
    done <"$record"
    rm -f -- "$record"
    rmdir -- "$own_directory" 2>/dev/null || :
    stop_watch path
}

start_target() {
    target=$1; shift
    [ "$cleanup_only" != true ] || exit 0
    # The client's notifications show this stable icon copy: the image's own
    # icon is inside a mount that goes away with each launch.
    [ ! -f "$own_directory/putgd.svg" ] || export PUTGD_UPLOAD_ICON="$own_directory/putgd.svg"
    exec "$target" "$@"
}

# A file manager started by D-Bus activation runs in its own transient
# .service cgroup, which systemd kills, with this client and the AppImage's
# FUSE server, when the file manager exits. Only the leaf unit counts: every
# user process sits below user@UID.service.
in_service() {
    command -v systemd-run >/dev/null 2>&1 || return 1
    leaf=$(sed -n 's/^0::\(.*\)$/\1/p' -- "$cgroup" 2>/dev/null) || return 1
    [ -n "$leaf" ] || leaf=$(sed -n 's/^[0-9]*:name=systemd:\(.*\)$/\1/p' -- "$cgroup" 2>/dev/null) || return 1
    leaf=${leaf%/}
    case ${leaf##*/} in
        *.service) return 0 ;;
    esac
    return 1
}

case ${1-} in
    --install-watch) install_watch; exit $? ;;
    --stop-watch)
        # No manager means nothing is armed.
        manager_runtime >/dev/null || exit 0
        stop_watch path service
        exit $?
        ;;
    --cleanup-if-missing)
        cleanup_only=true; shift
        # File replacements during an update must settle before checking.
        sleep 2
        ;;
    --putgd-scoped)
        # Started in its own scope: tell the waiting launcher, which otherwise
        # runs the upload itself. Without that signal this copy must not run.
        shift
        { printf s >&3; } 2>/dev/null || exit 0
        exec 3>&-
        ;;
    *)
        # Leave the file manager's cgroup on the host, before the image mounts.
        # --expand-environment=no keeps a selected ${USER}.txt as it is. If
        # systemd-run cannot start the scope, run here instead.
        if in_service; then
            exec 4>&1
            signal=$( { systemd-run --user --scope --quiet --expand-environment=no -- \
                /bin/sh "$script" --putgd-scoped "$@" 3>&1 >&4 4>&-; printf '%s' "$?"; } )
            exec 4>&-
            case $signal in
                s*) exit "${signal#s}" ;;
            esac
        fi
        ;;
esac

if [ "$cleanup_only" != true ] && [ ! -e "$configured" ]; then
    sleep 2
fi

# __PUTGD_DISCOVERY__

if [ ! -e "$configured" ]; then
    cleanup_missing
    [ "$cleanup_only" = true ] || say "$configured is missing, and no put.gd AppImage with its update information is beside it"
    [ "$cleanup_only" = true ]
    exit $?
fi
say "cannot start $configured: it is not executable"
exit 1
