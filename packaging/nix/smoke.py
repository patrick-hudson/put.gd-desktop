"""Exercise the installed closure in the build sandbox, without a display."""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile


def smoke(out, loader):
    prefix = out / "libexec/putgd"
    manifest = json.loads((out / "share/putgd/build-info.json").read_text())
    if manifest["gitCommit"]:
        assert manifest["sourceProvenance"] == "nix" and manifest["dirty"] is False
        assert manifest["version"] == "0.0.0-dev+Nix." + manifest["gitCommit"][:12]
        for name in ("putgd", "putgd-cli"):
            version = subprocess.check_output([out / "bin" / name, "--version"], text=True)
            assert manifest["version"] in version
    for name in ("putgd", "putgd-cli", "putgd-ui", "putgd-record", "putgd-region", "putgd-ocr"):
        program = prefix / "bin" / name
        assert json.loads(subprocess.check_output([program, "--version-json"])) == manifest
        if name in ("putgd", "putgd-record"):
            entry = (out / f"share/applications/{name}.desktop").read_text()
            assert f"Exec={program}" in entry.splitlines()
            with program.open("rb") as binary:
                assert binary.read(4) == b"\x7fELF"
    ocr = prefix / "bin/putgd-ocr"
    subprocess.run([ocr, "--verify-model"], check=True)
    probe = subprocess.run([ocr, "--ort-probe"], capture_output=True)
    result = json.loads(probe.stdout)
    # Some build kernels lack Landlock. The desktop check requires it.
    if result.get("error") != "helper_sandbox_unavailable":
        probe.check_returncode()
        assert result["available"] and result["bundled"], result
    # Bun's executable includes the bundled program. Changing its interpreter
    # would invalidate the source catalog and the resident's runtime check.
    proton = prefix / "libexec/putgd/proton"
    binary = proton / "putgd-proton-runtime"
    catalog = json.loads((prefix / "share/doc/putgd/proton/SOURCES.json").read_text())
    with binary.open("rb") as stream:
        assert hashlib.file_digest(stream, "sha256").hexdigest() == catalog["helperSha256"]
    runtime = json.loads(subprocess.check_output([loader, binary, "--version"]))
    assert runtime["runtime"] == "putgd-proton-runtime"
    media = json.loads(subprocess.check_output([prefix / "bin/putgd-record", "--capabilities"]))
    for plugin in ("identity", "pipewiresrc", "pulsesrc", "appsrc", "videoconvert", "x264enc"):
        assert media["gstreamer"]["elements"].get(plugin), plugin
    assert "x264enc" not in media["gstreamer"].get("encoderFailures", {})
    assert media["audio"]["microphone"] and media["audio"]["system"]
    assert "mp4" in media["formats"], media["formats"]


if __name__ == "__main__":
    with tempfile.TemporaryDirectory() as home:
        os.environ.update(HOME=home, XDG_RUNTIME_DIR=home, QT_QPA_PLATFORM="offscreen")
        socket = (Path(home) / "putgd/session.sock").resolve()
        if len(bytes(socket)) > 107:
            raise SystemExit(f"Socket path too long: {socket}")
        smoke(Path(sys.argv[1]).resolve(), sys.argv[2])
