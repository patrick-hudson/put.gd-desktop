# Uguu tests: the settings and link rules, and the production provider and worker against
# the scripted loopback Uguu server.
if(BUILD_TESTING)
  add_executable(test_uguu_rules tests/unit/test_uguu_rules.cpp)
  target_link_libraries(test_uguu_rules PRIVATE putgd_uguu_rules putgd_core Qt6::Test)
  add_test(NAME uguu_rules COMMAND test_uguu_rules)

  add_executable(test_uguu_integration tests/integration/test_uguu_integration.cpp)
  target_include_directories(test_uguu_integration PRIVATE tests)
  target_link_libraries(test_uguu_integration PRIVATE putgd_uguu putgd_app Qt6::Test Qt6::Network)
  target_compile_definitions(test_uguu_integration PRIVATE UGUU_FIXTURE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/uguu_server.py")
  add_dependencies(test_uguu_integration putgd-uguu-worker)
  add_test(NAME uguu_integration COMMAND test_uguu_integration)
  set_tests_properties(uguu_integration PROPERTIES TIMEOUT 180)

  # The UI catalog and the Settings GUI tests show the Uguu form.
  if(TARGET putgd-ui-catalog)
    target_link_libraries(putgd-ui-catalog PRIVATE putgd_uguu)
  endif()
  foreach(area IN LISTS PUTGD_SETTINGS_GUI_AREAS)
    target_link_libraries(test_gui_settings_${area} PRIVATE putgd_uguu)
  endforeach()
endif()
