# Imgur tests: the settings, link and browser rules, and the production provider and worker
# against a scripted browser that speaks the DevTools pipe and WebDriver BiDi (no live Imgur in CI).
if(BUILD_TESTING)
  # The browser leg's finding rules (Snap wrappers, the default browser, Flatpak Firefox) are compiled in from the worker's own source.
  add_executable(test_imgur_rules tests/unit/test_imgur_rules.cpp src/storage/imgur/ImgurBrowser.cpp)
  target_link_libraries(test_imgur_rules PRIVATE putgd_imgur_rules putgd_core Qt6::Network Qt6::Test Threads::Threads)
  add_test(NAME imgur_rules COMMAND test_imgur_rules)

  add_executable(test_imgur_integration tests/integration/test_imgur_integration.cpp)
  target_include_directories(test_imgur_integration PRIVATE tests)
  target_link_libraries(test_imgur_integration PRIVATE putgd_imgur putgd_app Qt6::Test)
  target_compile_definitions(test_imgur_integration PRIVATE IMGUR_FIXTURE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/imgur_browser.py")
  add_dependencies(test_imgur_integration putgd-imgur-worker)
  add_test(NAME imgur_integration COMMAND test_imgur_integration)
  set_tests_properties(imgur_integration PROPERTIES TIMEOUT 180)

  if(TARGET putgd-ui-catalog)
    target_link_libraries(putgd-ui-catalog PRIVATE putgd_imgur)
  endif()
  foreach(area IN LISTS PUTGD_SETTINGS_GUI_AREAS)
    target_link_libraries(test_gui_settings_${area} PRIVATE putgd_imgur)
  endforeach()
endif()
