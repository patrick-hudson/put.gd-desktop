# Catbox and Litterbox destinations. putgd_catbox_rules holds the settings, link and
# credential rules (Qt Core only), shared by the resident, the Settings form and the worker.
# The resident links putgd_catbox; every request runs in putgd-catbox-worker, the only
# target with Qt Network for it. Both destination types share the one worker.
add_library(putgd_catbox_rules STATIC src/storage/catbox/CatboxCommon.cpp)
set_target_properties(putgd_catbox_rules PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(putgd_catbox_rules PUBLIC src)
target_link_libraries(putgd_catbox_rules PUBLIC putgd_build_options putgd_strings Qt6::Core)
add_library(putgd_catbox STATIC src/storage/catbox/CatboxProvider.cpp)
target_link_libraries(putgd_catbox PRIVATE putgd_provider_exchange PUBLIC putgd_catbox_rules putgd_core putgd_credentials PRIVATE Qt6::Core)
add_executable(putgd-catbox-worker src/storage/catbox/CatboxWorkerMain.cpp)
target_link_libraries(putgd-catbox-worker PRIVATE putgd_worker_stdio putgd_catbox_rules putgd_core putgd_build_identity Qt6::Network Threads::Threads)
target_compile_definitions(putgd_catbox PRIVATE
  PUTGD_CATBOX_BUILD_APP_DIR="${CMAKE_CURRENT_BINARY_DIR}"
  PUTGD_CATBOX_WORKER_PATH="$<TARGET_FILE:putgd-catbox-worker>")
add_dependencies(putgd_catbox putgd-catbox-worker)
target_link_libraries(putgd PRIVATE putgd_catbox)
target_link_libraries(putgd_ui PRIVATE putgd_catbox_rules)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  set(catbox_worker_identity_check [=[
    file(READ "@PUTGD_BUILD_IDENTITY_DIR@/build-info.json" expected_catbox_manifest)
    execute_process(COMMAND "$<TARGET_FILE:putgd-catbox-worker>" --version-json
      RESULT_VARIABLE catbox_identity_result OUTPUT_VARIABLE catbox_manifest
      ERROR_VARIABLE catbox_identity_error OUTPUT_STRIP_TRAILING_WHITESPACE TIMEOUT 15)
    if(NOT catbox_identity_result EQUAL 0)
      message(FATAL_ERROR "Build the Catbox worker before installation or packaging")
    endif()
    string(JSON expected_catbox_identity GET "${expected_catbox_manifest}")
    string(JSON actual_catbox_identity GET "${catbox_manifest}")
    if(NOT actual_catbox_identity STREQUAL expected_catbox_identity)
      message(FATAL_ERROR "Catbox worker does not match the compiled build manifest; build all product executables")
    endif()
  ]=])
  string(CONFIGURE "${catbox_worker_identity_check}" catbox_worker_identity_check @ONLY)
  install(CODE "${catbox_worker_identity_check}")
  install(TARGETS putgd-catbox-worker RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
endif()
