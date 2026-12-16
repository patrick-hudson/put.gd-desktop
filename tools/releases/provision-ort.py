#!/usr/bin/env python3
"""Provision the pinned CPU-only ONNX Runtime shared library for Ubuntu 24.04 DEB and AppImage (#2364)."""
from __future__ import annotations

import argparse
import ctypes
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import subprocess

ROOT = Path(__file__).resolve().parents[2]
LOCK = ROOT / "cmake/dependency-lock.json"
ALLOWED_NEEDED = re.compile(r"^(?:libc|libm|libstdc\+\+|libgcc_s|libdl|libpthread|ld-linux-x86-64)\.so(?:\.[0-9]+)*$")


def sha256(path: Path) -> str:
    with path.open("rb") as stream:
        return hashlib.file_digest(stream, "sha256").hexdigest()


def run(*argv: str) -> None:
    subprocess.run(list(argv), check=True)


def checkout(pin: dict, destination: Path, *, license_only: bool = False) -> None:
    if destination.exists():
        actual = subprocess.check_output(["git", "-C", str(destination), "rev-parse", "HEAD"], text=True).strip()
        if actual != pin["commit"]:
            raise ValueError("Existing ONNX Runtime checkout differs from locked commit: " + str(destination))
        dirty = subprocess.check_output(
            ["git", "-C", str(destination), "status", "--porcelain", "--untracked-files=no"], text=True
        ).strip()
        if dirty:
            raise ValueError("Existing ONNX Runtime checkout has modified tracked files: " + str(destination))
        if not license_only and not (destination / "cmake/CMakeLists.txt").is_file():
            run("git", "-C", str(destination), "sparse-checkout", "disable")
            run("git", "-C", str(destination), "checkout", "--detach", pin["commit"])
        return
    destination.parent.mkdir(parents=True, exist_ok=True)
    run("git", "init", str(destination))
    run("git", "-C", str(destination), "remote", "add", "origin", pin["repository"])
    fetch = ["git", "-C", str(destination), "fetch", "--depth", "1"]
    if license_only:
        fetch += ["--filter=blob:none"]
    run(*fetch, "origin", pin["commit"])
    if license_only:
        run("git", "-C", str(destination), "sparse-checkout", "init", "--no-cone")
        run("git", "-C", str(destination), "sparse-checkout", "set", "--no-cone",
            "/LICENSE", "/ThirdPartyNotices.txt", "/cmake/deps.txt")
    run("git", "-C", str(destination), "checkout", "--detach", "FETCH_HEAD")
    actual = subprocess.check_output(["git", "-C", str(destination), "rev-parse", "HEAD"], text=True).strip()
    if actual != pin["commit"]:
        raise ValueError("ONNX Runtime checkout differs from locked commit")


def verify_embedded_deps(source: Path, pin: dict) -> None:
    deps_file = source / "cmake/deps.txt"
    if not deps_file.is_file():
        raise ValueError("Missing ONNX Runtime cmake/deps.txt")
    parsed: dict[str, str] = {}
    for raw in deps_file.read_text(encoding="utf-8").splitlines():
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        parts = line.split(";")
        if len(parts) >= 3:
            parsed[parts[0].strip()] = parts[2].strip().lower()
    for entry in pin.get("embedded", []):
        key = entry["depsKey"]
        expected = entry["sha1"].lower()
        actual = parsed.get(key)
        if actual != expected:
            raise ValueError(
                f"ONNX Runtime embedded dependency {entry['name']} ({key}) SHA-1 {actual!r} differs from lock {expected!r}"
            )


def verify_library(library: Path, expected_version: str, api_version: int) -> None:
    dynamic = subprocess.check_output(["readelf", "-d", str(library)], text=True)
    sonames = re.findall(r"\(SONAME\).*?\[(.*?)\]", dynamic)
    if sonames != ["libonnxruntime.so.1"]:
        raise ValueError(f"Unexpected ONNX Runtime SONAME: {sonames!r}")
    needed = re.findall(r"\(NEEDED\).*?\[(.*?)\]", dynamic)
    unexpected = [name for name in needed if not ALLOWED_NEEDED.match(name)]
    if unexpected:
        raise ValueError("ONNX Runtime links non-minimal libraries: " + ", ".join(unexpected))

    lib = ctypes.CDLL(str(library))

    class OrtApiBase(ctypes.Structure):
        _fields_ = [
            ("GetApi", ctypes.CFUNCTYPE(ctypes.c_void_p, ctypes.c_uint32)),
            ("GetVersionString", ctypes.CFUNCTYPE(ctypes.c_char_p)),
        ]

    lib.OrtGetApiBase.restype = ctypes.POINTER(OrtApiBase)
    base = lib.OrtGetApiBase().contents
    actual_version = base.GetVersionString().decode("utf-8")
    if actual_version != expected_version:
        raise ValueError(f"Built ONNX Runtime version {actual_version!r} differs from lock {expected_version!r}")
    if not base.GetApi(api_version):
        raise ValueError(f"Built ONNX Runtime does not expose C API v{api_version}")


def provision(*, source: Path, build: Path, prefix: Path, jobs: int, skip_build: bool = False,
              lock_path: Path = LOCK) -> dict:
    pin = json.loads(lock_path.read_text(encoding="utf-8"))["onnxRuntime"]
    checkout(pin, source, license_only=skip_build)
    verify_embedded_deps(source, pin)

    notice_dir = prefix / "share/doc/onnxruntime"
    target_lib = prefix / "lib/libonnxruntime.so.1"
    manifest_path = prefix / "ort-runtime-manifest.json"

    if not skip_build:
        options = [
            "-DCMAKE_BUILD_TYPE=Release",
            "-DCMAKE_INSTALL_PREFIX=" + str(prefix),
            "-DCMAKE_INSTALL_RPATH=$ORIGIN",
            "-DCMAKE_BUILD_WITH_INSTALL_RPATH=ON",
            "-DCMAKE_CXX_FLAGS=-Wno-error",
            "-DCMAKE_C_FLAGS=-Wno-error",
            *pin["configure"],
        ]
        run("cmake", "-S", str(source / "cmake"), "-B", str(build), "-G", "Ninja", *options)
        run("cmake", "--build", str(build), "--target", "onnxruntime", "--parallel", str(max(1, jobs)))

        built = build / f"libonnxruntime.so.{pin['release']}"
        if not built.is_file():
            candidates = sorted(p for p in build.glob("libonnxruntime.so.*") if not p.is_symlink())
            if len(candidates) != 1:
                raise ValueError(f"Expected one built libonnxruntime shared library in {build}")
            built = candidates[0]

        target_lib.parent.mkdir(parents=True, exist_ok=True)
        run("strip", "--strip-unneeded", "-o", str(target_lib), str(built))
        target_lib.chmod(0o755)

    notice_dir.mkdir(parents=True, exist_ok=True)
    for name in ("LICENSE", "ThirdPartyNotices.txt"):
        src = source / name
        dst = notice_dir / name
        if not src.is_file() or src.stat().st_size == 0:
            raise ValueError("Missing ONNX Runtime notice file: " + name)
        if not skip_build or not dst.is_file() or dst.stat().st_size == 0:
            shutil.copy2(src, dst)

    if not target_lib.is_file():
        raise ValueError("Provisioned ONNX Runtime library missing: " + str(target_lib))
    verify_library(target_lib, pin["release"], int(pin["apiVersion"]))

    manifest = {
        "schemaVersion": 1,
        "release": pin["release"],
        "commit": pin["commit"],
        "repository": pin["repository"],
        "apiVersion": int(pin["apiVersion"]),
        "file": target_lib.name,
        "sha256": sha256(target_lib),
    }
    manifest_path.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    return manifest


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, default=ROOT / "build/dependencies/onnxruntime")
    parser.add_argument("--build", type=Path, default=ROOT / "build/ort-build")
    parser.add_argument("--prefix", type=Path, default=ROOT / "build/ort")
    parser.add_argument("--jobs", type=int, default=int(os.environ.get("PUTGD_ORT_JOBS") or os.cpu_count() or 2))
    parser.add_argument("--skip-build", action="store_true",
                        help="Verify restored library and refresh license source checkout only")
    parser.add_argument("--lock", type=Path, default=LOCK)
    args = parser.parse_args()
    manifest = provision(
        source=args.source.resolve(),
        build=args.build.resolve(),
        prefix=args.prefix.resolve(),
        jobs=args.jobs,
        skip_build=args.skip_build,
        lock_path=args.lock.resolve(),
    )
    print(json.dumps(manifest, indent=2))


if __name__ == "__main__":
    main()
