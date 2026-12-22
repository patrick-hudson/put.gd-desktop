#!/usr/bin/env python3
"""The AppImage's file-manager launcher and AppRun's --upload fast path (#1105).

The launcher is rendered from its template as FileManagerIntegration writes it.
Stand-in images and systemd-run record their arguments; no image is mounted.
"""
import hashlib
import os
from pathlib import Path
import shutil
import socket
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[2]
LAUNCHER = ROOT / "src/app/file-manager-launcher.sh"
LOGIN = ROOT / "src/app/appimage-login-start.sh"
APP_RUN = ROOT / "packaging/appimage/AppRun"
sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_appimage_login_start import FIXTURE, NIGHTLY  # noqa: E402

SCOPE = "0::/user.slice/user-1000.slice/user@1000.service/app.slice/app-gnome-org.gnome.Nautilus-4242.scope\n"
SERVICE = "0::/user.slice/user-1000.slice/user@1000.service/app.slice/dbus-:1.2-org.gnome.Nautilus@0.service\n"
RECORDER = """#!/bin/sh
printf '%s\\0' "$@" >> "$PG_RECEIPT"
exit "${PG_STATUS:-0}"
"""


def shell_quoted(value):
    return "'" + value.replace("'", "'\\''") + "'"


def discovery():
    """The login script's AppImage discovery, spliced in as FileManagerIntegration does."""
    text = LOGIN.read_text()
    begin = text.index("# The user's private group")
    end = text.index("# Remove only this installation's managed startup files")
    return text[begin:end].strip()


class LauncherTest(unittest.TestCase):
    def setUp(self):
        directory = tempfile.TemporaryDirectory(prefix="pgfm-")
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.images = self.root / "Applications with 'quotes'"
        self.images.mkdir(mode=0o700)
        self.bin = self.root / "bin"
        self.bin.mkdir()
        self.receipt = self.root / "receipt"
        self.calls = self.root / "systemd-run calls"
        self.cgroup = self.root / "cgroup"
        self.cgroup.write_text(SCOPE)
        self.image = self.images / "putgd-26.1031.1-x86_64.AppImage"
        self.write(self.image, RECORDER)
        self.own = self.root / "put.gd's data/file-manager"
        self.own.mkdir(parents=True)
        self.script = self.own / "putgd-upload"
        # A short root: a socket path may not pass 107 bytes, however long TMPDIR is.
        runtimes = tempfile.TemporaryDirectory(prefix="pg-rt-", dir="/tmp")
        self.addCleanup(runtimes.cleanup)
        self.runtimes = Path(runtimes.name)
        self.user_runtime = self.runtimes / "user"

    def write(self, path, text, mode=0o755):
        path.write_text(text)
        path.chmod(mode)

    def render(self, configured=None, info="", cgroup=None):
        values = {"CONFIGURED": str(configured or self.image), "UPDATE_INFORMATION": info, "SCRIPT": str(self.script),
                  "RECORD": str(self.own / "appimage.owned"), "DIRECTORY": str(self.own),
                  "CGROUP": str(cgroup or self.cgroup), "WATCH_UNIT": "putgd-file-manager-fixture",
                  "USER_RUNTIME": str(self.user_runtime)}
        text = LAUNCHER.read_text().replace("# __PUTGD_DISCOVERY__", discovery())
        for key, value in values.items():
            text = text.replace("__PUTGD_" + key + "__", shell_quoted(value))
        text = text.replace("__PUTGD_ID__", "b" * 64)
        self.assertNotIn("__PUTGD_", text)
        self.write(self.script, text)

    def systemd_run(self, body):
        """A stand-in systemd-run: records its options, then runs `body`."""
        self.write(self.bin / "systemd-run", """#!/bin/sh
for argument do
    shift
    [ "$argument" = -- ] && break
    printf '%s\\n' "$argument" >> "$PG_CALLS"
done
""" + body)

    def run_launcher(self, *args, env=None, path_first=True):
        environment = dict(os.environ, PG_RECEIPT=str(self.receipt), PG_CALLS=str(self.calls))
        if path_first:
            environment["PATH"] = str(self.bin) + os.pathsep + os.environ["PATH"]
        environment.update(env or {})
        completed = subprocess.run(["/bin/sh", str(self.script), *args], env=environment, cwd=self.root,
                                   capture_output=True, text=True, timeout=60)
        started = self.receipt.read_bytes().split(b"\0")[:-1] if self.receipt.exists() else []
        return completed, [part.decode() for part in started]

    def calls_made(self):
        return self.calls.read_text().splitlines() if self.calls.exists() else []


    def test_a_missing_image_is_reported_and_its_files_removed(self):
        self.render(configured=self.images / "gone.AppImage")
        record = self.own / "appimage.owned"
        menu = self.root / "menu.desktop"
        menu.write_text("[Desktop Entry]\nX-putgd-Managed=true\n")
        foreign = self.root / "foreign.desktop"
        foreign.write_text("[Desktop Entry]\n")
        # #2132: a marked entry goes only while it has the bytes the record's hash names; an edited
        # one, or one with no recorded hash, stays.
        edited = self.root / "edited.desktop"
        edited.write_text("[Desktop Entry]\nX-putgd-Managed=true\nName=changed\n")
        unhashed = self.root / "unhashed.desktop"
        unhashed.write_text("[Desktop Entry]\nX-putgd-Managed=true\n")
        digest = hashlib.sha256(menu.read_bytes()).hexdigest()
        record.write_text("# X-putgd-Managed=true\n# X-putgd-IntegrationId=" + "b" * 64 + "\nfile " + str(menu) +
                          "\nfile " + str(foreign) + "\nfile " + str(edited) + "\nfile " + str(unhashed) +
                          "\nfile " + str(self.script) + "\nhash " + digest + " " + str(menu) +
                          "\nhash " + digest + " " + str(edited) + "\n")
        self.write(self.bin / "systemctl", "#!/bin/sh\nprintf 'not-found\\n'\n")
        completed, started = self.run_launcher("--upload", "--", "/a")
        self.assertEqual((completed.returncode, started), (1, []))
        self.assertIn("is missing", completed.stderr)
        self.assertFalse(menu.exists())
        self.assertTrue(foreign.exists())
        self.assertTrue(edited.exists())
        self.assertTrue(unhashed.exists())
        self.assertFalse(record.exists())
        self.assertFalse(self.script.exists())


    @unittest.skipUnless(shutil.which("cc") and shutil.which("sort"), "needs a C compiler for the fixture image")
    def test_an_update_under_a_new_name_keeps_the_commands_and_notes(self):
        # #2939: the updated image beside the old name is found first, so nothing is cleaned up.
        source = self.root / "fixture.c"
        source.write_text(FIXTURE)
        image = self.images / "putgd-26.1101.1-x86_64.AppImage"
        subprocess.run(["cc", "-O1", "-o", str(image), str(source)], check=True)
        data = bytearray(image.read_bytes())
        data[8:11] = b"AI\x02"
        image.write_bytes(bytes(data))
        info = Path(str(image) + ".info")
        info.write_text(NIGHTLY + "\n")
        self.render(info=NIGHTLY)
        self.image.unlink()
        command = self.root / "putgd"
        target = shell_quoted(str(self.image))
        command.write_text("#!/bin/sh\n# X-putgd-Managed=true\ntarget=" + target + "\n")
        digest = hashlib.sha256(command.read_bytes()).hexdigest()
        commands = self.own.parent / "cli-path/appimage.owned"
        commands.parent.mkdir()
        commands.write_text(f"# X-putgd-Managed=true\nimage {self.image}\nshim putgd {digest} {command}\n")
        stamp = self.own / "appimage.stamp"
        stamp.write_text("26.1031.1\n")
        (self.own / "appimage.owned").write_text(
            "# X-putgd-Managed=true\n# X-putgd-IntegrationId=" + "b" * 64 + "\nfile " + str(stamp) + "\n")
        self.write(self.bin / "sleep", "#!/bin/sh\n")
        self.write(self.bin / "systemctl", "#!/bin/sh\nprintf 'not-found\\n'\n")
        completed, _ = self.run_launcher("--cleanup-if-missing", env={"HOME": str(self.root)})
        self.assertEqual(completed.returncode, 0, completed.stderr)
        self.assertEqual([path.exists() for path in (command, commands, stamp)], [True] * 3)
        # Without that image the same files go.
        image.unlink()
        completed, _ = self.run_launcher("--cleanup-if-missing", env={"HOME": str(self.root)})
        self.assertEqual(completed.returncode, 0, completed.stderr)
        self.assertEqual([path.exists() for path in (command, commands, stamp)], [False] * 3)

    def test_cleanup_if_missing_refuses_to_prune_folio_dir_through_symlink_ancestor(self):
        real_plugins = self.root / "real-plugins"
        real_putgd = real_plugins / "putgd"
        real_putgd.mkdir(parents=True)
        (self.root / "data/folio").mkdir(parents=True)
        (self.root / "data/folio/plugins").symlink_to(real_plugins)
        manifest = self.root / "data/folio/plugins/putgd/manifest.json"
        record = self.own / "appimage.owned"
        record.write_text("# X-putgd-Managed=true\n# X-putgd-IntegrationId=" + "b" * 64 + "\n"
                          f"file {manifest}\nhash {'0' * 64} {manifest}\n")
        self.render(configured=self.images / "putgd-gone.AppImage")
        completed, _ = self.run_launcher("--cleanup-if-missing")
        self.assertEqual(completed.returncode, 0, completed.stderr)
        self.assertTrue(real_putgd.exists())


    def manager_socket(self, runtime):
        """A runtime directory where a user manager listens; nothing answers it."""
        (runtime / "systemd").mkdir(parents=True, exist_ok=True)
        with socket.socket(socket.AF_UNIX) as listener:
            listener.bind(str(runtime / "systemd/private"))

    def stand_in_manager(self, run_status=0, run_message=""):
        """systemctl and systemd-run that record the XDG_RUNTIME_DIR they were given."""
        self.write(self.bin / "systemctl", """#!/bin/sh
printf 'systemctl %s\\n' "$XDG_RUNTIME_DIR" >> "$PG_CALLS"
case "$*" in
 *--property=LoadState*) echo not-found ;;
esac
""")
        self.write(self.bin / "systemd-run", f"""#!/bin/sh
printf 'systemd-run %s\\n' "$XDG_RUNTIME_DIR" >> "$PG_CALLS"
[ -z '{run_message}' ] || printf '%s\\n' '{run_message}' >&2
exit {run_status}
""")


    def test_a_foreign_unit_is_named_and_left_alone(self):
        self.manager_socket(self.user_runtime)
        self.write(self.bin / "systemctl", """#!/bin/sh
printf '%s\\n' "$*" >> "$PG_CALLS"
case "$*" in
 *--property=LoadState*) echo loaded ;;
 *--property=Description*) echo "someone else's unit" ;;
esac
""")
        self.render()
        completed, _ = self.run_launcher("--stop-watch")
        self.assertEqual(completed.returncode, 1)
        self.assertIn("belongs to something else", completed.stderr)
        self.assertFalse([call for call in self.calls_made() if call.startswith("stop ")], self.calls_made())


    @unittest.skipUnless(shutil.which("systemd-run") and subprocess.run(
        ["systemd-run", "--user", "--scope", "--quiet", "--expand-environment=no", "true"],
        capture_output=True).returncode == 0, "needs a user manager with systemd-run 254+")
    def test_the_real_user_manager_keeps_dollar_names_and_leaves_the_service(self):
        # The image reports the cgroup it runs in; the launcher sees a service leaf.
        self.cgroup.write_text(SERVICE)
        self.write(self.image, """#!/bin/sh
printf '%s\\0' "$@" >> "$PG_RECEIPT"
sed -n 's/^0:://p' /proc/self/cgroup > "$PG_RECEIPT.cgroup"
""")
        self.render()
        completed, started = self.run_launcher("--upload", "--", "/x/${USER}.txt", path_first=False)
        self.assertEqual(completed.returncode, 0, completed.stderr)
        self.assertEqual(started, ["--upload", "--", "/x/${USER}.txt"])
        self.assertTrue(Path(str(self.receipt) + ".cgroup").read_text().strip().endswith(".scope"))


if __name__ == "__main__":
    unittest.main()
