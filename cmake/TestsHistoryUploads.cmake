# History and Settings views, login startup, file uploads, local IPC, and the Qt Network links.
if(BUILD_TESTING)
  # #2179: page_agent drives the composer and History's page actions through the real resident.
  foreach(view history_view page_agent settings_general settings_destinations settings_destination_drafts settings_credentials)
    add_executable(test_gui_${view} tests/gui/test_${view}.cpp)
    target_include_directories(test_gui_${view} PRIVATE tests)
    target_link_libraries(test_gui_${view} PRIVATE putgd_ui putgd_app Qt6::Test)
    add_test(NAME gui_${view} COMMAND test_gui_${view})
    set_tests_properties(gui_${view} PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)
  endforeach()
  # Only the tests that instantiate a provider need its worker dependencies.
  target_link_libraries(test_gui_settings_general PRIVATE putgd_b2 putgd_proton)
  target_compile_definitions(test_gui_settings_general PRIVATE "PUTGD_SOURCE_DIR=\"${PROJECT_SOURCE_DIR}\"")
  target_link_libraries(test_gui_settings_credentials PRIVATE putgd_s3 putgd_http)
  target_link_libraries(test_gui_settings_destination_drafts PRIVATE putgd_s3 putgd_http putgd_proton)
  target_link_libraries(test_gui_settings_destinations PRIVATE putgd_s3 putgd_b2 putgd_sftp putgd_gcs
    putgd_gdrive putgd_dropbox putgd_catbox putgd_imgur)
  # The destination edits are two binaries of about 46 s each on a 4-core builder (#2265: one ran up to
  # its 120 s budget under load). The save-queue model test alone takes about 16 s.
  set_tests_properties(gui_settings_destinations gui_settings_destination_drafts PROPERTIES TIMEOUT 120)
endif()

if(BUILD_TESTING)
 add_executable(test_login_startup tests/unit/test_login_startup.cpp)
 target_link_libraries(test_login_startup PRIVATE putgd_app Qt6::Test)
 add_test(NAME login_startup_contract COMMAND test_login_startup)
 # #2530: AppImage CLI PATH integration safety invariants.
 add_executable(test_command_line_tools tests/unit/test_command_line_tools.cpp)
 target_link_libraries(test_command_line_tools PRIVATE putgd_app Qt6::Test)
 add_test(NAME command_line_tools_contract COMMAND test_command_line_tools)
 # #1105: per-user file-manager entries, the COSMIC merge and the generated scripts.
 add_executable(test_file_manager_integration tests/unit/test_file_manager_integration.cpp)
 target_link_libraries(test_file_manager_integration PRIVATE putgd_app Qt6::Test)
 add_test(NAME file_manager_integration COMMAND test_file_manager_integration)
 set_tests_properties(file_manager_integration PROPERTIES TIMEOUT 120)
 # #1105: streaming ZIP64 folder archives; PUTGD_FOLDER_ZIP_LARGE=1 adds the >4 GiB and >65,535-entry cases.
 add_executable(test_folder_zip tests/unit/test_folder_zip.cpp)
 target_link_libraries(test_folder_zip PRIVATE putgd_core ZLIB::ZLIB Qt6::Test)
 add_test(NAME folder_zip COMMAND test_folder_zip)
 # #1105: upload.files checks, routing and the --upload client's pure parts.
 add_executable(test_file_uploads tests/unit/test_file_uploads.cpp)
 target_include_directories(test_file_uploads PRIVATE src tests)
 target_link_libraries(test_file_uploads PRIVATE putgd_app putgd_upload_client Qt6::Test)
 add_test(NAME file_uploads COMMAND test_file_uploads)
 # #490: a resident ends with its login session; fake logind.
 add_executable(test_resident_session tests/unit/test_resident_session.cpp)
 target_include_directories(test_resident_session PRIVATE tests)
 target_link_libraries(test_resident_session PRIVATE putgd_app Qt6::Test)
 add_test(NAME resident_session_contract COMMAND test_resident_session)
 # #2976: AppImage handover eligibility, central busy guard per part, and legacy 9027 warning.
 add_executable(test_appimage_handover tests/unit/test_appimage_handover.cpp)
 target_include_directories(test_appimage_handover PRIVATE tests)
 target_link_libraries(test_appimage_handover PRIVATE putgd_app putgd_ui_supervisor Qt6::Test)
 add_test(NAME appimage_handover_contract COMMAND test_appimage_handover)
endif()

if(BUILD_TESTING AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
  add_executable(test_local_ipc tests/integration/test_local_ipc.cpp)
  target_include_directories(test_local_ipc PRIVATE tests)
  target_link_libraries(test_local_ipc PRIVATE putgd_app Qt6::Test Qt6::Network)
  add_test(NAME local_ipc_contract COMMAND test_local_ipc)
  set_tests_properties(local_ipc_contract PROPERTIES TIMEOUT 60)
endif()
if(BUILD_TESTING)
  add_executable(test_ip_address tests/unit/test_ip_address.cpp)
  target_link_libraries(test_ip_address PRIVATE putgd_s3 Qt6::Test Qt6::Network)
  add_test(NAME ip_address_contract COMMAND test_ip_address)
endif()

if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux")
  target_link_libraries(putgd_app PRIVATE Qt6::Network)
  target_link_libraries(putgd_s3 PRIVATE Qt6::Network)
endif()
if(BUILD_TESTING)
  foreach(network_fixture test_cli test_s3 test_s3_multipart test_s3_delete test_collision_policy)
    target_link_libraries(${network_fixture} PRIVATE Qt6::Network)
  endforeach()
endif()
