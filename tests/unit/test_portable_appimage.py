#!/usr/bin/env python3
"""AppRun lifecycle tests with synthetic executables; not desktop acceptance."""
import os
import importlib.util
import json
import sys
import re
from pathlib import Path
import shutil
import signal
import subprocess
import tempfile
import time
import unittest
from unittest.mock import patch

ROOT = Path(__file__).resolve().parents[2]
APP_RUN = ROOT / "packaging/appimage/AppRun"
sys.path.insert(0, str(ROOT / "tools/releases"))
sys.path.insert(0, str(ROOT / "tools/strings"))
import generate  # noqa: E402  (the catalog's generator, as the build runs it)
spec = importlib.util.spec_from_file_location("portable_appimage", ROOT / "tools/releases/portable_appimage.py")
portable = importlib.util.module_from_spec(spec)
spec.loader.exec_module(portable)


class AppRunTest(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory(prefix="pgair-")
        self.addCleanup(self.directory.cleanup)
        self.root = Path(self.directory.name)
        self.app = self.root / "mount with spaces"
        (self.app / "usr/bin").mkdir(parents=True)
        (self.root / "bin").mkdir()
        self.data = self.root / "data"
        self.receipt = self.root / "receipt"
        self.host_data = self.root / "host-data"
        self.env = dict(os.environ, APPDIR=str(self.app), XDG_DATA_HOME=str(self.data),
                        XDG_DATA_DIRS=str(self.host_data), XDG_CACHE_HOME=str(self.root / "cache"),
                        XDG_CURRENT_DESKTOP="KDE", PATH=str(self.root / "bin") + ":" + os.environ["PATH"],
                        PG_TEST_RECEIPT=str(self.receipt))
        for name in ("DISPLAY", "WAYLAND_DISPLAY", "XDG_SESSION_TYPE", "APPIMAGE"):
            self.env.pop(name, None)
        self.write(self.root / "bin/kbuildsycoca6", "#!/bin/sh\nexit 0\n")
        # AppRun's English, where the image carries it.
        strings = self.app / "usr/share/putgd/strings/strings.sh"
        strings.parent.mkdir(parents=True)
        strings.write_text(generate.sh_module(generate.load(ROOT / "src/strings/en")))

    def write(self, path, data):
        path.write_text(data)
        path.chmod(0o755)

    def mount_windowed_helpers(self):
        """The image's windowed helpers and the icon AppRun names; synthetic files."""
        for name in ("putgd-ui", "putgd-record"):
            self.write(self.app / "usr/bin" / name, "#!/bin/sh\nexit 0\n")
        icon = self.app / portable.WINDOW_ICON
        icon.parent.mkdir(parents=True)
        icon.write_text("<svg/>\n")
        return icon

    @staticmethod
    def identity(pid):
        fields = Path("/proc/%d/stat" % pid).read_text().rsplit(") ", 1)[1].split()
        return "%d %s" % (pid, fields[19])

    def entries(self):
        applications = self.data / "applications"
        return sorted(path.name for path in applications.iterdir()) if applications.exists() else []

    def test_kde_registers_current_mount_and_cleans_only_owned_entry(self):
        applications = self.data / "applications"
        applications.mkdir(parents=True)
        existing = applications / "putgd.desktop"
        existing.write_text("user entry\n")
        self.write(self.app / "usr/bin/putgd-launcher", """#!/bin/sh
for entry in "$XDG_DATA_HOME"/applications/putgd-appimage-*.desktop; do
    cat "$entry" > "$PG_TEST_RECEIPT"
    stat -c '%a' "$entry" >> "$PG_TEST_RECEIPT"
done
printf '%s\n' "$@" >> "$PG_TEST_RECEIPT"
exit 7
""")
        completed = subprocess.run([str(APP_RUN), "--background", "argument with spaces"], env=self.env)
        self.assertEqual(completed.returncode, 7)
        receipt = self.receipt.read_text()
        self.assertIn('Exec="' + str(self.app / "usr/bin/putgd") + '"', receipt)
        self.assertIn("X-KDE-DBUS-Restricted-Interfaces=org.kde.KWin.ScreenShot2", receipt)
        self.assertIn("600\n--background\nargument with spaces\n", receipt)
        self.assertEqual(existing.read_text(), "user entry\n")
        self.assertEqual(list(applications.glob("putgd-appimage-*.desktop")), [])


    def test_kde_wayland_refreshes_only_when_kwin_misses_the_mounted_recorder(self):
        self.mount_windowed_helpers()
        self.env.update(WAYLAND_DISPLAY="wayland-0", LD_LIBRARY_PATH="/host/lib",
                        QT_PLUGIN_PATH="/host/plugins")
        self.write(self.root / "bin/kbuildsycoca6", """#!/bin/sh
set -eu
[ "$LD_LIBRARY_PATH:$QT_PLUGIN_PATH" = /host/lib:/host/plugins ]
[ "$1" = --noincremental ]
set -- "$XDG_DATA_HOME"/applications/putgd-record-appimage-*.desktop
if [ -f "$1" ]; then
    echo refresh
    grep -Fx "Exec=\\"$APPDIR/usr/bin/putgd-record\\"" "$1" >/dev/null
    grep -Fx 'X-KDE-Wayland-Interfaces=zkde_screencast_unstable_v1,org_kde_kwin_fake_input' "$1" >/dev/null
else
    echo cleanup
fi >> "$PG_TEST_RECEIPT"
""")
        self.write(self.app / "usr/bin/putgd-record", """#!/bin/sh
echo "$@" >> "$PG_TEST_RECEIPT"
exit "$PROBE_STATUS"
""")
        self.write(self.app / "usr/bin/putgd-launcher", """#!/bin/sh
echo launch >> "$PG_TEST_RECEIPT"
""")
        for status, session, inherited, checks in (
            (0, "wayland", "", ["--check-kwin-registration"]),
            (75, "wayland", "", ["--check-kwin-registration", "refresh"]),
            (1, "wayland", "", ["--check-kwin-registration"]),
            (75, "x11", "", []),
            (75, "wayland", "5", []),
        ):
            with self.subTest(status=status, session=session, inherited=inherited):
                self.receipt.write_text("")
                env = dict(self.env, PROBE_STATUS=str(status), XDG_SESSION_TYPE=session,
                           WAYLAND_SOCKET=inherited)
                subprocess.run([str(APP_RUN)], env=env, check=True, timeout=10)
                self.assertEqual(self.receipt.read_text().splitlines(),
                                 ["refresh", *checks, "launch", "cleanup"])
                self.assertEqual(self.entries(), [])

    def test_termination_stops_exact_child_and_cleans_permission(self):
        self.mount_windowed_helpers()
        self.env.update(WAYLAND_DISPLAY="wayland-0")
        self.write(self.app / "usr/bin/putgd-launcher", """#!/bin/sh
trap 'exit 0' TERM
printf '%s\n' "$$" > "$PG_TEST_RECEIPT"
while :; do sleep 0.05; done
""")
        process = subprocess.Popen([str(APP_RUN)], env=self.env)
        try:
            deadline = time.monotonic() + 5
            while not self.receipt.exists() and time.monotonic() < deadline:
                time.sleep(0.02)
            self.assertTrue(self.receipt.exists())
            child = int(self.receipt.read_text())
            process.send_signal(signal.SIGTERM)
            self.assertEqual(process.wait(timeout=5), 143)
            with self.assertRaises(ProcessLookupError):
                os.kill(child, 0)
            self.assertEqual(self.entries(), [])
        finally:
            if process.poll() is None:
                process.kill()
                process.wait()

    def plasma_without_kbuildsycoca6(self, *tools):
        """A PATH holding only what AppRun itself needs, plus the given fake host tools."""
        bin_dir = self.root / "host-bin"
        bin_dir.mkdir()
        for name in ("awk", "cat", "dirname", "fold", "mkdir", "mktemp", "rm", "sed"):
            (bin_dir / name).symlink_to(shutil.which(name))
        for name, script in tools:
            self.write(bin_dir / name, script)
        self.env.update(PATH=str(bin_dir), LD_LIBRARY_PATH="/ambient/libraries", QT_PLUGIN_PATH="/ambient/plugins",
                        WAYLAND_DISPLAY="wayland-0")
        self.write(self.app / "usr/bin/putgd-launcher", "#!/bin/sh\n: > \"$PG_TEST_RECEIPT\"\n")

    RECORD_TOOL = "#!/bin/sh\nprintf '%s\\n' \"$LD_LIBRARY_PATH\" \"$QT_PLUGIN_PATH\" \"$@\" >> \"$PG_HOST_RECEIPT\"\nexit {}\n"


    def test_window_icon_keeps_its_path_when_the_mount_moves(self):
        # GNOME Shell can keep the icon path of an earlier start, and that start's mount is gone (#2909).
        self.mount_windowed_helpers()
        self.env.update(XDG_CURRENT_DESKTOP="GNOME", WAYLAND_DISPLAY="wayland-0")
        self.write(self.app / "usr/bin/putgd-launcher",
                   "#!/bin/sh\nsed -n 's/^Icon=//p' \"$XDG_DATA_HOME\"/applications/putgd-ui.desktop > \"$PG_TEST_RECEIPT\"\n")

        def start(mount, picture):
            self.app = self.app.rename(self.root / mount)
            (self.app / portable.WINDOW_ICON).write_text(picture)
            done = subprocess.run([str(APP_RUN)], env=dict(self.env, APPDIR=str(self.app)), check=True, timeout=10,
                                  capture_output=True, text=True)
            self.assertEqual(done.stderr, "")
            return Path(self.receipt.read_text().rstrip("\n"))

        first = start("mount 1", "<svg/>\n")
        self.assertEqual(start("mount 2", "<svg>new</svg>\n"), first)
        self.assertEqual(first.read_text(), "<svg>new</svg>\n")
        self.assertEqual([path.name for path in first.parent.iterdir()], [first.name])
        # Without a place to keep it, the mounted file still gives this start its icon, and put.gd starts.
        first.unlink()
        first.mkdir()
        self.assertEqual(start("mount 3", "<svg/>\n"), self.app / portable.WINDOW_ICON)
        self.assertEqual(list(first.iterdir()), [])
        self.env["XDG_CACHE_HOME"] = str(self.receipt)
        self.assertEqual(start("mount 4", "<svg/>\n"), self.app / portable.WINDOW_ICON)
        self.env["XDG_CACHE_HOME"] = "relative"
        self.env.pop("HOME", None)
        self.assertEqual(start("mount 5", "<svg/>\n"), self.app / portable.WINDOW_ICON)

    def test_wayland_keeps_host_and_foreign_entries_and_skips_supervisor(self):
        self.mount_windowed_helpers()
        self.env.update(XDG_CURRENT_DESKTOP="GNOME", WAYLAND_DISPLAY="wayland-0")
        (self.host_data / "applications").mkdir(parents=True)
        (self.host_data / "applications/putgd-ui.desktop").write_text("distro entry\n")
        applications = self.data / "applications"
        applications.mkdir(parents=True)
        foreign = applications / "putgd-record.desktop"
        foreign.write_text("[Desktop Entry]\nName=user entry\n")
        self.write(self.app / "usr/bin/putgd-launcher", "#!/bin/sh\nprintf '%s\\n' \"$$\" > \"$PG_TEST_RECEIPT\"\n")
        process = subprocess.Popen([str(APP_RUN)], env=self.env)
        self.assertEqual(process.wait(timeout=10), 0)
        # Nothing to remove: AppRun executes the launcher in place.
        self.assertEqual(int(self.receipt.read_text()), process.pid)
        self.assertEqual(self.entries(), ["putgd-record.desktop"])
        self.assertEqual(foreign.read_text(), "[Desktop Entry]\nName=user entry\n")
        self.assertEqual((self.host_data / "applications/putgd-ui.desktop").read_text(), "distro entry\n")

    def test_handover_refreshes_appimage_owned_icon_entries_on_usr1(self):
        self.mount_windowed_helpers()
        self.env.update(XDG_CURRENT_DESKTOP="GNOME", WAYLAND_DISPLAY="wayland-0",
                        APPIMAGE=str(self.root / "putgd-new.AppImage"))
        applications = self.data / "applications"
        applications.mkdir(parents=True)
        # Simulate another running AppImage owning the icon entries when the new one starts.
        holder = subprocess.Popen(["/bin/sleep", "30"])
        self.addCleanup(lambda: (holder.kill(), holder.wait()) if holder.poll() is None else None)
        holder_stat = Path(f"/proc/{holder.pid}/stat").read_text()
        holder_start = holder_stat.rsplit(") ", 1)[1].split()[19]
        old_owner = f"{holder.pid} {holder_start}"
        for name in ("putgd-ui.desktop", "putgd-record.desktop"):
            (applications / name).write_text(
                f"[Desktop Entry]\nType=Application\nExec=\"/old.AppImage\"\nX-PutGD-AppImage-Owner={old_owner}\n"
            )
        ready_flag = self.root / "ready"
        proceed_flag = self.root / "proceed"
        quit_flag = self.root / "quit"
        self.write(self.app / "usr/bin/putgd-launcher", f"""#!/bin/sh
printf '%s %s\\n' "${{PUTGD_APPRUN_PID-}}" "${{PUTGD_APPRUN_START-}}" > "$PG_TEST_RECEIPT"
: > "{ready_flag}"
while [ ! -f "{proceed_flag}" ]; do sleep 0.05; done
kill -USR1 "$PUTGD_APPRUN_PID"
while [ ! -f "{quit_flag}" ]; do sleep 0.05; done
""")
        process = subprocess.Popen([str(APP_RUN)], env=self.env)
        self.addCleanup(lambda: (process.kill(), process.wait()) if process.poll() is None else None)
        deadline = time.monotonic() + 10
        while not ready_flag.exists():
            self.assertLess(time.monotonic(), deadline)
            time.sleep(0.05)
        # AppRun kept its supervisor alive and exported its PID and start time.
        exported = self.receipt.read_text().strip().split()
        self.assertEqual(len(exported), 2)
        self.assertEqual(int(exported[0]), process.pid)
        # Old AppImage exits and removes its entries; new launcher signals USR1.
        holder.kill()
        holder.wait(timeout=5)
        (applications / "putgd-ui.desktop").unlink()
        (applications / "putgd-record.desktop").unlink()
        proceed_flag.write_text("go\n")
        deadline = time.monotonic() + 10
        while not ((applications / "putgd-ui.desktop").exists() and (applications / "putgd-record.desktop").exists()):
            self.assertLess(time.monotonic(), deadline)
            time.sleep(0.05)
        ui_text = (applications / "putgd-ui.desktop").read_text()
        self.assertIn(f'Exec="{self.root / "putgd-new.AppImage"}"', ui_text)
        self.assertIn(f"X-PutGD-AppImage-Owner={process.pid} ", ui_text)
        # New launch exits cleanly and cleans up the refreshed entries.
        quit_flag.write_text("bye\n")
        self.assertEqual(process.wait(timeout=10), 0)
        self.assertEqual(self.entries(), [])

    def test_cli_flag_and_argv0_dispatch_headless(self):
        self.mount_windowed_helpers()
        # Even on KDE/Wayland with a broken kbuildsycoca6, CLI dispatch must stay
        # headless: direct exec of usr/bin/putgd-cli, zero desktop entries, no supervisor.
        self.write(self.root / "bin/kbuildsycoca6", "#!/bin/sh\nexit 99\n")
        cli_receipt = self.root / "cli-receipt"
        self.write(self.app / "usr/bin/putgd-cli", """#!/bin/sh
printf 'pid=%s\nld=%s\nhost_ld=%s\nca=%s\n' "$$" "$LD_LIBRARY_PATH" "${PUTGD_HOST_LD_LIBRARY_PATH-}" "${PUTGD_CA_BUNDLE-}" > "$PG_CLI_RECEIPT"
printf 'arg=%s\n' "$@" >> "$PG_CLI_RECEIPT"
exit 0
""")
        self.write(self.app / "usr/bin/putgd-launcher", """#!/bin/sh
printf 'launcher:%s\n' "$@" > "$PG_TEST_RECEIPT"
exit 0
""")
        ca_bundle = self.root / "ca.pem"
        ca_bundle.write_text("synthetic-ca\n")
        base_env = dict(self.env, WAYLAND_DISPLAY="wayland-0", LD_LIBRARY_PATH="/host/lib",
                        SSL_CERT_FILE=str(ca_bundle), PG_CLI_RECEIPT=str(cli_receipt))

        # 1. Explicit --cli flag strips --cli and execs putgd-cli directly.
        proc = subprocess.Popen([str(APP_RUN), "--cli", "--version", "arg with spaces"], env=base_env)
        self.assertEqual(proc.wait(timeout=10), 0)
        text = cli_receipt.read_text()
        self.assertIn(f"pid={proc.pid}\n", text)
        self.assertIn(f"ld={self.app}/usr/lib:{self.app}/usr/lib/putgd:/host/lib\n", text)
        self.assertIn("host_ld=/host/lib\n", text)
        self.assertIn(f"ca={ca_bundle}\n", text)
        self.assertIn("arg=--version\narg=arg with spaces\n", text)
        self.assertEqual(self.entries(), [])
        self.assertFalse(self.receipt.exists())

        # 2. ARGV0 basename putgd-cli execs putgd-cli directly without consuming arguments.
        cli_receipt.unlink()
        argv0_env = dict(base_env, ARGV0="/home/alice/.local/bin/putgd-cli")
        proc2 = subprocess.Popen([str(APP_RUN), "diagnostics"], env=argv0_env)
        self.assertEqual(proc2.wait(timeout=10), 0)
        text2 = cli_receipt.read_text()
        self.assertIn(f"pid={proc2.pid}\n", text2)
        self.assertIn("arg=diagnostics\n", text2)
        self.assertEqual(self.entries(), [])
        self.assertFalse(self.receipt.exists())

        # 3. ARGV0 basename putgd dispatches through putgd-launcher, not putgd-cli.
        cli_receipt.unlink()
        putgd_env = dict(base_env, ARGV0="/home/alice/.local/bin/putgd")
        completed = subprocess.run([str(APP_RUN), "--version"], env=putgd_env, timeout=10)
        self.assertEqual(completed.returncode, 0)
        self.assertEqual(self.receipt.read_text(), "launcher:--version\n")
        self.assertFalse(cli_receipt.exists())


class DeploymentRejectionTest(unittest.TestCase):
    """Reject unsafe assembly receipts; synthetic subprocess data is no ELF proof."""
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory(prefix="pgdeploy-")
        self.addCleanup(self.directory.cleanup)
        self.app = Path(self.directory.name)
        (self.app / "usr/bin").mkdir(parents=True)
        (self.app / "usr/bin/putgd").write_bytes(b"\x7fELFsynthetic")
        self.manifest = {"version": "0.1.1-rc.1", "gitCommit": "a" * 40}
        self.inventory = {"manifest": self.manifest, "programs": ["putgd"],
                          "privateLibraryDirectory": "usr/lib/putgd"}

    def run_audit(self, identity=None, dependencies=""):
        def command(argv, **kwargs):
            result = dependencies if argv[0] == "ldd" else json.dumps(identity or self.manifest)
            return subprocess.CompletedProcess(argv, 0, stdout=result)
        with patch.object(portable.subprocess, "run", side_effect=command):
            return portable.audit_deployed(self.app, self.inventory)

    def test_ocr_closure_cannot_fall_back_to_host_libraries(self):
        # A successful start with host Leptonica would silently restore codecs.
        library = self.app / "usr/lib/libleptonica.so.6"
        library.parent.mkdir(parents=True)
        library.write_bytes(b"synthetic")
        for target in ("/usr/lib/libleptonica.so.6", str(library)):
            output = "libleptonica.so.6 => " + target + " (0x1234)\nlibc.so.6 => /lib/libc.so.6 (0x5678)\nlibz.so.1 => /lib/libz.so.1 (0x7890)"
            with patch.object(portable.subprocess, "run", return_value=subprocess.CompletedProcess([], 0, stdout=output)) as run:
                if target == str(library):
                    self.assertEqual(portable.ocr_library_paths(self.app, self.app / "usr/bin/putgd")["libleptonica.so.6"], target)
                else:
                    with self.assertRaisesRegex(ValueError, "OCR dependency resolves outside AppDir"):
                        portable.ocr_library_paths(self.app, self.app / "usr/bin/putgd")
                self.assertEqual(run.call_args.kwargs["env"], {})

    def test_same_version_helper_from_different_commit_is_rejected(self):
        wrong = {**self.manifest, "gitCommit": "b" * 40}
        with self.assertRaisesRegex(ValueError, "identity mismatch"):
            self.run_audit(identity=wrong)


    def test_recording_probe_must_stay_inside_the_image(self):
        media = {"gstreamer": {"requiredElements": ["ximagesrc"]}, "hostLibraries": ["libva.so.*"]}
        (self.app / "usr/lib/gstreamer-1.0").mkdir(parents=True)
        inside = str(self.app / "usr/lib/gstreamer-1.0")
        good = {"gstreamer": {"available": True, "version": "1.24.2", "elements": {"ximagesrc": "1.24.2"},
                              "pluginDirectories": [inside]},
                "ffmpeg": {"h264Decoder": {"usable": True, "name": "h264"}}, "formats": ["mp4", "webm", "gif", "webp"],
                "exportEncoders": {"h264": ["libx264"], "h265": ["libx265"], "vp9": ["libvpx-vp9"]}}
        good["gstreamer"]["usableH264Encoders"] = ["x264enc"]
        self.assertEqual(portable.audit_media(self.app, media, json.dumps(good))["pluginDirectories"], [inside])
        leaked = json.loads(json.dumps(good))
        leaked["gstreamer"]["pluginDirectories"].append("/usr/lib/x86_64-linux-gnu/gstreamer-1.0")
        with self.assertRaisesRegex(ValueError, "outside the image"):
            portable.audit_media(self.app, media, json.dumps(leaked))
        # Without a GPU the bundled x264/x265 must be what works.
        no_fallback = json.loads(json.dumps(good))
        no_fallback["exportEncoders"]["h265"] = []
        with self.assertRaisesRegex(ValueError, "libx264/libx265"):
            portable.audit_media(self.app, media, json.dumps(no_fallback))
        no_live = json.loads(json.dumps(good))
        no_live["gstreamer"]["usableH264Encoders"] = []
        with self.assertRaisesRegex(ValueError, "x264enc"):
            portable.audit_media(self.app, media, json.dumps(no_live))
        missing = json.loads(json.dumps(good))
        missing["gstreamer"]["elements"]["ximagesrc"] = None
        with self.assertRaisesRegex(ValueError, "elements missing"):
            portable.audit_media(self.app, media, json.dumps(missing))
        (self.app / "usr/lib/libva.so.2").write_bytes(b"\x7fELFsynthetic")
        with self.assertRaisesRegex(ValueError, "Host-provided libraries were bundled"):
            portable.audit_media(self.app, media, json.dumps(good))


    @unittest.skipUnless(shutil.which("dpkg"), "Ubuntu version comparisons require dpkg")
    def test_libdbus_must_match_a_fixed_ubuntu_package(self):
        def check(version, source_version, ids=("abc", "abc"), owner="libdbus-1-3"):
            with patch.object(portable.appimage_notices, "dpkg_fields", return_value=[version, "dbus", source_version]), \
                    patch.object(portable, "build_id", side_effect=ids):
                portable.audit_libdbus(Path("libdbus-1.so.3"), Path("/usr/lib/libdbus-1.so.3"), owner)

        old, fixed, later = ("1.14.10-4ubuntu4." + n for n in ("1", "2", "10"))
        check(fixed, fixed)
        check(later, later)
        for binary, source in ((old, old), (old, fixed), (fixed, old)):
            with self.subTest(binary=binary, source=source), self.assertRaisesRegex(ValueError, "requires"):
                check(binary, source)
        with self.assertRaisesRegex(ValueError, "does not match"):
            check(fixed, fixed, ("abc", "def"))
        with self.assertRaisesRegex(ValueError, "owner"):
            check(fixed, fixed, owner="another-package")

    def test_host_qt_icu_aws_or_dbus_dependency_is_rejected(self):
        for library in ("libQt6Core.so.6", *portable.icu_libraries(), "libaws-cpp-sdk-core.so", "libdbus-1.so.3"):
            with self.subTest(library=library), self.assertRaisesRegex(ValueError, "outside AppDir"):
                self.run_audit(dependencies=library + " => /usr/lib/" + library + " (0x1234)\n")


if __name__ == "__main__":
    unittest.main()
