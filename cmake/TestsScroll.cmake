# Scroll capture (#1515): bounded ScrollTracker memory-safety workload for ASan/UBSan.
if(BUILD_TESTING)
  add_executable(test_scroll_tracker tests/unit/test_scroll_tracker.cpp src/core/ScrollTracker.cpp src/core/ScrollSubpixel.cpp src/record/ScrollSession.cpp)
  target_include_directories(test_scroll_tracker PRIVATE src)
  target_link_libraries(test_scroll_tracker PRIVATE putgd_build_options putgd_strings)
  add_test(NAME scroll_tracker_contract COMMAND test_scroll_tracker)
  # A hang guard, not a budget. Unscaled (Debug) it ran 99.6-112 s alone and
  # 103.8-111.5 s in a full -j4 dev CTest on d69 (2026-12-18), but 221.8 s at load
  # average 7-9, and once timed out at 120 s. CI scales it (x3 linux: up to 190 s;
  # x5 ASan/UBSan: up to 334 s), well inside.
  set_tests_properties(scroll_tracker_contract PROPERTIES TIMEOUT 360)
  # #2708: pages drawn at a fractional scale (a box filter over logical rows).
  add_executable(test_scroll_fractional tests/unit/test_scroll_fractional.cpp src/core/ScrollTracker.cpp src/core/ScrollSubpixel.cpp)
  target_include_directories(test_scroll_fractional PRIVATE src)
  target_link_libraries(test_scroll_fractional PRIVATE putgd_build_options)
  add_test(NAME scroll_fractional_contract COMMAND test_scroll_fractional)
  set_tests_properties(scroll_fractional_contract PROPERTIES TIMEOUT 120)
  # #2708: scroll.inspect's Auto-scroll state from start to Stop, against a fake backend.
  add_executable(test_scroll_capture_service tests/integration/test_scroll_capture_service.cpp)
  target_include_directories(test_scroll_capture_service PRIVATE src tests)
  target_link_libraries(test_scroll_capture_service PRIVATE putgd_app Qt6::Test)
  add_test(NAME scroll_capture_service_integration COMMAND test_scroll_capture_service)
endif()

# The real helper session on a private Xvfb display against the fixture
# window: what the helper injects, and when, as the X server's raw input shows
# it. Not desktop proof (no compositor, no window manager).
if(BUILD_TESTING AND TARGET putgd-record)
  add_executable(test_scroll_page_fixture tests/fixtures/scroll_page_fixture.cpp)
  target_link_libraries(test_scroll_page_fixture PRIVATE putgd_build_options Qt6::Widgets)
  add_executable(test_scroll_capture_x11 tests/integration/test_scroll_capture_x11.cpp)
  target_link_libraries(test_scroll_capture_x11 PRIVATE putgd_app putgd_ui_control putgd_build_identity Qt6::Gui Qt6::Test PkgConfig::PUTGD_XCB PkgConfig::PUTGD_XCB_XINPUT)
  target_compile_definitions(test_scroll_capture_x11 PRIVATE PUTGD_RECORD_HELPER="$<TARGET_FILE:putgd-record>" PUTGD_SCROLL_FIXTURE="$<TARGET_FILE:test_scroll_page_fixture>")
  add_dependencies(test_scroll_capture_x11 putgd-record test_scroll_page_fixture)
  # A lab driver: one capture through the production backend and helper, without a resident.
  add_executable(test_scroll_capture_driver tests/fixtures/scroll_capture_driver.cpp)
  target_link_libraries(test_scroll_capture_driver PRIVATE putgd_app putgd_ui_control Qt6::Gui)
  add_dependencies(test_scroll_capture_driver putgd-record)
  putgd_xvfb_display(xvfb)
  add_test(NAME scroll_capture_x11 COMMAND ${PUTGD_XVFB_RUN} ${xvfb} -s "-screen 0 1280x900x24 -noreset" $<TARGET_FILE:test_scroll_capture_x11>)
  set_tests_properties(scroll_capture_x11 PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=xcb;XDG_SESSION_TYPE=x11;WAYLAND_DISPLAY=" TIMEOUT 300)
endif()
