"""Extracted native-package checks; actual ELF/desktop validation is separate."""
import gzip
import json
import re
from pathlib import Path
import sys
import tempfile
import unittest
from unittest.mock import patch

REPO = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(REPO / "tools/releases"))
import audit_native as audit
import native

class NativeInventoryTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="pgpkg-")
        self.addCleanup(self.tmp.cleanup)
        self.root = Path(self.tmp.name)
        self.manifest = {"version": "0.1.2-rc.1", "gitCommit": "a" * 40, "dirty": False}
        self.write("usr/share/putgd/build-info.json", json.dumps(self.manifest))
        self.write("usr/share/putgd/dependency-lock.json", "{}")
        self.write("usr/share/putgd/strings/en.cat", "PUTGDSTR")
        self.write("usr/share/doc/putgd/LICENSE", "MIT License\nCopyright (c) 2026 Patrick Hudson")
        for license_name in audit.SDK_LICENSES:
            self.write("usr/share/doc/putgd/" + license_name, "license")
        self.write("usr/share/doc/putgd/runtime-notices.txt", "notice")
        self.write("usr/share/doc/putgd/qrcodegen-LICENSE", "MIT notice")
        self.write("usr/share/doc/putgd/onnxruntime-LICENSE", "MIT notice")
        self.write("usr/share/doc/putgd/scroll-tracker-LICENSE", "MIT notice")
        self.write("usr/share/doc/putgd/copyright", "Format: https://www.debian.org/doc/packaging-manuals/copyright-format/1.0/\n")
        path = self.root / "usr/share/doc/putgd/changelog.gz"
        path.write_bytes(gzip.compress(b"putgd (0.1.2-rc.1) unstable; urgency=medium\n"))
        self.write("usr/share/doc/putgd/wayland-ext-data-control-v1.xml", "protocol")
        self.write("usr/share/doc/putgd/wayland-wlr-data-control-unstable-v1.xml", "protocol")
        for name in ("ext-image-copy-capture-v1", "ext-image-capture-source-v1", "ext-foreign-toplevel-list-v1",
                     "wlr-foreign-toplevel-management-unstable-v1", "hyprland-global-shortcuts-v1",
                     "hyprland-toplevel-mapping-v1", "wlr-layer-shell-unstable-v1",
                     # The scrolling capture's input protocols (#1376).
                     "wlr-virtual-pointer-unstable-v1", "fake-input"):
            self.write(f"usr/share/doc/putgd/wayland-{name}.xml", "protocol")
        for asset in audit.DESKTOP_ASSETS:
            self.write("usr/" + asset, "asset")
        for name in audit.PROGRAMS:
            self.write("usr/bin/" + name, "binary", 0o755)
        # ssh's askpass for the SFTP destination (#1871): shipped, C library only, not a Qt program.
        self.write("usr/bin/putgd-sftp-askpass", "binary", 0o755)
        self.write("usr/lib64/putgd/libaws-c-common.so", "SDK")
        self.write("usr/lib64/putgd/libputgd-s3.so", "module")
        runtime = {"libraries": [{"file": "libaws-c-common.so", "sha256": audit.sha256(self.root / "usr/lib64/putgd/libaws-c-common.so")}],
                   "module": {"file": "libputgd-s3.so", "contractVersion": 2, "buildIdentity": "b" * 64,
                              "sha256": audit.sha256(self.root / "usr/lib64/putgd/libputgd-s3.so")}}
        self.write("usr/share/putgd/aws-runtime-manifest.json", json.dumps(runtime))

    def write(self, name, data, mode=0o644):
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(data)
        path.chmod(mode)
        return path

    def test_ocr_helper_cannot_be_omitted(self):
        (self.root / "usr/bin/putgd-ocr").unlink()
        with self.assertRaisesRegex(ValueError, "Required release file.*putgd-ocr"):
            audit.validate_inventory(self.root, self.manifest)

    def test_ocr_libraries_stay_out_of_resident(self):
        for soname in ("libtesseract.so.5", "liblept.so.6", "libZXing.so.3", "libonnxruntime.so.1"):
            def commands(argv, *, env=None):
                if argv[:2] == ["readelf", "-d"] and argv[2].endswith("usr/bin/putgd"):
                    return f"(NEEDED) [{soname}]"
                return self.commands(argv, env=env)
            with self.subTest(soname=soname), patch.object(audit, "command", side_effect=commands):
                with self.assertRaisesRegex(ValueError, "OCR dependency isolation"):
                    audit.audit_tree(self.root, self.manifest)

    def test_onnxruntime_must_not_be_direct_needed_of_ocr_helper(self):
        def commands(argv, *, env=None):
            if argv[:2] == ["readelf", "-d"] and argv[2].endswith("usr/bin/putgd-ocr"):
                return "(NEEDED) [libonnxruntime.so.1]"
            return self.commands(argv, env=env)
        with patch.object(audit, "command", side_effect=commands):
            with self.assertRaisesRegex(ValueError, "OCR dependency isolation.*putgd-ocr.*libonnxruntime"):
                audit.audit_tree(self.root, self.manifest)

    def test_bundled_onnxruntime_manifest_is_verified(self):
        self.write("usr/lib64/putgd/libonnxruntime.so.1", "ort-runtime")
        self.write("usr/share/doc/putgd/onnxruntime-ThirdPartyNotices.txt", "third-party notices")
        ort = {"schemaVersion": 1, "release": "1.23.2", "commit": "a" * 40,
               "repository": "https://salsa.debian.org/deeplearning-team/onnxruntime.git",
               "apiVersion": 21, "file": "libonnxruntime.so.1",
               "sha256": audit.sha256(self.root / "usr/lib64/putgd/libonnxruntime.so.1")}
        self.write("usr/share/putgd/ort-runtime-manifest.json", json.dumps(ort))
        result = audit.validate_inventory(self.root, self.manifest, require_ort=True, expected_ort_manifest=ort)
        self.assertEqual(result["onnxRuntime"], ort)

        # audit_tree must probe putgd-ocr --ort-probe with an empty environment
        # and require it to load the exact extracted private runtime library.
        seen_probe_env = []
        expected_lib = str((self.root / "usr/lib64/putgd/libonnxruntime.so.1").resolve())
        def commands(argv, *, env=None):
            if argv[1:] == ["--ort-probe"]:
                seen_probe_env.append(env)
                return json.dumps({"available": True, "version": "1.23.2", "library": expected_lib, "error": ""})
            return self.commands(argv, env=env)
        with patch.object(audit, "command", side_effect=commands):
            tree_result = audit.audit_tree(self.root, self.manifest, require_ort=True, expected_ort_manifest=ort)
        self.assertEqual(seen_probe_env, [{}])
        self.assertEqual(tree_result["onnxRuntimeProbe"]["library"], expected_lib)

        def wrong_lib_commands(argv, *, env=None):
            if argv[1:] == ["--ort-probe"]:
                return json.dumps({"available": True, "version": "1.23.2", "library": "/usr/lib/libonnxruntime.so.1", "error": ""})
            return self.commands(argv, env=env)
        with patch.object(audit, "command", side_effect=wrong_lib_commands):
            with self.assertRaisesRegex(ValueError, "Bundled ONNX Runtime probe mismatch"):
                audit.audit_tree(self.root, self.manifest, require_ort=True, expected_ort_manifest=ort)

        self.write("usr/lib64/putgd/libonnxruntime.so.1", "tampered")
        with self.assertRaisesRegex(ValueError, "Runtime digest mismatch: libonnxruntime.so.1"):
            audit.validate_inventory(self.root, self.manifest, require_ort=True)

    def test_valid_native_inventory(self):
        result = audit.validate_inventory(self.root, self.manifest)
        self.assertEqual(result["manifest"], self.manifest)
        self.assertEqual(result["privateLibraryDirectory"], "usr/lib64/putgd")

    def test_previous_s3_contract_is_rejected(self):
        path = self.root / "usr/share/putgd/aws-runtime-manifest.json"
        runtime = json.loads(path.read_text())
        runtime["module"]["contractVersion"] = 1
        path.write_text(json.dumps(runtime))
        with self.assertRaisesRegex(ValueError, "Incomplete AWS runtime/module manifest"):
            audit.validate_inventory(self.root, self.manifest)

    def test_release_excludes_credentials_and_fixtures(self):
        for name in ("usr/share/putgd/credentials.txt", "usr/bin/putgd-desktop-fixture", "usr/bin/putgd-view-bench"):
            with self.subTest(name=name):
                path = self.write(name, "synthetic", 0o755)
                with self.assertRaisesRegex(ValueError, "Forbidden release file"):
                    audit.validate_inventory(self.root, self.manifest)
                path.unlink()

    def test_runtime_digest_detects_package_postprocessing(self):
        self.write("usr/lib64/putgd/libputgd-s3.so", "stripped module")
        with self.assertRaisesRegex(ValueError, "Runtime digest mismatch"):
            audit.validate_inventory(self.root, self.manifest)

    def test_helpers_must_be_executable(self):
        (self.root / "usr/bin/putgd-s3-worker").chmod(0o644)
        with self.assertRaisesRegex(ValueError, "Executable mode"):
            audit.validate_inventory(self.root, self.manifest)

    def test_required_license_missing(self):
        (self.root / "usr/share/doc/putgd/LICENSE").unlink()
        with self.assertRaisesRegex(ValueError, "Required release file"):
            audit.validate_inventory(self.root, self.manifest)

    def test_distro_qt_cannot_be_bundled(self):
        self.write("usr/lib64/putgd/libQt6Core.so.6", "Qt")
        with self.assertRaisesRegex(ValueError, "Bundled Qt"):
            audit.validate_inventory(self.root, self.manifest)

    def test_expected_manifest_must_match_extracted_package(self):
        with self.assertRaisesRegex(ValueError, "Build manifest mismatch"):
            audit.validate_inventory(self.root, {**self.manifest, "gitCommit": "c" * 40})

    def test_kde_helper_required_when_build_declares_it(self):
        with self.assertRaisesRegex(ValueError, "Required release file"):
            audit.validate_inventory(self.root, self.manifest, require_kde=True)

    def commands(self, argv, *, env=None):
        if argv[:2] == ["readelf", "--dyn-syms"]:
            return ("     5: 0000000000000000     0 FUNC    GLOBAL DEFAULT  UND pthread_create@GLIBC_2.34 (2)\n"
                    "    42: 00000000000109ee   180 FUNC    GLOBAL DEFAULT   16 pthread_create")
        if argv[:2] == ["readelf", "-hW"]:
            return "Type: DYN (Position-Independent Executable file)"
        if argv[:2] == ["readelf", "-lW"]:
            return "GNU_RELRO"
        if argv[:2] == ["readelf", "-dW"]:
            return "(FLAGS) BIND_NOW"
        if argv[0] == "readelf":
            return " 0x000000000000000f (RPATH) Library rpath: [$ORIGIN]"
        if argv[0] == "ldd":
            return "libc.so.6 => /lib/libc.so.6 (0x1234)"
        if argv[1] == "--version-json":
            return json.dumps(self.manifest)
        if argv[1] == "--update-info":
            return json.dumps({"packageTarget": "debian13", "supported": False, "reason": "development_build"})
        return Path(argv[0]).name + " " + self.manifest["version"]

    def with_keeper(self, mode=0o755):
        self.write("usr/bin/putgd-region", "binary", 0o755)
        self.write("usr/bin/putgd-clipboard-keeper", "binary", mode)

    def test_clipboard_keeper_required_with_the_wayland_helpers(self):
        self.write("usr/bin/putgd-region", "binary", 0o755)
        with self.assertRaisesRegex(ValueError, "Required release file.*putgd-clipboard-keeper"):
            audit.validate_inventory(self.root, self.manifest)

    def test_clipboard_keeper_must_be_executable(self):
        self.with_keeper(0o644)
        with self.assertRaisesRegex(ValueError, "Executable mode must be 0755: putgd-clipboard-keeper"):
            audit.validate_inventory(self.root, self.manifest)

    def test_clipboard_keeper_is_hardened_and_resolves(self):
        self.with_keeper()
        for option, output, error in (("-hW", "Type: EXEC", "not PIE"), ("-lW", "", "full RELRO")):
            def commands(argv, *, env=None):
                if argv[:2] == ["readelf", option] and argv[2].endswith("putgd-clipboard-keeper"):
                    return output
                return self.commands(argv, env=env)
            with self.subTest(option=option), patch.object(audit, "command", side_effect=commands):
                with self.assertRaisesRegex(ValueError, error + ".*putgd-clipboard-keeper"):
                    audit.audit_tree(self.root, self.manifest)
        def unresolved(argv, *, env=None):
            if argv[0] == "ldd" and argv[1].endswith("putgd-clipboard-keeper"):
                return "\tlibwayland-client.so.0 => not found"
            return self.commands(argv, env=env)
        with patch.object(audit, "command", side_effect=unresolved):
            with self.assertRaisesRegex(ValueError, "Unresolved native dependency: putgd-clipboard-keeper"):
                audit.audit_tree(self.root, self.manifest)

    def test_non_pie_or_partial_relro_is_rejected(self):
        for option, output, error in (("-hW", "Type: EXEC", "not PIE"),
                                      ("-lW", "LOAD", "full RELRO"),
                                      ("-dW", "NEEDED", "full RELRO")):
            def commands(argv, *, env=None):
                if argv[:2] == ["readelf", option]:
                    return output
                return self.commands(argv, env=env)
            with self.subTest(option=option), patch.object(audit, "command", side_effect=commands):
                with self.assertRaisesRegex(ValueError, error):
                    audit.audit_tree(self.root, self.manifest)

    def test_resident_must_not_link_networking_or_tls(self):
        # Gate C of the acceptance matrix (#1149): the resident maps no
        # QtNetwork or OpenSSL at idle, so neither may be a direct dependency.
        for soname in ("libQt6Network.so.6", "libssl.so.3", "libcrypto.so.3", "libgtk-3.so.0"):
            def commands(argv, *, env=None):
                if argv[:2] == ["readelf", "-d"] and argv[2].endswith("usr/bin/putgd"):
                    return f" 0x0000000000000001 (NEEDED) Shared library: [{soname}]\n 0x000000000000000f (RPATH) Library rpath: [$ORIGIN]"
                return self.commands(argv, env=env)
            with self.subTest(soname=soname), patch.object(audit, "command", side_effect=commands):
                with self.assertRaisesRegex(ValueError, "gate C forbids: " + re.escape(soname)):
                    audit.audit_tree(self.root, self.manifest)

    def test_interface_helper_must_not_link_qtnetwork(self):
        # putgd-ui speaks to the resident over a native Unix socket (#1161).
        def commands(argv, *, env=None):
            if argv[:2] == ["readelf", "-d"] and argv[2].endswith("usr/bin/putgd-ui"):
                return " 0x0000000000000001 (NEEDED) Shared library: [libQt6Network.so.6]\n 0x000000000000000f (RPATH) Library rpath: [$ORIGIN]"
            return self.commands(argv, env=env)
        with patch.object(audit, "command", side_effect=commands):
            with self.assertRaisesRegex(ValueError, "Interface helper links a networking library: libQt6Network.so.6"):
                audit.audit_tree(self.root, self.manifest)

    def test_workers_may_link_networking(self):
        def commands(argv, *, env=None):
            if argv[:2] == ["readelf", "-d"] and argv[2].endswith("usr/bin/putgd-cli"):
                return " 0x0000000000000001 (NEEDED) Shared library: [libQt6Network.so.6]\n 0x000000000000000f (RPATH) Library rpath: [$ORIGIN]"
            return self.commands(argv, env=env)
        with patch.object(audit, "command", side_effect=commands):
            result = audit.audit_tree(self.root, self.manifest)
        self.assertIn("libQt6Network.so.6", result["elfDependencies"]["usr/bin/putgd-cli"]["needed"])

    def test_full_audit_compares_every_compiled_identity(self):
        with patch.object(audit, "command", side_effect=self.commands):
            result = audit.audit_tree(self.root, self.manifest)
        self.assertEqual(set(result["compiledIdentities"]), set(audit.PROGRAMS) - {"putgd-launcher"})
        self.assertEqual(result["updateCheck"]["packageTarget"], "debian13")

    def test_package_target_must_match_the_package_job(self):
        # #293: a package built without its target would never check for updates.
        with patch.object(audit, "command", side_effect=self.commands):
            audit.audit_tree(self.root, self.manifest, package_target="debian13")
            with self.assertRaisesRegex(ValueError, "Update check package target mismatch"):
                audit.audit_tree(self.root, self.manifest, package_target="fedora44")

    def test_test_only_crash_trigger_rejected(self):
        # Development builds read PUTGD_TEST_CRASH (#124); release builds never contain it.
        self.write("usr/bin/putgd-ui", "binary PUTGD_TEST_CRASH", 0o755)
        with patch.object(audit, "command", side_effect=self.commands):
            with self.assertRaisesRegex(ValueError, "test-only crash trigger: putgd-ui"):
                audit.audit_tree(self.root, self.manifest)

    def test_test_only_hooks_rejected_in_release_binaries(self):
        for hook in audit.FORBIDDEN_TEST_HOOKS:
            with self.subTest(hook=hook.decode()):
                self.write("usr/bin/putgd-ui", f"binary {hook.decode()}", 0o755)
                with self.assertRaisesRegex(ValueError, f"test-only hook {hook.decode()}: putgd-ui"):
                    audit.validate_inventory(self.root, self.manifest)
                self.write("usr/bin/putgd-ui", "binary", 0o755)

    def test_test_only_hooks_rejected_in_keeper_private_module_and_extra_elfs(self):
        # Keeper executable (putgd-sftp-askpass).
        self.write("usr/bin/putgd-sftp-askpass", "binary PUTGD_TEST_CRASH", 0o755)
        with self.assertRaisesRegex(ValueError, "test-only crash trigger: usr/bin/putgd-sftp-askpass"):
            audit.validate_inventory(self.root, self.manifest)
        self.write("usr/bin/putgd-sftp-askpass", "binary PUTGD_VERSION_COUNT_URL", 0o755)
        with self.assertRaisesRegex(ValueError, "test-only hook PUTGD_VERSION_COUNT_URL: usr/bin/putgd-sftp-askpass"):
            audit.validate_inventory(self.root, self.manifest)
        self.write("usr/bin/putgd-sftp-askpass", "binary", 0o755)

        # Private S3 module (with matching runtime manifest digest).
        manifest_path = self.root / "usr/share/putgd/aws-runtime-manifest.json"
        runtime = json.loads(manifest_path.read_text())
        module_path = next(self.root.glob("usr/lib*/**/putgd/" + runtime["module"]["file"]))
        module_rel = str(module_path.relative_to(self.root))
        for marker, pattern in (("PUTGD_TEST_CRASH", "test-only crash trigger"),
                                ("PUTGD_VERSION_COUNT_URL", "test-only hook PUTGD_VERSION_COUNT_URL")):
            self.write(module_rel, f"module {marker}")
            runtime["module"]["sha256"] = audit.sha256(self.root / module_rel)
            manifest_path.write_text(json.dumps(runtime))
            with self.assertRaisesRegex(ValueError, f"{pattern}: {module_rel}"):
                audit.validate_inventory(self.root, self.manifest)
        self.write(module_rel, "module")
        runtime["module"]["sha256"] = audit.sha256(self.root / module_rel)
        manifest_path.write_text(json.dumps(runtime))

        # Any other shipped ELF (such as a file-manager plugin shared library).
        plugin_rel = "usr/lib/nautilus/extensions-4/libputgd-nautilus.so"
        plugin_path = self.root / plugin_rel
        plugin_path.parent.mkdir(parents=True, exist_ok=True)
        plugin_path.write_bytes(b"\x7fELF plugin PUTGD_TEST_FALSE_ALARM_DELAY_MS")
        with self.assertRaisesRegex(ValueError, f"test-only hook PUTGD_TEST_FALSE_ALARM_DELAY_MS: {plugin_rel}"):
            audit.validate_inventory(self.root, self.manifest)
        plugin_path.unlink()

    def test_crash_handled_programs_export_their_thread_wrapper(self):
        # Without it, threads have no alternate signal stack (#156). The CLI has no crash handler.
        def commands(argv, *, env=None):
            if argv[:2] == ["readelf", "--dyn-syms"]:
                if Path(argv[-1]).name == "putgd-cli":
                    raise AssertionError("putgd-cli has no crash handler")
                if Path(argv[-1]).name == "putgd-capture":
                    return "     5: 0000000000000000     0 FUNC    GLOBAL DEFAULT  UND pthread_create@GLIBC_2.34 (2)"
            return self.commands(argv, env=env)
        with patch.object(audit, "command", side_effect=commands):
            with self.assertRaisesRegex(ValueError, "export the crash handler's pthread_create: putgd-capture"):
                audit.audit_tree(self.root, self.manifest)

    def test_mixed_helper_manifest_rejected(self):
        def commands(argv, *, env=None):
            if Path(argv[0]).name == "putgd-ui" and argv[1] == "--version-json":
                return json.dumps({**self.manifest, "gitCommit": "c" * 40})
            return self.commands(argv, env=env)
        with patch.object(audit, "command", side_effect=commands):
            with self.assertRaisesRegex(ValueError, "Compiled build manifest mismatch"):
                audit.audit_tree(self.root, self.manifest)

    def test_sdk_cannot_resolve_from_host(self):
        def commands(argv, *, env=None):
            if argv[0] == "ldd":
                return "libaws-c-common.so => /usr/lib64/libaws-c-common.so (0x1234)"
            return self.commands(argv, env=env)
        with patch.object(audit, "command", side_effect=commands):
            with self.assertRaisesRegex(ValueError, "Private SDK dependency resolved outside package"):
                audit.audit_tree(self.root, self.manifest)

    def test_transitive_module_rpath_required(self):
        def commands(argv, *, env=None):
            if argv[:2] == ["readelf", "-d"]:
                return " 0x000000000000001d (RUNPATH) Library runpath: [$ORIGIN]"
            return self.commands(argv, env=env)
        with patch.object(audit, "command", side_effect=commands):
            with self.assertRaisesRegex(ValueError, r"transitive \$ORIGIN RPATH"):
                audit.audit_tree(self.root, self.manifest)

class RpmLicenseMetadataTests(unittest.TestCase):
    def test_license_flag_and_empty_directory_flags_are_preserved(self):
        def query(argv):
            if "%{FILENAMES}" in argv[3]:
                return "/usr/share/doc/putgd/LICENSE\t100644\troot\troot\tl\t.\n/usr/share/putgd\t40755\troot\troot\t\t."
            return "putgd"
        with patch.object(native, "command", side_effect=query):
            self.assertEqual(native.package_metadata(Path("synthetic.rpm"), "RPM")["format"], "RPM")
        def missing(argv):
            if "%{FILENAMES}" in argv[3]:
                return "/usr/share/doc/putgd/LICENSE\t100644\troot\troot\td\t."
            return "putgd"
        with patch.object(native, "command", side_effect=missing), self.assertRaisesRegex(ValueError, "%license"):
            native.package_metadata(Path("synthetic.rpm"), "RPM")


class RuntimePackageTests(unittest.TestCase):
    """Qt image plugins the distros package apart from Qt GUI (#189)."""
    def test_deb_and_rpm_require_the_webp_plugin_package(self):
        native.require_runtime_packages({"format": "DEB", "requires": "libqt6sql6-sqlite, qt6-qpa-plugins, qt6-wayland, "
                                         "qt6-image-formats-plugins, tesseract-ocr-eng, openssh-client, libc6 (>= 2.38) | libc6-alt"})
        native.require_runtime_packages({"format": "RPM", "requires": ["qt6-qtbase-gui", "qt6-qtimageformats", "tesseract-langpack-eng", "openssh-clients", "libc.so.6()(64bit)"]})

    def test_missing_plugin_package_is_rejected(self):
        with self.assertRaisesRegex(ValueError, "DEB does not require qt6-image-formats-plugins"):
            native.require_runtime_packages({"format": "DEB", "requires": "qt6-qpa-plugins, qt6-image-formats-plugins-extra"})
        with self.assertRaisesRegex(ValueError, "RPM does not require qt6-qtimageformats"):
            native.require_runtime_packages({"format": "RPM", "requires": ["qt6-qtbase-gui"]})

    def test_package_configuration_declares_them(self):
        text = (REPO / "packaging/linux/CMakeLists.txt").read_text()
        for names in native.RUNTIME_PACKAGES.values():
            for name in names:
                self.assertRegex(text, r"CPACK_(DEBIAN_PACKAGE_DEPENDS|RPM_PACKAGE_REQUIRES) \"[^\"]*\b" + name + r"\b")


class RecommendedPackageTests(unittest.TestCase):
    """The script check's language data (#1981): recommended, never required."""
    def test_deb_and_rpm_recommend_the_script_data(self):
        native.require_recommended_packages({"format": "DEB", "recommends": ", ".join(native.RECOMMENDED_PACKAGES["DEB"]) + ", gvfs-fuse"})
        native.require_recommended_packages({"format": "DEB", "recommends": ", ".join(native.RECOMMENDED_PACKAGES["DEB"]) + ", libonnxruntime1.21"}, "debian13")
        native.require_recommended_packages({"format": "DEB", "recommends": ", ".join(native.RECOMMENDED_PACKAGES["DEB"]) + ", libonnxruntime1.23"}, "ubuntu26.04")
        native.require_recommended_packages({"format": "RPM", "recommends": list(native.RECOMMENDED_PACKAGES["RPM"]) + ["gvfs-fuse"]})

    def test_missing_recommendation_is_rejected(self):
        with self.assertRaisesRegex(ValueError, "DEB does not recommend tesseract-ocr-osd"):
            native.require_recommended_packages({"format": "DEB", "recommends": "gvfs-fuse"})
        with self.assertRaisesRegex(ValueError, "DEB does not recommend libonnxruntime1.21"):
            native.require_recommended_packages({"format": "DEB", "recommends": ", ".join(native.RECOMMENDED_PACKAGES["DEB"])}, "debian13")
        with self.assertRaisesRegex(ValueError, "DEB does not recommend libonnxruntime1.23"):
            native.require_recommended_packages({"format": "DEB", "recommends": ", ".join(native.RECOMMENDED_PACKAGES["DEB"])}, "ubuntu26.04")
        with self.assertRaisesRegex(ValueError, "RPM does not recommend onnxruntime"):
            native.require_recommended_packages({"format": "RPM", "recommends": list(native.RECOMMENDED_PACKAGES["RPM"][:-1])})

    def test_package_configuration_declares_them(self):
        text = (REPO / "packaging/linux/CMakeLists.txt").read_text()
        for names in native.RECOMMENDED_PACKAGES.values():
            for name in names:
                self.assertRegex(text, r"CPACK_(DEBIAN|RPM)_PACKAGE_RECOMMENDS \"[^\"]*\b" + name + r"\b")
        for names in native.TARGET_RECOMMENDED_PACKAGES.values():
            for name in names:
                self.assertRegex(text, r"CPACK_DEBIAN_PACKAGE_RECOMMENDS \"[^\"]*\b" + name + r"\b")
        for name in native.SCRIPT_LANGUAGES:
            self.assertIn('"' + name + '"', (REPO / "src/ocr/Script.cpp").read_text())


if __name__ == "__main__":
    unittest.main()
