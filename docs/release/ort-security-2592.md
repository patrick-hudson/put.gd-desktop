# ONNX and protobuf findings in the bundled OCR runtime

[Issue #2592](https://github.com/patrick-hudson/put.gd-desktop/issues/2592) covers the AppImage and
Ubuntu 24.04/Mint DEB. Both shipped ONNX Runtime 1.23.2 with ONNX 1.18.0 and protobuf 3.21.12.
The four High findings blocked stable promotion. Grype also reported a Critical finding without
a listed fix. The existing policy reports that case without blocking. No exception was added.

## What ships and what the helper can reach

- **[CVE-2026-27489](https://github.com/onnx/onnx/security/advisories/GHSA-3r9x-f23j-gc73), High.**
  The [fix](https://github.com/onnx/onnx/commit/4755f8053928dce18a61db8fec71b69c74f786cb)
  changes the C++ checker as well as Python. All four libraries contain the external tensor
  checker diagnostics `Data of TensorProto` and `but it is not regular file`. Treat the checker
  as present. The helper checks model sizes and SHA-256 against `src/core/PaddleModelManifest.h`
  and passes verified bytes to `CreateSessionFromArray` in `src/ocr/PaddleEngine.cpp`.
  Recognition takes pixels as input. A path from those pixels to a caller-supplied model was
  not established. Upgrade the checker regardless.
- **[CVE-2026-28500](https://github.com/onnx/onnx/security/advisories/GHSA-hqmj-h5c6-369m), Critical.**
  The advisory concerns bypassing the repository trust prompt in Python’s `onnx.hub.load`
  with `silent=True`. The packages contain no Python ONNX hub. The model downloader uses
  pinned URLs and hashes, and the helper calls the native C API. None of these steps invokes
  the affected trust prompt. This disposition depends on the absence of the Python path,
  independent of whether a scanner lists a fix.
- **[CVE-2026-34445](https://github.com/onnx/onnx/security/advisories/GHSA-538c-55jv-c5g9), High.**
  Python’s `ExternalDataInfo` assigns attributes with `setattr`. The similarly named
  `onnxruntime::ExternalDataInfo` in the ELF is a C++ type. The Python implementation is absent.
- **[CVE-2026-0994](https://github.com/protocolbuffers/protobuf/pull/25239), High.**
  The recursion bug affects Python’s `google.protobuf.json_format.ParseDict` for nested
  `Any` messages. The native protobuf-lite parser has no such Python entry point.
- **[CVE-2024-7254](https://github.com/protocolbuffers/protobuf/commit/cc8b3483a5584b3301e3d43d17eb59704857ffaa), High.**
  The affected Java parsers handle nested groups. Neither distribution ships Java protobuf.
  The build links C++ protobuf-lite.

## Reproducing the baseline

Use the AppImage and Ubuntu 24.04 DEB and their CycloneDX files from
[nightly 8660](https://github.com/patrick-hudson/put.gd-desktop/releases/tag/v26.1213.8660-nightly)
and [PR #2586 run 49423287173](https://github.com/patrick-hudson/put.gd-desktop/actions/runs/49423287173).
Extract with `--appimage-extract` and `dpkg-deb -x`. Check `sha256sum`, `readelf -d` and
`strings` on each `libonnxruntime.so.1`. All four list only the loader, libc, libm, libgcc_s
and libstdc++ as needed libraries. The extracted trees contained no Python source, bytecode,
wheels, Java classes or JARs. The CPU build disables Python.

| Build | Package | SHA-256 of libonnxruntime.so.1 |
| --- | --- | --- |
| 8660 | AppImage | `f8b31db45b4cd135d26b8bd4bdc7a7b85d23e5dc13a8cd35bf2fa0d045027ca8` |
| 8665 | AppImage | `c3b44434a1929efa244c198ca8f32d84a027655c24c49c52a06e1fd7b7818e2f` |
| 8660 and 8665 | Ubuntu 24.04 | `69913d5621e95ddaea190656ac94d40a0862156d128f519f9bcce8f9df7bb071` |

Grype 0.122.1 used database v6.1.10 built 2026-12-14T06:33:18Z (archive SHA-256
`934b2a8d3c38fa469767447e401aecb5860e99f94863c8513a009cea21f63bb1`).
With database updates off, `tools/releases/sbom.py` scanned each SBOM using its declared
distro and classified the matches with `packaging/sbom/policy.json` in stable mode.
All four scans reproduced the five matches above. Only the older AppImage also blocked on
the D-Bus finding tracked in #2519.

## Replacement

[PR #2593](https://github.com/patrick-hudson/put.gd-desktop/pull/2593) pins
[Microsoft ONNX Runtime 1.32.0 and its dependency archives](https://github.com/microsoft/onnxruntime/blob/fab30a46491a40f5e4c968b80e8a59acbbb91b53/cmake/deps.txt).
ONNX 1.23.2 includes canonical path checks. Protobuf release 33.6 identifies its
[C++ runtime as 6.33.6](https://github.com/protocolbuffers/protobuf/blob/v33.6/src/google/protobuf/runtime_version.h).
The helper still requests C API v21 using the vendored 1.23.2 headers. For each new package,
check the source pins and SBOM, repeat the stable scan, run `putgd-ocr --ort-probe` in an empty
environment and verify recognition of a synthetic image with the pinned PaddleOCR model pack.
