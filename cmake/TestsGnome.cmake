# GNOME bridge, extension ownership/lock-screen, and KWin transfer tests.
# Included inside if(BUILD_TESTING) in the top-level CMakeLists.txt.
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(test_gnome_bridge tests/integration/test_gnome_bridge.cpp)
    target_link_libraries(test_gnome_bridge PRIVATE putgd_gnome Qt6::Test)
    add_test(NAME gnome_bridge_contract COMMAND test_gnome_bridge)
    add_executable(test_gnome_upgrade tests/integration/test_gnome_upgrade.cpp)
    target_link_libraries(test_gnome_upgrade PRIVATE putgd_gnome Qt6::Test)
    add_test(NAME gnome_upgrade_integration COMMAND dbus-run-session --config-file=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/dbus-session-isolated.conf -- $<TARGET_FILE:test_gnome_upgrade>)
    # The extension is GJS code: use GNOME's existing runtime on its desktop,
    # never introduce Node.js as a host or guest test dependency.
    find_program(PUTGD_GJS gjs)
    if(PUTGD_GJS)
      add_test(NAME gnome_ui_ownership_contract COMMAND "${PUTGD_GJS}" -m "${PROJECT_SOURCE_DIR}/tests/desktop/test_gnome_ownership.mjs" "${PROJECT_SOURCE_DIR}/integrations/gnome/extension.js" "${putgd_strings_dir}/gnome/strings.js")
      set_tests_properties(gnome_ui_ownership_contract PROPERTIES TIMEOUT 30)
    elseif("$ENV{CI}" STREQUAL "true")
      message(FATAL_ERROR "gjs is not installed, so gnome_ui_ownership_contract would not be registered. CI=true requires it; install gjs.")
    else()
      message(WARNING "gjs is not installed: gnome_ui_ownership_contract is skipped here. Install gjs to run it; the GNOME lab runs it with its native runtime.")
    endif()
    add_executable(test_kwin_transfer tests/integration/test_kwin_transfer.cpp)
    target_link_libraries(test_kwin_transfer PRIVATE putgd_kde Qt6::Test)
    add_test(NAME kwin_transfer_contract COMMAND test_kwin_transfer)
  endif()
