# Google Cloud Storage destination (#2339). putgd_gcs_rules holds pure Qt Core rules
# shared by the resident, Settings UI and worker; putgd_gcs_crypto holds OpenSSL RS256
# signing (JWT + V4 Signed URLs) linked only by putgd-gcs-worker and unit tests.
find_package(OpenSSL 1.1.1 REQUIRED COMPONENTS Crypto)
add_library(putgd_gcs_rules STATIC src/storage/gcs/GcsCommon.cpp)
set_target_properties(putgd_gcs_rules PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(putgd_gcs_rules PUBLIC src)
target_link_libraries(putgd_gcs_rules PUBLIC putgd_build_options putgd_strings Qt6::Core)

add_library(putgd_gcs_crypto STATIC src/storage/gcs/GcsCrypto.cpp)
set_target_properties(putgd_gcs_crypto PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(putgd_gcs_crypto PUBLIC src)
target_link_libraries(putgd_gcs_crypto PUBLIC putgd_gcs_rules putgd_build_options Qt6::Core PRIVATE OpenSSL::Crypto)

add_library(putgd_gcs STATIC src/storage/gcs/GcsProvider.cpp)
target_link_libraries(putgd_gcs PRIVATE putgd_provider_exchange PUBLIC putgd_gcs_rules putgd_core putgd_credentials PRIVATE Qt6::Core)

add_executable(putgd-gcs-worker src/storage/gcs/GcsWorkerMain.cpp)
target_link_libraries(putgd-gcs-worker PRIVATE putgd_gcs_rules putgd_gcs_crypto putgd_worker_stdio putgd_core putgd_build_identity Qt6::Network OpenSSL::Crypto Threads::Threads)

target_compile_definitions(putgd_gcs PRIVATE
  PUTGD_GCS_BUILD_APP_DIR="${CMAKE_CURRENT_BINARY_DIR}"
  PUTGD_GCS_WORKER_PATH="$<TARGET_FILE:putgd-gcs-worker>")
add_dependencies(putgd_gcs putgd-gcs-worker)
target_link_libraries(putgd PRIVATE putgd_gcs)
target_link_libraries(putgd_ui PRIVATE putgd_gcs_rules)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  set(gcs_worker_identity_check [=[
    file(READ "@PUTGD_BUILD_IDENTITY_DIR@/build-info.json" expected_gcs_manifest)
    execute_process(COMMAND "$<TARGET_FILE:putgd-gcs-worker>" --version-json
      RESULT_VARIABLE gcs_identity_result OUTPUT_VARIABLE gcs_manifest
      ERROR_VARIABLE gcs_identity_error OUTPUT_STRIP_TRAILING_WHITESPACE TIMEOUT 15)
    if(NOT gcs_identity_result EQUAL 0)
      message(FATAL_ERROR "Build the GCS worker before installation or packaging")
    endif()
    string(JSON expected_gcs_identity GET "${expected_gcs_manifest}")
    string(JSON actual_gcs_identity GET "${gcs_manifest}")
    if(NOT actual_gcs_identity STREQUAL expected_gcs_identity)
      message(FATAL_ERROR "GCS worker does not match the compiled build manifest; build all product executables")
    endif()
  ]=])
  string(CONFIGURE "${gcs_worker_identity_check}" gcs_worker_identity_check @ONLY)
  install(CODE "${gcs_worker_identity_check}")
  install(TARGETS putgd-gcs-worker RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
endif()
