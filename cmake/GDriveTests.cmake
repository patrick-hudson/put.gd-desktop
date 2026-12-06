if(BUILD_TESTING)
  add_executable(test_gdrive_rules tests/unit/test_gdrive_rules.cpp)
  target_link_libraries(test_gdrive_rules PRIVATE putgd_gdrive_rules Qt6::Test)
  add_test(NAME gdrive_rules COMMAND test_gdrive_rules)

  add_executable(test_gdrive_integration tests/integration/test_gdrive_integration.cpp)
  target_include_directories(test_gdrive_integration PRIVATE tests)
  target_link_libraries(test_gdrive_integration PRIVATE putgd_gdrive putgd_app Qt6::Test Qt6::Network Qt6::Sql)
  target_compile_definitions(test_gdrive_integration PRIVATE GDRIVE_FIXTURE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/gdrive_server.py")
  add_dependencies(test_gdrive_integration putgd-gdrive-worker)
  add_test(NAME gdrive_integration COMMAND test_gdrive_integration)
  set_tests_properties(gdrive_integration PROPERTIES TIMEOUT 180)

  # Opt-in live Google Drive acceptance probe; reads OAuth client & refresh token paths from env in memory.
  add_executable(gdrive_live_probe EXCLUDE_FROM_ALL tests/performance/gdrive_live_probe.cpp)
  target_link_libraries(gdrive_live_probe PRIVATE putgd_gdrive putgd_app Qt6::Network)
  add_dependencies(gdrive_live_probe putgd-gdrive-worker)

  foreach(area IN LISTS PUTGD_SETTINGS_GUI_AREAS)
    target_link_libraries(test_gui_settings_${area} PRIVATE putgd_gdrive)
  endforeach()
endif()
