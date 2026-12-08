# Catbox and Litterbox tests: the settings, link and file rules, and the production
# provider and worker against the scripted loopback host.
if(BUILD_TESTING)
  add_executable(test_catbox_rules tests/unit/test_catbox_rules.cpp)
  target_link_libraries(test_catbox_rules PRIVATE putgd_catbox_rules putgd_core Qt6::Test)
  add_test(NAME catbox_rules COMMAND test_catbox_rules)

  add_executable(test_catbox_integration tests/integration/test_catbox_integration.cpp)
  target_include_directories(test_catbox_integration PRIVATE tests)
  target_link_libraries(test_catbox_integration PRIVATE putgd_catbox putgd_http putgd_app Qt6::Test Qt6::Network)
  target_compile_definitions(test_catbox_integration PRIVATE CATBOX_FIXTURE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/catbox_server.py")
  add_dependencies(test_catbox_integration putgd-catbox-worker)
  add_test(NAME catbox_integration COMMAND test_catbox_integration)
  set_tests_properties(catbox_integration PROPERTIES TIMEOUT 180)

  # The UI catalog and the Settings GUI tests show the Catbox and Litterbox forms.
  if(TARGET putgd-ui-catalog)
    target_link_libraries(putgd-ui-catalog PRIVATE putgd_catbox)
  endif()
  foreach(area IN LISTS PUTGD_SETTINGS_GUI_AREAS)
    target_link_libraries(test_gui_settings_${area} PRIVATE putgd_catbox)
  endforeach()
endif()
