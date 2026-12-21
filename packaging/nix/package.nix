{ lib, stdenv, source, sdk, proton, cmake, ninja, pkg-config, python3, wayland-scanner
, qt6, kdePackages, openssl, curl, zlib, libxcb, libxcursor, xcbutilkeysyms
, wayland, wayland-protocols, libxkbcommon, glib, libsecret, tesseract, zxing-cpp
, gst_all_1, pipewire, ffmpeg-full, onnxruntime, protobuf, abseil-cpp, symlinkJoin, systemd
}:

let
  # Keep real ELF names. KWin compares /proc/PID/exe with each desktop Exec,
  # and putgd finds its workers beside itself. A shell wrapper breaks both.
  qtPlugins = symlinkJoin {
    name = "putgd-qt-plugins";
    paths = map (p: "${p}/${qt6.qtbase.qtPluginPrefix}") [
      qt6.qtbase qt6.qtwayland qt6.qtsvg qt6.qtimageformats kdePackages.layer-shell-qt
    ];
  };
  gstPlugins = with gst_all_1; [
    (lib.getLib gstreamer) gst-plugins-base gst-plugins-good gst-plugins-bad gst-plugins-ugly gst-libav pipewire
  ];
in
stdenv.mkDerivation {
  pname = "putgd";
  version = if source ? rev then builtins.substring 0 12 source.rev else "local";
  src = source;

  nativeBuildInputs = [ cmake ninja pkg-config python3 wayland-scanner ];
  buildInputs = [
    sdk curl openssl zlib qt6.qtbase qt6.qtsvg qt6.qtwayland kdePackages.qtkeychain
    kdePackages.layer-shell-qt libxcb libxcursor xcbutilkeysyms wayland wayland-protocols
    libxkbcommon glib tesseract zxing-cpp ffmpeg-full gst_all_1.gstreamer gst_all_1.gst-plugins-base
  ];

  # qt.conf belongs only to these binaries, never in a shared profile's bin.
  dontWrapQtApps = true;
  # CMake hashes the installed S3 module and private SDK libraries.
  dontPatchELF = true;
  dontStrip = true;
  NIX_LDFLAGS = "-rpath ${lib.getLib systemd}/lib -rpath ${lib.getLib libxcursor}/lib";

  configurePhase = ''
    runHook preConfigure
    python3 tools/verify_dependencies.py --vendored-only
    mkdir -p build/dependencies
    ln -s ${proton} build/dependencies/proton-runtime
    cmake --preset release -DBUILD_TESTING=OFF -DPUTGD_SPLIT_DEBUG=OFF \
      -DCMAKE_INSTALL_PREFIX="$out/libexec/putgd" -DCMAKE_INSTALL_LIBDIR=lib \
      -DPUTGD_PACKAGE_TARGET=nix -DPUTGD_UPDATE_CHECK=OFF \
      -DPUTGD_NIX_REVISION=${source.rev or ""} \
      -DAWSSDK_CORE_HEADER_FILE=${sdk}/include/aws/core/Aws.h -DAWSSDK_INSTALL_INCLUDEDIR=include \
      -DPUTGD_AWS_SOURCE_DIR=${sdk.src} -DPUTGD_AWS_RUNTIME_DIR=${sdk}/lib \
      -DPUTGD_OCR_RUNTIME_LIBDIRS=${lib.makeLibraryPath [ protobuf abseil-cpp ]} \
      -DPUTGD_BUNDLE_PROTON=ON -DPUTGD_PROTON_LOADER=${stdenv.cc.bintools.dynamicLinker} \
      -DPUTGD_PROTON_LIBRARY_PATH=${lib.makeLibraryPath [ glib libsecret ]} \
      -DPUTGD_OCR=ON -DPUTGD_RECORDING=ON \
      -DPUTGD_GSTREAMER_PLUGIN_PATH=${lib.makeSearchPath "lib/gstreamer-1.0" gstPlugins}
    runHook postConfigure
  '';

  buildPhase = ''
    runHook preBuild
    nice -n 10 cmake --build --preset release --parallel "$NIX_BUILD_CORES"
    runHook postBuild
  '';

  installPhase = ''
    runHook preInstall
    cmake --install build/release
    prefix="$out/libexec/putgd"
    mkdir -p "$out/bin" "$prefix/share/putgd/tessdata"
    ln -s "$prefix/share" "$out/share"
    for cmd in putgd putgd-cli putgd-launcher; do
      ln -s "$prefix/bin/$cmd" "$out/bin/$cmd"
    done
    printf '[Paths]\nPlugins = %s\n' '${qtPlugins}' > "$prefix/bin/qt.conf"
    # Copy the data into the OCR helper's read-only confinement boundary.
    cp ${tesseract}/share/tessdata/eng.traineddata "$prefix/share/putgd/tessdata/"
    cp -L ${onnxruntime}/lib/libonnxruntime.so.1 "$prefix/lib/putgd/"
    for entry in "$prefix"/share/{kio/servicemenus,nemo/actions,Thunar/sendto,file-manager/actions,contractor,folio/plugins/putgd}/*; do
      substituteInPlace "$entry" --replace-fail /usr/bin/putgd-launcher "$prefix/bin/putgd-launcher"
    done
    runHook postInstall
  '';

  doInstallCheck = true;
  installCheckPhase = ''
    runHook preInstallCheck
    python3 packaging/nix/smoke.py "$out" ${stdenv.cc.bintools.dynamicLinker}
    runHook postInstallCheck
  '';

  meta = {
    description = "Capture and share screenshots and recordings";
    homepage = "https://put.gd";
    license = with lib.licenses; [ mit asl20 gpl3Plus ];
    platforms = [ "x86_64-linux" ];
    mainProgram = "putgd";
  };
}
