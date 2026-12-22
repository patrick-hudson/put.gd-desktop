#!/usr/bin/env python3
"""The AppImage login script picks the image login starts (#307).

Fixture "AppImages" are a small compiled program with the AppImage type 2 magic
at offset 8. Each answers --appimage-updateinformation and --version from files
beside it and records a real start; no image is mounted.
"""
import grp
import os
from pathlib import Path
import pwd
import shutil
import socket
import subprocess
import tempfile
import threading
import unittest

ROOT = Path(__file__).resolve().parents[2]
SCRIPT = ROOT / "src/app/appimage-login-start.sh"
NIGHTLY = "zsync|https://app.put.gd/dl/nightly/appimage.zsync"
STABLE = "zsync|https://app.put.gd/dl/stable/appimage.zsync"
FIXTURE = r"""
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static void say(const char* self, const char* suffix, const char* prefix) {
    char path[4096], text[1024] = "";
    snprintf(path, sizeof path, "%s.%s", self, suffix);
    FILE* file = fopen(path, "r");
    if (!file) return;
    if (fgets(text, sizeof text, file)) printf("%s%s", prefix, text);
    fclose(file);
}
static void note(const char* variable, int argc, char** argv) {
    const char* path = getenv(variable);
    FILE* file = path ? fopen(path, "a") : NULL;
    if (!file) return;
    for (int i = 0; i < argc; ++i) fprintf(file, i ? " %s" : "%s", argv[i]);
    fputc('\n', file);
    fclose(file);
}
int main(int argc, char** argv) {
    if (argc == 2 && strcmp(argv[1], "--appimage-updateinformation") == 0) {
        note("PG_PROBES", argc, argv);
        say(argv[0], "info", "");
        return 0;
    }
    if (argc == 2 && strcmp(argv[1], "--version") == 0) {
        note("PG_PROBES", argc, argv);
        say(argv[0], "version", "putgd ");
        return 0;
    }
    note("PG_RECEIPT", argc, argv);
    return 0;
}
"""


def private_group():
    """Whether the primary group is the user's own: same name, no other members."""
    user = pwd.getpwuid(os.getuid()).pw_name
    group = grp.getgrgid(os.getgid())
    return group.gr_name == user and set(group.gr_mem) <= {user}


def shell_quoted(value):
    return "'" + value.replace("'", "'\\''") + "'"


@unittest.skipUnless(shutil.which("cc") and shutil.which("sort"), "needs a C compiler for the fixture image")
class LoginStartTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.build = tempfile.TemporaryDirectory(prefix="pglogin-build-")
        source = Path(cls.build.name) / "fixture.c"
        source.write_text(FIXTURE)
        cls.binary = Path(cls.build.name) / "fixture"
        subprocess.run(["cc", "-O1", "-o", str(cls.binary), str(source)], check=True)
        data = bytearray(cls.binary.read_bytes())
        data[8:11] = b"AI\x02"
        cls.binary.write_bytes(bytes(data))

    @classmethod
    def tearDownClass(cls):
        cls.build.cleanup()

    def setUp(self):
        directory = tempfile.TemporaryDirectory(prefix="pglogin-")
        self.addCleanup(directory.cleanup)
        self.root = Path(directory.name)
        self.images = self.root / "Applications with 'quotes'"
        self.images.mkdir(mode=0o700)
        self.receipt = self.root / "receipt"
        self.probes = self.root / "probes"

    def image(self, name, version, info=NIGHTLY, magic=True, mode=0o755):
        path = self.images / name
        data = bytearray(self.binary.read_bytes())
        if not magic:
            data[8:11] = b"\0\0\0"
        path.write_bytes(bytes(data))
        path.chmod(mode)
        Path(str(path) + ".info").write_text(info + "\n")
        Path(str(path) + ".version").write_text(version + "\n")
        return path

    def render(self, configured, info=NIGHTLY, kind="appimage", entry_text=None, watch_unit=""):
        self.script = self.root / "start.sh"
        self.entry = self.root / "putgd.desktop"
        self.configuration = self.root / "config.json"
        if not self.configuration.exists():
            self.configuration.write_text('{"preferences":{"launchAtLogin":true}}\n')
        identity = "a" * 64
        text = SCRIPT.read_text()
        # Where the login's user manager listens; a stand-in socket, nothing answers it.
        # A short root: a socket path may not pass 107 bytes, however long TMPDIR is.
        if not hasattr(self, "runtimes"):
            self.runtimes = tempfile.TemporaryDirectory(prefix="pg-rt-", dir="/tmp")
            self.addCleanup(self.runtimes.cleanup)
        runtime = Path(self.runtimes.name) / "user"
        if not runtime.exists():
            (runtime / "systemd").mkdir(parents=True)
            with socket.socket(socket.AF_UNIX) as listener:
                listener.bind(str(runtime / "systemd/private"))
        values = {"CONFIGURED": str(configured), "UPDATE_INFORMATION": info, "KIND": kind,
                  "ENTRY": str(self.entry), "SCRIPT": str(self.script), "WATCH_UNIT": watch_unit,
                  "USER_RUNTIME": str(runtime)}
        for key, value in values.items():
            text = text.replace("__PUTGD_" + key + "__", shell_quoted(value))
        text = text.replace("__PUTGD_ID__", identity)
        self.script.write_text(text)
        self.script.chmod(0o700)
        self.entry.write_text(entry_text if entry_text is not None else
                              "[Desktop Entry]\nX-putgd-Managed=true\nX-putgd-StartupId=" + identity + "\n")
        self.entry.chmod(0o600)
        return self.script

    def run_script(self, *args):
        env = dict(os.environ, PG_RECEIPT=str(self.receipt), PG_PROBES=str(self.probes))
        env.update(getattr(self, "command_env", {}))
        completed = subprocess.run(["/bin/sh", str(self.script), *args], env=env, cwd=self.root,
                                   capture_output=True, text=True, timeout=60)
        started = self.receipt.read_text().splitlines() if self.receipt.exists() else []
        return completed, started

    def start(self, configured, info=NIGHTLY):
        self.render(configured, info)
        return self.run_script("--background")

    def assertStarts(self, configured, expected, info=NIGHTLY):
        completed, started = self.start(configured, info)
        self.assertEqual(completed.returncode, 0, completed.stderr)
        self.assertEqual(started, [str(expected) + " --background"])
        return completed


    def test_missing_native_install_removes_only_managed_startup_files(self):
        self.render(self.images / "putgd-launcher", kind="native")
        config = self.configuration.read_bytes()
        completed, started = self.run_script("--background")
        self.assertEqual((completed.returncode, completed.stdout, completed.stderr, started), (0, "", "", []))
        self.assertFalse(self.entry.exists())
        self.assertFalse(self.script.exists())
        self.assertEqual(self.configuration.read_bytes(), config)


    def test_foreign_or_replaced_entry_is_never_removed(self):
        for entry in ("user entry\n", "X-putgd-Managed=true\nX-putgd-StartupId=another-install\n"):
            self.render(self.images / "missing.AppImage", entry_text=entry)
            completed, started = self.run_script("--background")
            self.assertEqual(completed.returncode, 0)
            self.assertEqual(self.entry.read_text(), entry)
            self.assertTrue(self.script.exists())

    def test_symlink_to_an_entry_is_never_removed(self):
        self.render(self.images / "missing.AppImage")
        original = self.root / "original.desktop"
        self.entry.rename(original)
        self.entry.symlink_to(original)
        completed, _ = self.run_script("--background")
        self.assertEqual(completed.returncode, 0)
        self.assertTrue(self.entry.is_symlink())
        self.assertTrue(original.exists())


    def test_appimage_deleted_while_running_keeps_its_startup_until_the_next_login(self):
        # #2969: someone updating by hand deletes the old file, then downloads the next one.
        configured = self.images / "putgd-26.1203.8061-nightly-x86_64.AppImage"
        self.render(configured)
        self.run_script("--cleanup-if-missing")
        self.assertTrue(self.entry.exists() and self.script.exists())
        unfinished = self.image("putgd-26.1204.8200-nightly-x86_64.AppImage", "26.1204.8200-nightly", mode=0o644)
        self.image("putgd-26.1204.8100-nightly-x86_64.AppImage", "26.1204.8100-nightly")
        newest = self.image("putgd-26.1204.8150-nightly-x86_64.AppImage", "26.1204.8150-nightly")
        self.assertEqual(self.run_script("--background")[1], [str(newest) + " --background"])
        self.assertTrue(self.entry.exists() and self.script.exists())
        # With only an unfinished download there at login, nothing starts and nothing is shown.
        for image in self.images.glob("putgd-*.AppImage"):
            if image != unfinished:
                image.unlink()
        self.receipt.unlink()
        completed, started = self.run_script("--background")
        self.assertEqual((completed.returncode, completed.stdout, completed.stderr, started), (0, "", "", []))
        self.assertFalse(self.entry.exists() or self.script.exists())

    def test_a_browsers_numbered_copy_is_started(self):
        # #3015: Chrome saves a second download as "name (1).AppImage", Firefox as "name(1).AppImage".
        configured = self.images / "putgd-26.1203.8061-nightly-x86_64.AppImage"
        other = self.image("Obsidian-1.7.0-x86_64 (1).AppImage", "1.7.0")
        words = self.image("putgd-26.1204.8300-nightly-x86_64 (old)(1).AppImage", "26.1204.8300-nightly")
        self.image("putgd-26.1204.8200-x86_64 (1).AppImage", "26.1204.8200", info=STABLE)
        self.image("putgd-26.1204.8250-nightly-x86_64 (1).AppImage", "26.1204.8250-nightly", magic=False)
        for name in ("putgd-26.1204.8100-nightly-x86_64 (1).AppImage", "putgd-26.1204.8150-nightly-x86_64(12).AppImage"):
            image = self.image(name, name.split("-x86_64")[0][len("putgd-"):])
            self.assertStarts(configured, image)
            self.receipt.unlink()
        probes = self.probes.read_text()
        self.assertFalse(str(other) in probes or str(words) in probes, probes)

    def test_newer_image_of_another_channel_is_not_started(self):
        configured = self.image("putgd-0.1.1-nightly.800-x86_64.AppImage", "0.1.1-nightly.800")
        self.image("putgd-0.1.2-x86_64.AppImage", "0.1.2", info=STABLE)
        self.image("putgd-0.1.3-x86_64.AppImage", "0.1.3", info="")
        self.assertStarts(configured, configured)

    def test_files_that_are_not_private_appimages_are_not_started(self):
        configured = self.image("putgd-0.1.1-nightly.800-x86_64.AppImage", "0.1.1-nightly.800")
        self.image("putgd-0.1.1-nightly.901-x86_64.AppImage", "0.1.1-nightly.901", mode=0o757)
        self.image("putgd-0.1.1-nightly.902-x86_64.AppImage", "0.1.1-nightly.902", magic=False)
        self.image("putgd-0.1.1-nightly.903-x86_64.AppImage", "0.1.1-nightly.903", mode=0o644)
        self.image("putgd-latest-x86_64.AppImage", "0.1.1-nightly.904")
        self.assertStarts(configured, configured)


    def test_symbolic_link_to_a_newer_image_is_not_started(self):
        configured = self.image("putgd-0.1.1-nightly.800-x86_64.AppImage", "0.1.1-nightly.800")
        elsewhere = self.root / "elsewhere"
        elsewhere.mkdir(mode=0o700)
        target = self.image("target.AppImage", "0.1.1-nightly.900")
        moved = elsewhere / "putgd-0.1.1-nightly.900-x86_64.AppImage"
        target.rename(moved)
        Path(str(moved) + ".info").write_text(NIGHTLY + "\n")
        (self.images / moved.name).symlink_to(moved)
        self.assertStarts(configured, configured)

    def test_group_write_by_a_shared_group_is_not_trusted(self):
        shared = [gid for gid in os.getgroups() if gid != os.getgid()]
        if not shared:
            self.skipTest("the user has no supplementary group to share a file with")
        configured = self.image("putgd-0.1.1-nightly.800-x86_64.AppImage", "0.1.1-nightly.800")
        newer = self.image("putgd-0.1.1-nightly.801-x86_64.AppImage", "0.1.1-nightly.801", mode=0o775)
        os.chown(newer, -1, shared[0])
        newer.chmod(0o775)
        self.assertStarts(configured, configured)
        # The same file in a folder that group can write is not searched either.
        self.receipt.unlink()
        os.chown(newer, -1, os.getgid())
        os.chown(self.images, -1, shared[0])
        self.images.chmod(0o770)
        self.addCleanup(os.chown, self.images, -1, os.getgid())
        self.assertStarts(configured, configured)

    def test_folder_others_can_write_is_not_searched(self):
        configured = self.images / "putgd-0.1.1-nightly.800-x86_64.AppImage"
        self.image("putgd-0.1.1-nightly.801-x86_64.AppImage", "0.1.1-nightly.801")
        self.images.chmod(0o777)
        self.addCleanup(self.images.chmod, 0o700)
        completed, started = self.start(configured)
        self.assertEqual(completed.returncode, 0)
        self.assertEqual(started, [])
        self.assertEqual(completed.stderr, "")


    def test_image_without_update_information_starts_only_itself(self):
        configured = self.images / "putgd-0.1.1-dev.795+g71f241b8f5d3-x86_64.AppImage"
        self.image("putgd-0.1.1-dev.796+g0000000-x86_64.AppImage", "0.1.1-dev.796+g0000000", info="")
        completed, started = self.start(configured, info="")
        self.assertEqual(completed.returncode, 0)
        self.assertEqual(started, [])
        self.assertEqual(completed.stderr, "")


    def test_gear_lever_scan_ignores_mismatched_dotfiles_and_third_party_appimages(self):
        # #2337: never execute third-party AppImages or dotfiles; mismatched channel cleans up.
        configured = self.images / "putgd-custom-name.AppImage"
        wrong = self.image("put.gd.appimage", "26.1203.8061-nightly", info=STABLE)
        backup = self.image(".putgd-update-backup-26.1203.8061-nightly.AppImage", "26.1203.8061-nightly")
        hidden = self.image(".put.gd.appimage", "26.1203.8061-nightly")
        obsidian = self.image("obsidian.AppImage", "1.7.0")
        other = self.image("other.appimage", "26.1203.8061-nightly")
        self.render(configured)
        completed, started = self.run_script("--background")
        self.assertEqual((completed.returncode, completed.stdout, completed.stderr, started), (0, "", "", []))
        self.assertFalse(self.entry.exists())
        self.assertFalse(self.script.exists())
        probes = self.probes.read_text().splitlines() if self.probes.exists() else []
        for untouched in (backup, hidden, obsidian, other):
            self.assertFalse(any(str(untouched) in line for line in probes), probes)
        self.assertFalse(any(str(wrong) + " --version" in line for line in probes), probes)

    def test_gear_lever_candidate_requires_private_non_symlink_appimage(self):
        configured = self.images / "putgd-custom-name.AppImage"
        elsewhere = self.root / "elsewhere"
        elsewhere.mkdir(mode=0o700)
        target = self.image("target.appimage", "26.1203.8061-nightly")
        moved = elsewhere / "put.gd.appimage"
        target.rename(moved)
        Path(str(moved) + ".info").write_text(NIGHTLY + "\n")
        Path(str(moved) + ".version").write_text("26.1203.8061-nightly\n")
        (self.images / "put.gd.appimage").symlink_to(moved)
        self.image("put.gd_1.appimage", "26.1203.8061-nightly", mode=0o757)
        self.image("put.gd_2.appimage", "26.1203.8061-nightly", mode=0o644)
        self.image("put.gd_3.appimage", "26.1203.8061-nightly", magic=False)
        self.render(configured)
        completed, started = self.run_script("--background")
        self.assertEqual((completed.returncode, completed.stdout, completed.stderr, started), (0, "", "", []))
        self.assertFalse(self.entry.exists())
        self.assertFalse(self.script.exists())
        self.assertFalse(self.probes.exists())


if __name__ == "__main__":
    unittest.main()
