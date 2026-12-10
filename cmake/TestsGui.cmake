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
    target_sources(putgd-ui-catalog PRIVATE src/record/ScrollBar.cpp src/ui/RegionOverlay.cpp src/ui/RegionSelector.h src/record/ReviewWindow.cpp src/record/ReviewPanel.cpp src/record/FilmstripTimeline.cpp src/record/Filmstrip.cpp src/record/Overlays.cpp src/record/BarPlacement.cpp src/record/ClipExporter.cpp src/record/HwDecode.cpp src/record/AvSync.cpp src/record/DebugLog.cpp src/record/record.qrc)
    target_link_libraries(putgd-ui-catalog PRIVATE putgd_fonts putgd_file_dialog Qt6::DBus PkgConfig::PUTGD_AV PkgConfig::PUTGD_XCB)
    target_compile_definitions(putgd-ui-catalog PRIVATE PUTGD_CATALOG_REVIEW=1)
  endif()
  # One complete render feeds the surface map and exact-build nightly admission.
  # Keep this on the Ubuntu 26.04 CI leg; other legs run the GUI tests below.
  option(PUTGD_UI_CATALOG_RENDER "Render the complete UI catalog (Ubuntu 26.04 CI leg)" OFF)
  if(PUTGD_UI_CATALOG_RENDER)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    # #2162: the render runs as parallel shards, each keeping some of the
    # catalog's parts (CatalogShard in tests/gui/ui_catalog.cpp), and
    # ui_catalog_render joins them into the one complete render. Parts in
    # catalog order; balanced from per-capture times on k72 (2026-11-29). about,widths (the
    # window-width renders, two child runs) took 102 s there on 2026-12-02.
    set(putgd_catalog_shards "main-1" "main-2" "main-3" "pages,editor" "review,large-text" "about,widths")
    set(putgd_catalog_shard_dirs)
    set(putgd_catalog_shard 0)
    foreach(parts IN LISTS putgd_catalog_shards)
      math(EXPR putgd_catalog_shard "${putgd_catalog_shard} + 1")
      set(dir "${CMAKE_CURRENT_BINARY_DIR}/ui-catalog/shards/${putgd_catalog_shard}")
      list(APPEND putgd_catalog_shard_dirs "${dir}")
      add_test(NAME ui_catalog_render_${putgd_catalog_shard} COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/ci/check_catalog_render.py"
        --catalog "$<TARGET_FILE:putgd-ui-catalog>" --scheme dark --parts "${parts}" --output "${dir}")
      set_tests_properties(ui_catalog_render_${putgd_catalog_shard} PROPERTIES TIMEOUT 300 FIXTURES_SETUP ui_catalog_shards)
    endforeach()
    add_test(NAME ui_catalog_render COMMAND "${Python3_EXECUTABLE}"
      "${CMAKE_CURRENT_SOURCE_DIR}/tools/ci/check_catalog_render.py"
      --catalog "$<TARGET_FILE:putgd-ui-catalog>" --scheme dark
      --output "${CMAKE_CURRENT_BINARY_DIR}/ui-catalog/dark" --merge ${putgd_catalog_shard_dirs})
    set_tests_properties(ui_catalog_render PROPERTIES TIMEOUT 60 FIXTURES_REQUIRED ui_catalog_shards)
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
  # Pull requests run every seed that ever failed, nothing random. The sweep test (label nightly, which pull-request
  # CI leaves out) runs 2,000 seeds on pushes; builders run 10,000 by hand (PUTGD_INTERLEAVINGS), about seven minutes
  # on aurora-amd.
  add_executable(test_page_composer_interleavings tests/gui/test_page_composer_interleavings.cpp)
  target_include_directories(test_page_composer_interleavings PRIVATE tests src)
  target_link_libraries(test_page_composer_interleavings PRIVATE putgd_ui Qt6::Test)
  add_test(NAME gui_page_composer_interleavings COMMAND test_page_composer_interleavings -maxwarnings 0)
  set_tests_properties(gui_page_composer_interleavings PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)
  add_test(NAME gui_page_composer_interleavings_sweep COMMAND test_page_composer_interleavings -maxwarnings 0)
  set_tests_properties(gui_page_composer_interleavings_sweep PROPERTIES
    ENVIRONMENT "QT_QPA_PLATFORM=offscreen;PUTGD_INTERLEAVINGS=2000;QTEST_FUNCTION_TIMEOUT=1800000" TIMEOUT 1800 LABELS nightly)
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
  # Its wide heading is measured at text scale 1, whatever the shell or the system font says.
  set_tests_properties(gui_dialogs PROPERTIES ENVIRONMENT_MODIFICATION "PUTGD_TEXT_SCALE=set:1")
  # Contrast ratios in both schemes. Labelled `nightly`: CI's pull request test
  # step excludes the label, so it runs on pushes to nightly only.
  add_executable(test_gui_theme tests/gui/test_theme.cpp)
  target_link_libraries(test_gui_theme PRIVATE putgd_ui Qt6::Test)
  add_test(NAME gui_theme_contrast COMMAND test_gui_theme)
  set_tests_properties(gui_theme_contrast PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60 LABELS nightly)
  # #251: the shell running ctest may carry the user's session bus, desktop
  # name and platform theme; without them the desktop's colour scheme cannot decide these results.
  set(putgd_no_desktop_scheme "DBUS_SESSION_BUS_ADDRESS=set:unix:path=/nonexistent/putgd-test-no-session-bus"
    "XDG_CURRENT_DESKTOP=unset:" "QT_QPA_PLATFORMTHEME=unset:")
  set_tests_properties(gui_theme_contrast gui_application PROPERTIES ENVIRONMENT_MODIFICATION "${putgd_no_desktop_scheme}")
  add_executable(test_gui_tray tests/gui/test_tray.cpp)
  target_link_libraries(test_gui_tray PRIVATE putgd_tray Qt6::Test Qt6::DBus)
  # A private bus with nothing to activate (#1307): its synthetic failures must never reach a desktop's notifications.
  add_test(NAME gui_tray COMMAND dbus-run-session --config-file=${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/dbus-session-isolated.conf -- $<TARGET_FILE:test_gui_tray>)
  set_tests_properties(gui_tray PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    add_executable(test_parent_death tests/integration/test_parent_death.cpp)
    target_include_directories(test_parent_death PRIVATE src)
    target_link_libraries(test_parent_death PRIVATE putgd_build_options Qt6::Core Qt6::Test)
    add_test(NAME ui_child_parent_death COMMAND test_parent_death)
    set_tests_properties(ui_child_parent_death PROPERTIES TIMEOUT 10)
  endif()
