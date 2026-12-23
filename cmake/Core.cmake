# The log, core and credential libraries, and which package a build is for.
# The persistent log (#74): Qt Core only, so every helper supervisor can link it.
add_library(putgd_log STATIC src/core/Log.cpp src/core/RunMarker.cpp src/core/CrashRecord.cpp)
set_target_properties(putgd_log PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(putgd_log PUBLIC src)
target_link_libraries(putgd_log PUBLIC Qt6::Core putgd_build_options putgd_strings)
# The text-job contract (#1428): Qt Core only, so the putgd-ocr helper links it
# without putgd_core, which brings Qt GUI and Qt SQL.
add_library(putgd_text_protocol STATIC src/core/TextJobProtocol.cpp)
set_target_properties(putgd_text_protocol PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(putgd_text_protocol PUBLIC src)
target_link_libraries(putgd_text_protocol PUBLIC Qt6::Core putgd_build_options putgd_strings)
# The child half of that contract: the handshake and the two memfds for one job.
# putgd-ocr and the test fixture helper link it; it runs no engine.
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_library(putgd_text_child STATIC src/ocr/TextJobChild.cpp)
  target_link_libraries(putgd_text_child PUBLIC putgd_text_protocol putgd_ui_control putgd_build_identity)
endif()
# Capture style data and geometry (#1893): Qt Core only, shared by the resident
# (validation) and putgd-ui's editor and image job (drawing, in putgd_editor).
add_library(putgd_capture_style STATIC src/core/CaptureStyle.cpp)
set_target_properties(putgd_capture_style PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(putgd_capture_style PUBLIC src)
target_link_libraries(putgd_capture_style PUBLIC Qt6::Core putgd_build_options putgd_strings)
# Drawing it: Qt GUI painting and the backdrop picture's decoding, linked only by putgd-ui
# (the editor, Settings and the image-job child), never by the resident.
add_library(putgd_capture_style_render STATIC src/core/CaptureStyleRender.cpp)
target_include_directories(putgd_capture_style_render PUBLIC src)
target_link_libraries(putgd_capture_style_render PUBLIC putgd_capture_style Qt6::Gui putgd_build_options)
add_library(putgd_core STATIC src/core/Settings.cpp src/core/SensitiveText.cpp src/core/DestinationCheck.cpp src/core/CommandText.cpp src/core/SettingsService.cpp src/core/ImagePages.cpp
  src/platform/Geometry.cpp
  src/core/ClipboardPayload.cpp src/core/ArtifactStore.cpp src/core/ImageJob.cpp src/core/PosterJob.cpp src/core/TextJob.cpp src/core/SpellingLine.cpp src/core/PaddleModel.cpp src/core/LocalArchive.cpp src/core/EncryptJob.cpp
  src/core/UploadNaming.cpp src/core/StorageReceipt.cpp src/core/StorageProvider.cpp src/core/LinkFormat.cpp
  src/core/Shorteners.cpp src/core/Operation.cpp src/core/HistoryStore.cpp src/core/SanitizedPng.cpp src/core/EditorJob.cpp src/core/HelperFiles.cpp src/core/RecordingModel.cpp src/core/KeptSpans.cpp
  src/core/ReleaseLink.cpp src/core/Update.cpp src/core/VersionCount.cpp src/core/SystemUpdates.cpp src/core/Distribution.cpp src/core/ZipWriter.cpp src/core/FolderZip.cpp
  src/core/HostEnvironment.cpp src/core/QrImage.cpp src/core/qrcodegen/qrcodegen.cpp)
set_target_properties(putgd_core PROPERTIES POSITION_INDEPENDENT_CODE ON)
# Nayuki's QR Code generator v1.8.0 (MIT), vendored unmodified for History's
# Show QR code (#1428): the resident and putgd-ui share it through this library.
set_source_files_properties(src/core/qrcodegen/qrcodegen.cpp PROPERTIES COMPILE_OPTIONS "-w")
# Which published package this build becomes, and whether it may check for a
# newer version once a day (#293). The package jobs set the target; a build
# without one (development, source archive) never checks. A distribution
# packaging put.gd itself sets PUTGD_UPDATE_CHECK=OFF.
set(putgd_package_targets ubuntu24.04 ubuntu26.04 debian13 fedora44 fedora45 archlinux appimage nix)
set(PUTGD_PACKAGE_TARGET "" CACHE STRING "Published package this build is for: ${putgd_package_targets}, or empty")
set_property(CACHE PUTGD_PACKAGE_TARGET PROPERTY STRINGS "" ${putgd_package_targets})
option(PUTGD_UPDATE_CHECK "Let tagged package builds check app.put.gd once a day for a newer version" ON)
# Tagged DEB/RPM builds add this signed apt/dnf repository (packaging/linux);
# the app recognises a system that updates from it. Lab builds point it elsewhere.
set(PUTGD_PACKAGE_REPOSITORY_URL "https://pkg.put.gd" CACHE STRING "Base URL of the apt/dnf repositories tagged packages add")
if(NOT PUTGD_PACKAGE_REPOSITORY_URL MATCHES "^https://[a-z0-9.-]+(/[a-z0-9._-]+)*$")
  message(FATAL_ERROR "PUTGD_PACKAGE_REPOSITORY_URL must be an https URL without a trailing slash")
endif()
if(NOT PUTGD_PACKAGE_TARGET STREQUAL "" AND NOT PUTGD_PACKAGE_TARGET IN_LIST putgd_package_targets)
  message(FATAL_ERROR "PUTGD_PACKAGE_TARGET must be one of ${putgd_package_targets}, or empty")
endif()
if(PUTGD_PACKAGE_TARGET STREQUAL "nix")
  set(PUTGD_UPDATE_CHECK OFF)
endif()
if(PUTGD_UPDATE_CHECK)
  set(putgd_update_check_built 1)
else()
  set(putgd_update_check_built 0)
endif()
# The anonymous version count (app.put.gd/versions): tagged package builds
# send their version once a day unless the user turns it off. A build that may
# not check for updates never sends it either.
option(PUTGD_VERSION_COUNT "Let tagged package builds send app.put.gd an anonymous version count once a day" ON)
if(PUTGD_UPDATE_CHECK AND PUTGD_VERSION_COUNT)
  set(putgd_version_count_built 1)
else()
  set(putgd_version_count_built 0)
endif()
set_source_files_properties(src/core/PaddleModel.cpp PROPERTIES COMPILE_DEFINITIONS "PUTGD_INSTALL_LIBDIR=\"${CMAKE_INSTALL_LIBDIR}\"")
set_source_files_properties(src/core/Distribution.cpp PROPERTIES COMPILE_DEFINITIONS
  "PUTGD_PACKAGE_TARGET_NAME=\"${PUTGD_PACKAGE_TARGET}\";PUTGD_UPDATE_CHECK_BUILT=${putgd_update_check_built};PUTGD_VERSION_COUNT_BUILT=${putgd_version_count_built};PUTGD_PACKAGE_REPOSITORY=\"${PUTGD_PACKAGE_REPOSITORY_URL}\"")
target_include_directories(putgd_core PUBLIC src)
target_link_libraries(putgd_core PUBLIC putgd_build_options putgd_build_identity putgd_log putgd_strings putgd_text_protocol putgd_capture_style Qt6::Core Qt6::Gui Qt6::Sql PRIVATE putgd_ui_control)
# The streaming folder zip writer (#1105) deflates through zlib directly.
find_package(ZLIB REQUIRED)
target_link_libraries(putgd_core PRIVATE ZLIB::ZLIB)

add_library(putgd_keyring_state STATIC src/secrets/KeyringState.cpp)
target_link_libraries(putgd_keyring_state PUBLIC putgd_core PRIVATE Qt6::DBus)
add_library(putgd_credentials STATIC src/secrets/CredentialStore.cpp)
target_link_libraries(putgd_credentials PUBLIC putgd_core PRIVATE putgd_keyring_state qt6keychain ${CMAKE_DL_LIBS})
