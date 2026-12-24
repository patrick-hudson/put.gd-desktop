# Scroll capture (#1515): bounded ScrollTracker memory-safety workload for ASan/UBSan.
if(BUILD_TESTING)
  add_executable(test_scroll_tracker tests/unit/test_scroll_tracker.cpp src/core/ScrollTracker.cpp src/core/UnevenLines.cpp src/core/MovingScreen.cpp src/record/ScrollSession.cpp)
  target_include_directories(test_scroll_tracker PRIVATE src)
  target_link_libraries(test_scroll_tracker PRIVATE putgd_build_options putgd_strings)
  # Independent processes let CTest spread these CPU-bound cases across its workers.
  # Longest groups come first so runs without saved CTest cost data (such as
  # sanitizers) keep all workers busy until the end.
  foreach(group lostbusy redraw lostend losttop aliases videofast colour liststeps listsmooth video sidebars snapping uneven stripes loss tables kwin controls veil)
    set(tracker_test scroll_tracker_contract_${group})
    add_test(NAME ${tracker_test} COMMAND test_scroll_tracker ${group})
    set_tests_properties(${tracker_test} PROPERTIES TIMEOUT 360 RESOURCE_GROUPS "cpu:1")
    list(APPEND PUTGD_SCROLL_TRACKER_TESTS ${tracker_test})
  endforeach()
  # #2721: KWin fractional-scale region alignment and crop math.
  add_executable(test_kde_region_plan tests/unit/test_kde_region_plan.cpp)
  target_include_directories(test_kde_region_plan PRIVATE src)
  target_link_libraries(test_kde_region_plan PRIVATE putgd_build_options Qt6::Core Qt6::Test)
  add_test(NAME kde_region_plan_contract COMMAND test_kde_region_plan)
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
  add_executable(test_scroll_capture_x11 tests/integration/test_scroll_capture_x11.cpp tests/fixtures/CinnamonFixture.h)
  target_link_libraries(test_scroll_capture_x11 PRIVATE putgd_app putgd_ui_control putgd_build_identity Qt6::DBus Qt6::Gui Qt6::Test PkgConfig::PUTGD_XCB PkgConfig::PUTGD_XCB_XINPUT PkgConfig::PUTGD_XTEST)
  target_compile_definitions(test_scroll_capture_x11 PRIVATE PUTGD_RECORD_HELPER="$<TARGET_FILE:putgd-record>" PUTGD_SCROLL_FIXTURE="$<TARGET_FILE:test_scroll_page_fixture>")
  add_dependencies(test_scroll_capture_x11 putgd-record test_scroll_page_fixture)
  # #3238: Esc reaches the recording controls while another window has the keyboard.
  add_executable(test_recording_controls_x11 tests/integration/test_recording_controls_x11.cpp)
  target_include_directories(test_recording_controls_x11 PRIVATE tests)
  target_link_libraries(test_recording_controls_x11 PRIVATE test_review_window_support Qt6::Test PkgConfig::PUTGD_XTEST)
  putgd_xvfb_display(xvfb)
  add_test(NAME recording_controls_x11 COMMAND ${PUTGD_XVFB_RUN} ${xvfb} -s "-screen 0 1280x900x24 -noreset" $<TARGET_FILE:test_recording_controls_x11>)
  set_tests_properties(recording_controls_x11 PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=xcb;XDG_SESSION_TYPE=x11;WAYLAND_DISPLAY=" TIMEOUT 60)
  # A lab driver: one capture through the production backend and helper, without a resident.
  add_executable(test_scroll_capture_driver tests/fixtures/scroll_capture_driver.cpp)
  target_link_libraries(test_scroll_capture_driver PRIVATE putgd_app putgd_ui_control Qt6::Gui)
  add_dependencies(test_scroll_capture_driver putgd-record)
  putgd_xvfb_display(xvfb)
  add_test(NAME scroll_capture_x11 COMMAND dbus-run-session -- ${PUTGD_XVFB_RUN} ${xvfb} -s "-screen 0 1280x900x24 -noreset" $<TARGET_FILE:test_scroll_capture_x11>)
  set_tests_properties(scroll_capture_x11 PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=xcb;XDG_SESSION_TYPE=x11;WAYLAND_DISPLAY=" TIMEOUT 300)
endif()
