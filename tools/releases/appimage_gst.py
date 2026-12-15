"""Rebuild only Noble's codec parser library with GStreamer SA-2025-0001."""
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import tempfile

import http_retry

POOL = "https://archive.ubuntu.com/ubuntu/pool/universe/g/gst-plugins-bad1.0/"
VERSION = "1.24.2-1ubuntu4"
DSC = f"gst-plugins-bad1.0_{VERSION}.dsc"
PATCH = Path(__file__).resolve().parents[2] / "packaging/appimage/gst-plugins-bad-CVE-2025-3887.patch"
PARSER = "gst-libs/gst/codecparsers/gsth265parser.c"
LIBRARY = "usr/lib/libgstcodecparsers-1.0.so.0"
TARGET = "gst-libs/gst/codecparsers/libgstcodecparsers-1.0.so.0.2402.0"
PATCH_SHA = "f7b8f2dac2afda39dddce1912fefbe0be91349ca3e0bded685de2cbe88e932ca"
PATCHED_SHA = "c95c1583d806f6438b024d329247cb16bcd276ce149dc171adf24c483899f08a"
INPUTS = {
    DSC: "064b23e05d08dd65a8ea16e8325fe0fc21468d21e3fd0347ba5b069617034d02",
    "gst-plugins-bad1.0_1.24.2.orig.tar.xz": "448e32787bc82b586c6cb2f81c9a8ef404fea4f77f25566fe06e597a3f59136b",
    "gst-plugins-bad1.0_1.24.2.orig.tar.xz.asc": "a3c06d7c7b09adf0b8a668bea2b657c577fed9d6c11fbe92d8e1d1b55d8c16a7",
    f"gst-plugins-bad1.0_{VERSION}.debian.tar.xz": "05fefdaf55bd00dfd434caa10e837a4f01fb5ff6fdd54c9c8a0ddddcec15620b",
}


def check(path, expected):
    if hashlib.sha256(path.read_bytes()).hexdigest() != expected:
        raise ValueError("Unexpected GStreamer input: " + path.name)


def build(work, destination):
    check(PATCH, PATCH_SHA)
    for name, digest in INPUTS.items():
        if not (work / name).exists():  # Also rebuild offline from the complete-source archive.
            http_retry.download(POOL + name, work / name, timeout=60)
        check(work / name, digest)
    # The descriptor and all its members are independently SHA-256 pinned above.
    subprocess.run(["dpkg-source", "--no-check", "-x", DSC, "src"], cwd=work, check=True)
    src = work / "src"
    subprocess.run(["patch", "--batch", "--fuzz=0", "-p1", "-i", PATCH], cwd=src, check=True)
    check(src / PARSER, PATCHED_SHA)
    env = os.environ.copy()
    for flag in ("CFLAGS", "CPPFLAGS", "LDFLAGS"):
        env[flag] = subprocess.check_output(["dpkg-buildflags", "--get", flag], cwd=src, text=True).strip()
    subprocess.run(["meson", "setup", "out", "--auto-features=disabled", "--wrap-mode=nodownload",
                    "--buildtype=release"], cwd=src, env=env, check=True)
    subprocess.run(["ninja", "-C", "out", "-j4", TARGET], cwd=src, env=env, check=True)
    library = src / "out" / TARGET
    subprocess.run(["strip", "--strip-unneeded", library], check=True)
    subprocess.run(["patchelf", "--set-rpath", "$ORIGIN", library], check=True)
    shutil.copyfile(library, destination)


def owner_of_parser(appdir, distro):
    # Keep both original package identities for vulnerability matching. The
    # videoparsersbad plugin itself is unchanged and loads the rebuilt SONAME.
    packages = {item["name"]: item for item in distro}
    for name in ("gstreamer1.0-plugins-bad", "libgstreamer-plugins-bad1.0-0"):
        item = packages.get(name)
        if (not item or item["source"]["sourcePackage"] != "gst-plugins-bad1.0"
                or item["source"]["sourceVersion"] != VERSION):
            raise ValueError("Review GStreamer backport for changed Noble package: " + name)
    owner = packages["libgstreamer-plugins-bad1.0-0"]
    destination = appdir / LIBRARY
    if LIBRARY not in owner["files"] or destination.is_symlink() or not destination.is_file():
        raise ValueError("Unexpected GStreamer codec parser deployment")
    return owner


def provenance(appdir):
    data = (appdir / LIBRARY).read_bytes()
    if b"Invalid stream, too many reference pictures" not in data:
        raise ValueError("Missing GStreamer long-term reference check")
    return {
        "advisory": "CVE-2025-3887", "file": LIBRARY, "patch": PATCH.name,
        "patchSha256": PATCH_SHA, "parserSha256": PATCHED_SHA,
        "sha256": hashlib.sha256(data).hexdigest(),
    }


def install(appdir, distro):
    owner = owner_of_parser(appdir, distro)
    with tempfile.TemporaryDirectory() as directory:
        build(Path(directory), appdir / LIBRARY)
    owner["source"]["backport"] = provenance(appdir)


def audit(appdir, components):
    owner = owner_of_parser(appdir, components)
    if owner["source"].get("backport") != provenance(appdir):
        raise ValueError("GStreamer backport provenance differs from the packaged library")
