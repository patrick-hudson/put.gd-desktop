# The recording and text service tests.
# Included inside if(BUILD_TESTING) in the top-level CMakeLists.txt.
  add_executable(test_recording_service tests/integration/test_recording_service.cpp)
  target_link_libraries(test_recording_service PRIVATE putgd_app Qt6::Test)
  target_include_directories(test_recording_service PRIVATE tests)
  # #2079: an encrypted recording upload runs putgd-cli --encrypt-job.
  target_compile_definitions(test_recording_service PRIVATE PUTGD_CLI_PATH="$<TARGET_FILE:putgd-cli>")
  add_dependencies(test_recording_service putgd-cli)
  add_test(NAME recording_service_integration COMMAND test_recording_service)
  set_tests_properties(recording_service_integration PROPERTIES TIMEOUT 120)
  # Text recognition (#1428) non-persistence and secret-code withholding, with a fake backend.
  add_executable(test_text_service tests/integration/test_text_service.cpp)
  target_link_libraries(test_text_service PRIVATE putgd_app Qt6::Network Qt6::Test)
  add_test(NAME text_service_integration COMMAND test_text_service)
  set_tests_properties(text_service_integration PROPERTIES TIMEOUT 60)
