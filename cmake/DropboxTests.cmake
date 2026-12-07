if(BUILD_TESTING)
  add_executable(test_dropbox_rules tests/unit/test_dropbox_rules.cpp)
  target_link_libraries(test_dropbox_rules PRIVATE putgd_dropbox_rules Qt6::Test)
  add_test(NAME dropbox_rules COMMAND test_dropbox_rules)

  add_executable(test_dropbox_integration tests/integration/test_dropbox_integration.cpp)
  target_include_directories(test_dropbox_integration PRIVATE tests)
  target_link_libraries(test_dropbox_integration PRIVATE putgd_dropbox putgd_app Qt6::Test Qt6::Network Qt6::Sql)
  target_compile_definitions(test_dropbox_integration PRIVATE DROPBOX_FIXTURE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/dropbox_server.py")
  add_dependencies(test_dropbox_integration putgd-dropbox-worker)
  add_test(NAME dropbox_integration COMMAND test_dropbox_integration)
  set_tests_properties(dropbox_integration PROPERTIES TIMEOUT 180)

  # Opt-in live Dropbox acceptance probe; reads OAuth client & refresh token paths from env in memory.
  add_executable(dropbox_live_probe EXCLUDE_FROM_ALL tests/performance/dropbox_live_probe.cpp)
  target_link_libraries(dropbox_live_probe PRIVATE putgd_dropbox putgd_app Qt6::Network)
  add_dependencies(dropbox_live_probe putgd-dropbox-worker)

  foreach(area IN LISTS PUTGD_SETTINGS_GUI_AREAS)
    target_link_libraries(test_gui_settings_${area} PRIVATE putgd_dropbox)
  endforeach()
endif()
