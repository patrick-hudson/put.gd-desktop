# The UI catalog, the interface benchmarks and the GUI tests.
# Included inside if(BUILD_TESTING) in the top-level CMakeLists.txt.
  # A fixed build identity (tests/gui/catalog_build_identity.cpp) keeps the version in its renders stable.
  add_executable(putgd-ui-catalog tests/gui/ui_catalog.cpp tests/gui/catalog_build_identity.cpp)
  target_include_directories(putgd-ui-catalog PRIVATE tests src)
  target_link_libraries(putgd-ui-catalog PRIVATE putgd_ui_application putgd_editor_window putgd_tray putgd_app putgd_s3 Qt6::Test)
  # The manifest still names the real source build (the surface driver's live
  # gate binds a catalog to one exact commit): read at run time, so renders
  # keep the fixed identity above.
  target_compile_definitions(putgd-ui-catalog PRIVATE PUTGD_SOURCE_BUILD_INFO="${PUTGD_BUILD_IDENTITY_DIR}/build-info.json")
  add_dependencies(putgd-ui-catalog putgd_refresh_build_identity)
  if(TARGET putgd-record)
    # The review window and control bar states (synthetic UI catalog states).
    target_link_libraries(putgd-ui-catalog PRIVATE test_review_window_support Qt6::DBus)
    target_compile_definitions(putgd-ui-catalog PRIVATE PUTGD_CATALOG_REVIEW=1)
  endif()
  # The tray menu Tier 1's lane expects (tests/fixtures/tray/lane-menu.txt, shared with the lab oracle).
  add_executable(test_tray_menu tests/unit/test_tray_menu.cpp)
  target_include_directories(test_tray_menu PRIVATE tests src)
  target_link_libraries(test_tray_menu PRIVATE putgd_tray Qt6::Test)
  target_compile_definitions(test_tray_menu PRIVATE "PUTGD_SOURCE_DIR=\"${CMAKE_CURRENT_SOURCE_DIR}\"")
  add_test(NAME tray_menu_contract COMMAND test_tray_menu)
  # #3761: desktop portal appearance precedes Qt's style hint and follows live portal changes.
  add_executable(test_appearance tests/unit/test_appearance.cpp)
  target_include_directories(test_appearance PRIVATE tests src)
  target_link_libraries(test_appearance PRIVATE putgd_appearance Qt6::Test)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(test_appearance PRIVATE Qt6::DBus)
    add_test(NAME appearance_contract COMMAND dbus-run-session --config-file=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/dbus-session-isolated.conf -- $<TARGET_FILE:test_appearance>)
  else()
    add_test(NAME appearance_contract COMMAND test_appearance)
  endif()
  set_tests_properties(appearance_contract PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen"
    ENVIRONMENT_MODIFICATION "XDG_CURRENT_DESKTOP=unset:;QT_QPA_PLATFORMTHEME=unset:"
    TIMEOUT 30)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # A click on a notification's link carries the desktop's activation token to the portal (#3109).
    add_executable(test_notification_link tests/integration/test_notification_link.cpp)
    target_include_directories(test_notification_link PRIVATE tests src)
    target_link_libraries(test_notification_link PRIVATE putgd_tray putgd_host_open Qt6::Test Qt6::DBus)
    add_test(NAME notification_link_integration COMMAND dbus-run-session --config-file=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/dbus-session-isolated.conf -- $<TARGET_FILE:test_notification_link>)
    set_tests_properties(notification_link_integration PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 30)
    # A recording whose review window the desktop kept behind is announced, with Show (#3156).
    add_executable(test_recording_notice tests/integration/test_recording_notice.cpp)
    target_include_directories(test_recording_notice PRIVATE tests src)
    target_link_libraries(test_recording_notice PRIVATE putgd_tray Qt6::Test Qt6::DBus)
    add_test(NAME recording_notice_integration COMMAND dbus-run-session --config-file=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/dbus-session-isolated.conf -- $<TARGET_FILE:test_recording_notice>)
    set_tests_properties(recording_notice_integration PROPERTIES TIMEOUT 30)
    # A live region chosen from Plasma's tray menu opens its selector before the menu has faded out (#3331).
    add_executable(test_tray_capture tests/integration/test_tray_capture.cpp)
    target_include_directories(test_tray_capture PRIVATE tests src)
    target_link_libraries(test_tray_capture PRIVATE putgd_tray Qt6::Test Qt6::DBus)
    add_test(NAME tray_capture_integration COMMAND dbus-run-session --config-file=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/dbus-session-isolated.conf -- $<TARGET_FILE:test_tray_capture>)
    set_tests_properties(tray_capture_integration PROPERTIES TIMEOUT 30)
  endif()
  # #237: theme switch timing with History (gallery) and Settings open.
  add_executable(putgd-bench-theme-switch tests/performance/bench_theme_switch.cpp)
  target_include_directories(putgd-bench-theme-switch PRIVATE tests src)
  target_link_libraries(putgd-bench-theme-switch PRIVATE putgd_ui_application putgd_app Qt6::Test)
  # History gallery responsiveness with an established synthetic history.
  add_executable(putgd-bench-history-gallery tests/performance/bench_history_gallery.cpp)
  target_include_directories(putgd-bench-history-gallery PRIVATE tests src)
  target_link_libraries(putgd-bench-history-gallery PRIVATE putgd_ui_application putgd_app Qt6::Test)
  # #1064: History list PageDown response over a 10,000-capture history.
  add_executable(putgd-bench-history-scroll tests/performance/bench_history_scroll.cpp)
  target_include_directories(putgd-bench-history-scroll PRIVATE tests src)
  target_link_libraries(putgd-bench-history-scroll PRIVATE putgd_ui_application putgd_app Qt6::Test)
  # #2179: the Share as one page composer.
  add_executable(test_page_composer tests/gui/test_page_composer.cpp)
  target_include_directories(test_page_composer PRIVATE tests src)
  target_link_libraries(test_page_composer PRIVATE putgd_ui Qt6::Test)
  add_test(NAME gui_page_composer COMMAND test_page_composer)
  set_tests_properties(gui_page_composer PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)
  # Randomized interleavings of edits, answers, Share and Discard: typed text never lost, pages only where shown.
  # CI runs every seed that ever failed, nothing random; builders run manual sweeps via PUTGD_INTERLEAVINGS.
  add_executable(test_page_composer_interleavings tests/gui/test_page_composer_interleavings.cpp)
  target_include_directories(test_page_composer_interleavings PRIVATE tests src)
  target_link_libraries(test_page_composer_interleavings PRIVATE putgd_ui Qt6::Test)
  add_test(NAME gui_page_composer_interleavings COMMAND test_page_composer_interleavings -maxwarnings 0)
  set_tests_properties(gui_page_composer_interleavings PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)
  add_executable(test_editor_window tests/gui/test_editor_window.cpp)
  target_link_libraries(test_editor_window PRIVATE putgd_editor_window Qt6::Test)
  add_test(NAME gui_editor_window COMMAND test_editor_window)
  set_tests_properties(gui_editor_window PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)
  add_executable(test_gui_application tests/gui/test_ui_application.cpp)
  target_link_libraries(test_gui_application PRIVATE putgd_ui_application putgd_app Qt6::Test)
  add_test(NAME gui_application COMMAND test_gui_application)
  set_tests_properties(gui_application PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)
  # put.gd's dialogs keep the safe choice on Enter and Escape and draw as put.gd's panel.
  add_executable(test_gui_dialogs tests/gui/test_dialogs.cpp)
  target_include_directories(test_gui_dialogs PRIVATE tests src)
  target_link_libraries(test_gui_dialogs PRIVATE putgd_ui Qt6::Test)
  add_test(NAME gui_dialogs COMMAND test_gui_dialogs)
  # A real desktop's width (1366 px): QMessageBox sizes itself against half the screen.
  set_tests_properties(gui_dialogs PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen:configfile=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/offscreen-one-monitor.json" TIMEOUT 60)
  # #251: the shell running ctest may carry the user's session bus, desktop
  # name and platform theme; without them the desktop's colour scheme cannot decide these results.
  set(putgd_no_desktop_scheme "DBUS_SESSION_BUS_ADDRESS=set:unix:path=/nonexistent/putgd-test-no-session-bus"
    "XDG_CURRENT_DESKTOP=unset:" "QT_QPA_PLATFORMTHEME=unset:")
  set_tests_properties(gui_application PROPERTIES ENVIRONMENT_MODIFICATION "${putgd_no_desktop_scheme}")
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(test_parent_death tests/integration/test_parent_death.cpp)
    target_include_directories(test_parent_death PRIVATE src)
    target_link_libraries(test_parent_death PRIVATE putgd_build_options Qt6::Core Qt6::Test)
    add_test(NAME ui_child_parent_death COMMAND test_parent_death)
    set_tests_properties(ui_child_parent_death PROPERTIES TIMEOUT 10)
  endif()
  add_executable(putgd-preview-walkthrough EXCLUDE_FROM_ALL tests/gui/preview_walkthrough.cpp)
  target_include_directories(putgd-preview-walkthrough PRIVATE tests src)
  target_link_libraries(putgd-preview-walkthrough PRIVATE putgd_ui_application putgd_app Qt6::Test)
