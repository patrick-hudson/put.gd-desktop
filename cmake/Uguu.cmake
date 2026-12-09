# Uguu destination: a self-hosted nokonoko/Uguu server. putgd_uguu_rules holds the settings
# and link rules (Qt Core only, reusing the custom uploader's plain-HTTP rules), shared by the
# resident, the Settings form and the worker. The resident links putgd_uguu; every request
# runs in putgd-uguu-worker, the only Uguu target with Qt Network.
add_library(putgd_uguu_rules STATIC src/storage/uguu/UguuCommon.cpp)
set_target_properties(putgd_uguu_rules PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(putgd_uguu_rules PUBLIC src)
target_link_libraries(putgd_uguu_rules PUBLIC putgd_build_options putgd_strings putgd_http_rules Qt6::Core)
add_library(putgd_uguu STATIC src/storage/uguu/UguuProvider.cpp)
target_link_libraries(putgd_uguu PRIVATE putgd_provider_exchange PUBLIC putgd_uguu_rules putgd_core PRIVATE Qt6::Core)
add_executable(putgd-uguu-worker src/storage/uguu/UguuWorkerMain.cpp)
target_link_libraries(putgd-uguu-worker PRIVATE putgd_worker_stdio putgd_uguu_rules putgd_core putgd_build_identity Qt6::Network Threads::Threads)
target_compile_definitions(putgd_uguu PRIVATE
  PUTGD_UGUU_BUILD_APP_DIR="${CMAKE_CURRENT_BINARY_DIR}"
  PUTGD_UGUU_WORKER_PATH="$<TARGET_FILE:putgd-uguu-worker>")
add_dependencies(putgd_uguu putgd-uguu-worker)
target_link_libraries(putgd PRIVATE putgd_uguu)
target_link_libraries(putgd_ui PRIVATE putgd_uguu_rules)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  set(uguu_worker_identity_check [=[
    file(READ "@PUTGD_BUILD_IDENTITY_DIR@/build-info.json" expected_uguu_manifest)
    execute_process(COMMAND "$<TARGET_FILE:putgd-uguu-worker>" --version-json
      RESULT_VARIABLE uguu_identity_result OUTPUT_VARIABLE uguu_manifest
      ERROR_VARIABLE uguu_identity_error OUTPUT_STRIP_TRAILING_WHITESPACE TIMEOUT 15)
    if(NOT uguu_identity_result EQUAL 0)
      message(FATAL_ERROR "Build the Uguu worker before installation or packaging")
    endif()
    string(JSON expected_uguu_identity GET "${expected_uguu_manifest}")
    string(JSON actual_uguu_identity GET "${uguu_manifest}")
    if(NOT actual_uguu_identity STREQUAL expected_uguu_identity)
      message(FATAL_ERROR "Uguu worker does not match the compiled build manifest; build all product executables")
    endif()
  ]=])
  string(CONFIGURE "${uguu_worker_identity_check}" uguu_worker_identity_check @ONLY)
  install(CODE "${uguu_worker_identity_check}")
  install(TARGETS putgd-uguu-worker RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
endif()
