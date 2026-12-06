# Google Drive destination (#2346). putgd_gdrive_rules holds pure Qt Core rules shared
# by the resident, Settings UI and worker. putgd-gdrive-worker is the only Google Drive
# binary linking Qt6::Network and OpenSSL::Crypto (and holding any optional built-in
# Desktop OAuth client credentials).
find_package(OpenSSL 1.1.1 REQUIRED COMPONENTS Crypto)

set(PUTGD_GDRIVE_OAUTH_CLIENT_ID "" CACHE STRING "Optional built-in Google Drive Desktop OAuth client_id")
set(PUTGD_GDRIVE_OAUTH_CLIENT_SECRET "" CACHE STRING "Optional built-in Google Drive Desktop OAuth client_secret")

if(NOT "${PUTGD_GDRIVE_OAUTH_CLIENT_ID}" STREQUAL "" AND NOT "${PUTGD_GDRIVE_OAUTH_CLIENT_SECRET}" STREQUAL "")
  set(PUTGD_GDRIVE_HAS_BUILTIN_OAUTH 1)
else()
  set(PUTGD_GDRIVE_HAS_BUILTIN_OAUTH 0)
endif()

add_library(putgd_gdrive_rules STATIC src/storage/gdrive/GDriveCommon.cpp)
set_target_properties(putgd_gdrive_rules PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(putgd_gdrive_rules PUBLIC src)
target_link_libraries(putgd_gdrive_rules PUBLIC putgd_build_options Qt6::Core)
target_compile_definitions(putgd_gdrive_rules PRIVATE PUTGD_GDRIVE_HAS_BUILTIN_OAUTH=${PUTGD_GDRIVE_HAS_BUILTIN_OAUTH})

add_library(putgd_gdrive STATIC src/storage/gdrive/GDriveProvider.cpp)
target_link_libraries(putgd_gdrive PRIVATE putgd_provider_exchange PUBLIC putgd_gdrive_rules putgd_core putgd_credentials PRIVATE Qt6::Core)

add_executable(putgd-gdrive-worker src/storage/gdrive/GDriveWorkerMain.cpp)
target_link_libraries(putgd-gdrive-worker PRIVATE putgd_gdrive_rules putgd_worker_stdio putgd_core putgd_build_identity Qt6::Network OpenSSL::Crypto Threads::Threads)
target_compile_definitions(putgd-gdrive-worker PRIVATE
  PUTGD_GDRIVE_OAUTH_CLIENT_ID="${PUTGD_GDRIVE_OAUTH_CLIENT_ID}"
  PUTGD_GDRIVE_OAUTH_CLIENT_SECRET="${PUTGD_GDRIVE_OAUTH_CLIENT_SECRET}")

target_compile_definitions(putgd_gdrive PRIVATE
  PUTGD_GDRIVE_BUILD_APP_DIR="${CMAKE_CURRENT_BINARY_DIR}"
  PUTGD_GDRIVE_WORKER_PATH="$<TARGET_FILE:putgd-gdrive-worker>")
add_dependencies(putgd_gdrive putgd-gdrive-worker)
target_link_libraries(putgd PRIVATE putgd_gdrive)
target_link_libraries(putgd_ui PRIVATE putgd_gdrive_rules)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  set(gdrive_worker_identity_check [=[
    file(READ "@PUTGD_BUILD_IDENTITY_DIR@/build-info.json" expected_gdrive_manifest)
    execute_process(COMMAND "$<TARGET_FILE:putgd-gdrive-worker>" --version-json
      RESULT_VARIABLE gdrive_identity_result OUTPUT_VARIABLE gdrive_manifest
      ERROR_VARIABLE gdrive_identity_error OUTPUT_STRIP_TRAILING_WHITESPACE TIMEOUT 15)
    if(NOT gdrive_identity_result EQUAL 0)
      message(FATAL_ERROR "Build the Google Drive worker before installation or packaging")
    endif()
    string(JSON expected_gdrive_identity GET "${expected_gdrive_manifest}")
    string(JSON actual_gdrive_identity GET "${gdrive_manifest}")
    if(NOT actual_gdrive_identity STREQUAL expected_gdrive_identity)
      message(FATAL_ERROR "Google Drive worker does not match the compiled build manifest; build all product executables")
    endif()
  ]=])
  string(CONFIGURE "${gdrive_worker_identity_check}" gdrive_worker_identity_check @ONLY)
  install(CODE "${gdrive_worker_identity_check}")
  install(TARGETS putgd-gdrive-worker RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
endif()
