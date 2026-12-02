# The payload, history, operations, storage and CLI contract loops.
# Included inside if(BUILD_TESTING) in the top-level CMakeLists.txt.
  foreach(contract payload archive upload_naming history operations recording_model capture_delay)
    add_executable(test_${contract} tests/unit/test_${contract}.cpp)
    target_link_libraries(test_${contract} PRIVATE putgd_app Qt6::Test)
    target_include_directories(test_${contract} PRIVATE tests)
    add_test(NAME ${contract}_contract COMMAND test_${contract})
    set_tests_properties(${contract}_contract PROPERTIES TIMEOUT 60)
  endforeach()
  set_tests_properties(operations_contract PROPERTIES TIMEOUT 120)
  # Generic image previews use the production transient GUI worker even under
  # a Core-only test parent; this remains a widget/dependency contract.
  add_dependencies(test_payload putgd-ui)
  add_dependencies(test_operations putgd-ui)
  set_tests_properties(payload_contract PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
  if(PUTGD_SANITIZER STREQUAL "thread")
    # The 10,000-row contract instruments SQLite and Qt as well as the app.
    set_tests_properties(history_contract PROPERTIES TIMEOUT 300)
  endif()
  foreach(contract storage_contract cli config_reload storage_locations page_history)
    add_executable(test_${contract} tests/integration/test_${contract}.cpp)
    target_link_libraries(test_${contract} PRIVATE putgd_app Qt6::Test)
    target_include_directories(test_${contract} PRIVATE tests)
    add_test(NAME ${contract}_integration COMMAND test_${contract})
    set_tests_properties(${contract}_integration PROPERTIES TIMEOUT 60)
  endforeach()
  target_compile_definitions(test_cli PRIVATE PUTGD_CLI_PATH="$<TARGET_FILE:putgd-cli>" PUTGD_APP_PATH="$<TARGET_FILE:putgd>")
  # Encrypted links (#2079) through the upload pipeline, encrypting with the real putgd-cli helper.
  add_executable(test_encrypted_uploads tests/integration/test_encrypted_uploads.cpp)
  target_link_libraries(test_encrypted_uploads PRIVATE putgd_app putgd_encrypt Qt6::Test)
  target_include_directories(test_encrypted_uploads PRIVATE tests)
  target_compile_definitions(test_encrypted_uploads PRIVATE PUTGD_CLI_PATH="$<TARGET_FILE:putgd-cli>")
  add_dependencies(test_encrypted_uploads putgd-cli)
  add_test(NAME encrypted_uploads_integration COMMAND test_encrypted_uploads)
  set_tests_properties(encrypted_uploads_integration PROPERTIES TIMEOUT 180)
  # Share as one page (#2179) through the resident's pipeline and the real putgd-cli page job.
  add_executable(test_pages tests/integration/test_pages.cpp)
  target_link_libraries(test_pages PRIVATE putgd_app putgd_dav putgd_proton Qt6::Test)
  target_include_directories(test_pages PRIVATE tests)
  target_compile_definitions(test_pages PRIVATE PUTGD_CLI_PATH="$<TARGET_FILE:putgd-cli>")
  add_dependencies(test_pages putgd-cli)
  add_test(NAME pages_integration COMMAND test_pages)
  set_tests_properties(pages_integration PROPERTIES TIMEOUT 180)
  # The draft file's size after 1,000 and 10,000 sets (pull requests run 20 in pages_integration).
  foreach(sets 1000 10000)
    add_test(NAME pages_draft_file_${sets}_nightly COMMAND test_pages theDraftFileStaysSmall)
    set_tests_properties(pages_draft_file_${sets}_nightly PROPERTIES ENVIRONMENT "PUTGD_DRAFT_SETS=${sets}" TIMEOUT 600 LABELS nightly)
  endforeach()
  add_dependencies(test_cli putgd-cli putgd)
  # Moves an earlier putgd/putgd profile, interrupted at every rename, and
  # starts the real resident on upgraded and retained layouts (#56).
  target_compile_definitions(test_storage_locations PRIVATE PUTGD_CLI_PATH="$<TARGET_FILE:putgd-cli>" PUTGD_APP_PATH="$<TARGET_FILE:putgd>")
  add_dependencies(test_storage_locations putgd-cli putgd)
  set_tests_properties(storage_locations_integration PROPERTIES TIMEOUT 180)
