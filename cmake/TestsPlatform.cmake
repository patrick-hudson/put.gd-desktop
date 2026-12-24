# Platform safety tests (bounded protocol decoding, callback lifetime, lock-screen refusal) and the version contract.
# Included inside if(BUILD_TESTING) in the top-level CMakeLists.txt.
  if(TARGET putgd_wayland_region)
    add_executable(test_wayland_region_control tests/unit/test_wayland_region_control.cpp)
    target_link_libraries(test_wayland_region_control PRIVATE putgd_wayland_region putgd_session_lock Qt6::Test)
    add_test(NAME wayland_region_control COMMAND test_wayland_region_control)
  endif()
  if(PUTGD_LAYER_SHELL_REGION)
    add_executable(test_wayland_region_overlay tests/unit/test_wayland_region_overlay.cpp)
    target_link_libraries(test_wayland_region_overlay PRIVATE putgd_wayland Qt6::Test)
    add_test(NAME wayland_region_overlay COMMAND test_wayland_region_overlay)
    set_tests_properties(wayland_region_overlay PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen:configfile=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/offscreen-two-monitors.json" TIMEOUT 60)
  endif()
  if(TARGET putgd_x11_core)
    add_executable(test_capture_control tests/integration/test_capture_control.cpp)
    target_link_libraries(test_capture_control PRIVATE putgd_capture_control putgd_x11_native_snapshot Qt6::Test)
    add_test(NAME capture_control_integration COMMAND test_capture_control)
    add_executable(test_capture_helper_fixture tests/fixtures/capture_helper_fixture.cpp)
    target_link_libraries(test_capture_helper_fixture PRIVATE putgd_capture_control putgd_core putgd_build_identity putgd_ui_control)
    add_executable(test_capture_process tests/integration/test_capture_process.cpp)
    target_link_libraries(test_capture_process PRIVATE putgd_x11_core Qt6::Test)
    target_compile_definitions(test_capture_process PRIVATE PUTGD_CAPTURE_FIXTURE="$<TARGET_FILE:test_capture_helper_fixture>")
    add_dependencies(test_capture_process test_capture_helper_fixture)
    putgd_xvfb_display(xvfb)
    add_test(NAME capture_process_integration COMMAND xvfb-run ${xvfb} -s "-screen 0 1280x800x24 -noreset" $<TARGET_FILE:test_capture_process>)
    set_tests_properties(capture_process_integration PROPERTIES ENVIRONMENT "QT_IMAGEIO_MAXALLOC=1;QT_QPA_PLATFORM=xcb;XDG_SESSION_TYPE=x11;WAYLAND_DISPLAY=" TIMEOUT 90)
  endif()
  add_test(NAME version_contract COMMAND "${CMAKE_COMMAND}"
    "-DREPO_ROOT=${CMAKE_CURRENT_SOURCE_DIR}"
    "-DTEST_ROOT=${CMAKE_CURRENT_BINARY_DIR}/Testing/version-contract-$<CONFIG>"
    -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/cmake/version_contract.cmake")
  set_tests_properties(version_contract PROPERTIES TIMEOUT 90)
  if(TARGET putgd_hyprland_ipc)
    add_executable(test_hyprland_activation tests/unit/test_hyprland_activation.cpp)
    target_link_libraries(test_hyprland_activation PRIVATE putgd_visual Qt6::Test)
    add_test(NAME hyprland_activation_contract COMMAND test_hyprland_activation)
    set_tests_properties(hyprland_activation_contract PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)
  endif()
  if(TARGET putgd_hyprland)
    pkg_check_modules(PUTGD_WAYLAND_SERVER REQUIRED IMPORTED_TARGET wayland-server)
    set(hyprland_shortcuts_xml "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/wayland/protocols/hyprland-global-shortcuts-v1.xml")
    add_custom_command(OUTPUT "${protocol_dir}/hyprland-global-shortcuts-v1-server-protocol.h"
      COMMAND "${PUTGD_WAYLAND_SCANNER}" server-header "${hyprland_shortcuts_xml}" "${protocol_dir}/hyprland-global-shortcuts-v1-server-protocol.h"
      DEPENDS "${hyprland_shortcuts_xml}" VERBATIM)
    add_executable(test_hyprland_shortcuts tests/unit/test_hyprland_shortcuts.cpp
      "${protocol_dir}/hyprland-global-shortcuts-v1-server-protocol.h")
    target_include_directories(test_hyprland_shortcuts PRIVATE src tests "${protocol_dir}")
    target_link_libraries(test_hyprland_shortcuts PRIVATE putgd_hyprland Qt6::Test PkgConfig::PUTGD_WAYLAND_SERVER Threads::Threads)
    add_test(NAME hyprland_shortcuts_contract COMMAND test_hyprland_shortcuts)
    set_tests_properties(hyprland_shortcuts_contract PROPERTIES TIMEOUT 120)
  endif()
# A window that changes its size while it is copied, against a small compositor in the test itself.
if(BUILD_TESTING AND TARGET putgd_wayland)
  pkg_check_modules(PUTGD_WAYLAND_SERVER REQUIRED IMPORTED_TARGET wayland-server)
  set(putgd_capture_server_headers)
  foreach(protocol_name ext-image-copy-capture-v1 ext-image-capture-source-v1 wlr-screencopy-unstable-v1)
    set(protocol_xml "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/wayland/protocols/${protocol_name}.xml")
    add_custom_command(OUTPUT "${protocol_dir}/${protocol_name}-server-protocol.h"
      COMMAND "${PUTGD_WAYLAND_SCANNER}" server-header "${protocol_xml}" "${protocol_dir}/${protocol_name}-server-protocol.h"
      DEPENDS "${protocol_xml}" VERBATIM)
    list(APPEND putgd_capture_server_headers "${protocol_dir}/${protocol_name}-server-protocol.h")
  endforeach()
  add_executable(test_image_copy_capture tests/integration/test_image_copy_capture.cpp ${putgd_capture_server_headers})
  target_include_directories(test_image_copy_capture PRIVATE src tests "${protocol_dir}")
  target_link_libraries(test_image_copy_capture PRIVATE putgd_wayland Qt6::Test PkgConfig::PUTGD_WAYLAND_SERVER Threads::Threads)
  add_test(NAME image_copy_capture_contract COMMAND test_image_copy_capture)
  set_tests_properties(image_copy_capture_contract PROPERTIES TIMEOUT 60)
  # An area recording on Hyprland copies its area alone (#3505), against a compositor of the test's own too.
  if(TARGET putgd_record_session)
    add_executable(test_recording_area_copy tests/integration/test_recording_area_copy.cpp ${putgd_capture_server_headers})
    target_include_directories(test_recording_area_copy PRIVATE src tests "${protocol_dir}")
    target_link_libraries(test_recording_area_copy PRIVATE putgd_record_session Qt6::Test PkgConfig::PUTGD_WAYLAND_SERVER Threads::Threads)
    add_test(NAME recording_area_copy_contract COMMAND test_recording_area_copy)
    set_tests_properties(recording_area_copy_contract PROPERTIES TIMEOUT 60)
  endif()
endif()
# The Budgie adapter's lock-screen refusal against a real headless labwc (#1275, #1385).
# Skips where labwc is not installed; the Ubuntu 26.04 CI leg has it.
if(BUILD_TESTING AND TARGET putgd_budgie)
  set(session_lock_xml "${PUTGD_WAYLAND_PROTOCOLS_DIR}/staging/ext-session-lock/ext-session-lock-v1.xml")
  add_custom_command(OUTPUT "${protocol_dir}/ext-session-lock-v1-client-protocol.h" "${protocol_dir}/ext-session-lock-v1-protocol.c"
    COMMAND "${PUTGD_WAYLAND_SCANNER}" client-header "${session_lock_xml}" "${protocol_dir}/ext-session-lock-v1-client-protocol.h"
    COMMAND "${PUTGD_WAYLAND_SCANNER}" private-code "${session_lock_xml}" "${protocol_dir}/ext-session-lock-v1-protocol.c"
    DEPENDS "${session_lock_xml}" VERBATIM)
  add_executable(putgd-session-lock-fixture tests/fixtures/session_lock.c
    "${protocol_dir}/ext-session-lock-v1-client-protocol.h" "${protocol_dir}/ext-session-lock-v1-protocol.c")
  target_include_directories(putgd-session-lock-fixture PRIVATE "${protocol_dir}")
  target_link_libraries(putgd-session-lock-fixture PRIVATE PkgConfig::PUTGD_WAYLAND)
  add_executable(test_budgie_labwc tests/integration/test_budgie_labwc.cpp src/platform/wayland/VirtualPointer.cpp)
  add_executable(putgd-title-window-fixture tests/fixtures/title_window.cpp)
  target_link_libraries(putgd-title-window-fixture PRIVATE putgd_build_options Qt6::Gui)
  add_dependencies(test_budgie_labwc putgd-session-lock-fixture putgd-title-window-fixture)
  target_include_directories(test_budgie_labwc PRIVATE src "${protocol_dir}")
  target_link_libraries(test_budgie_labwc PRIVATE putgd_budgie Qt6::Test PkgConfig::PUTGD_WAYLAND)
  add_test(NAME budgie_labwc_integration COMMAND dbus-run-session -- $<TARGET_FILE:test_budgie_labwc>)
  # A whole-suite skip (labwc missing or too old) shows as Skipped, not Passed.
  set_tests_properties(budgie_labwc_integration PROPERTIES TIMEOUT 120 SKIP_REGULAR_EXPRESSION "SKIP +: [A-Za-z_]+::initTestCase\\(\\)")
  # A minimised window comes back when put.gd is asked for it, on a real headless labwc (#3570).
  add_executable(test_minimized_window tests/integration/test_minimized_window.cpp)
  target_link_libraries(test_minimized_window PRIVATE putgd_visual putgd_wayland Qt6::Test)
  add_test(NAME minimized_window_labwc COMMAND test_minimized_window)
  set_tests_properties(minimized_window_labwc PROPERTIES TIMEOUT 60 SKIP_REGULAR_EXPRESSION "SKIP: ")
  # A field in Settings that waits for a new chord loses no hotkey (#3389); the test brings its own gsettings.
  add_executable(test_budgie_hotkeys tests/integration/test_budgie_hotkeys.cpp)
  target_link_libraries(test_budgie_hotkeys PRIVATE putgd_budgie Qt6::Test)
  target_compile_definitions(test_budgie_hotkeys PRIVATE PUTGD_BUDGIE_GSETTINGS="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/budgie_gsettings.sh")
  add_test(NAME budgie_hotkeys_contract COMMAND test_budgie_hotkeys)
  set_tests_properties(budgie_hotkeys_contract PROPERTIES TIMEOUT 60)
endif()
