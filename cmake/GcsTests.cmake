if(BUILD_TESTING)
  add_executable(test_gcs_rules tests/unit/test_gcs_rules.cpp)
  target_link_libraries(test_gcs_rules PRIVATE putgd_gcs_rules putgd_gcs_crypto OpenSSL::Crypto Qt6::Test)
  add_test(NAME gcs_rules COMMAND test_gcs_rules)

  add_executable(test_gcs tests/integration/test_gcs.cpp)
  target_include_directories(test_gcs PRIVATE tests)
  target_link_libraries(test_gcs PRIVATE putgd_gcs putgd_gcs_crypto putgd_app OpenSSL::Crypto Qt6::Test Qt6::Network Qt6::Sql)
  target_compile_definitions(test_gcs PRIVATE GCS_FIXTURE_PATH="${CMAKE_CURRENT_SOURCE_DIR}/tests/fixtures/gcs_server.py")
  add_dependencies(test_gcs putgd-gcs-worker)
  add_test(NAME gcs_integration COMMAND test_gcs)
  set_tests_properties(gcs_integration PROPERTIES TIMEOUT 180)

  # Opt-in live GCS acceptance driver; reads service account JSON from env/file in memory.
  add_executable(gcs_live_probe EXCLUDE_FROM_ALL tests/performance/gcs_live_probe.cpp)
  target_link_libraries(gcs_live_probe PRIVATE putgd_gcs putgd_app Qt6::Network)
  add_dependencies(gcs_live_probe putgd-gcs-worker)

  foreach(area IN LISTS PUTGD_SETTINGS_GUI_AREAS)
    target_link_libraries(test_gui_settings_${area} PRIVATE putgd_gcs)
  endforeach()
endif()
