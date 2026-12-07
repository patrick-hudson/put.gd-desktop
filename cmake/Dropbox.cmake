# Dropbox destination (#2359). putgd_dropbox_rules holds pure Qt Core rules shared
# by the resident, Settings UI and worker. putgd-dropbox-worker is the only Dropbox
# binary linking Qt6::Network and OpenSSL::Crypto (and holding any optional built-in
# PKCE public-client App key).

# Never store OAuth App keys in CMakeCache.txt, compile_commands.json or build.ninja.
# Scrub any cache entry before reporting an error so it never remains if passed via -D.
if(DEFINED CACHE{PUTGD_DROPBOX_APP_KEY})
  set(_putgd_dropbox_cached_nonempty FALSE)
  if(NOT "$CACHE{PUTGD_DROPBOX_APP_KEY}" STREQUAL "")
    set(_putgd_dropbox_cached_nonempty TRUE)
  endif()
  unset(PUTGD_DROPBOX_APP_KEY CACHE)
  if(_putgd_dropbox_cached_nonempty)
    unset(_putgd_dropbox_cached_nonempty)
    message(FATAL_ERROR "PUTGD_DROPBOX_APP_KEY must be supplied via the environment, never as a -D CMake cache variable")
  endif()
  unset(_putgd_dropbox_cached_nonempty)
endif()

find_package(OpenSSL 1.1.1 REQUIRED COMPONENTS Crypto)

set(_putgd_dropbox_oauth_dir "${CMAKE_CURRENT_BINARY_DIR}/generated/dropbox-oauth")
set(_putgd_dropbox_oauth_header "${_putgd_dropbox_oauth_dir}/DropboxBuiltInOAuth.h")
file(MAKE_DIRECTORY "${_putgd_dropbox_oauth_dir}")
file(CHMOD "${_putgd_dropbox_oauth_dir}" PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE)

# Distinguish an absent environment variable during an automatic Ninja reconfigure (preserve any
# previously written private worker header) from an explicit empty variable (disable and scrub).
set(_putgd_dropbox_preserve_existing FALSE)
set(_putgd_dropbox_app_key "")
if(NOT DEFINED ENV{PUTGD_DROPBOX_APP_KEY})
  if(EXISTS "${_putgd_dropbox_oauth_header}")
    file(READ "${_putgd_dropbox_oauth_header}" _putgd_dropbox_existing_header)
    if(_putgd_dropbox_existing_header MATCHES "#define PUTGD_DROPBOX_BUILTIN_OAUTH_CONFIGURED 1\n")
      set(PUTGD_DROPBOX_HAS_BUILTIN_OAUTH 1)
      set(_putgd_dropbox_preserve_existing TRUE)
    else()
      set(PUTGD_DROPBOX_HAS_BUILTIN_OAUTH 0)
    endif()
    unset(_putgd_dropbox_existing_header)
  else()
    set(PUTGD_DROPBOX_HAS_BUILTIN_OAUTH 0)
  endif()
else()
  set(_putgd_dropbox_app_key "$ENV{PUTGD_DROPBOX_APP_KEY}")
  string(STRIP "${_putgd_dropbox_app_key}" _putgd_dropbox_app_key)

  if(NOT "${_putgd_dropbox_app_key}" STREQUAL "")
    string(LENGTH "${_putgd_dropbox_app_key}" _putgd_dropbox_key_len)
    if(_putgd_dropbox_key_len GREATER 128 OR NOT _putgd_dropbox_app_key MATCHES "^[A-Za-z0-9._-]+$")
      unset(_putgd_dropbox_app_key)
      message(FATAL_ERROR "PUTGD_DROPBOX_APP_KEY must be 1..128 ASCII letters, digits, dots, underscores, or hyphens")
    endif()
    set(PUTGD_DROPBOX_HAS_BUILTIN_OAUTH 1)
  else()
    set(PUTGD_DROPBOX_HAS_BUILTIN_OAUTH 0)
  endif()
endif()

if(NOT _putgd_dropbox_preserve_existing)
  string(REPLACE "\\" "\\\\" _putgd_dropbox_key_esc "${_putgd_dropbox_app_key}")
  string(REPLACE "\"" "\\\"" _putgd_dropbox_key_esc "${_putgd_dropbox_key_esc}")

  set(_putgd_dropbox_header_content "// Generated at CMake configure time; private to putgd-dropbox-worker. Never install.\n#pragma once\n")
  string(APPEND _putgd_dropbox_header_content "#define PUTGD_DROPBOX_BUILTIN_OAUTH_CONFIGURED ${PUTGD_DROPBOX_HAS_BUILTIN_OAUTH}\n")
  string(APPEND _putgd_dropbox_header_content "#define PUTGD_DROPBOX_APP_KEY \"${_putgd_dropbox_key_esc}\"\n")

  set(_putgd_dropbox_write_header TRUE)
  if(EXISTS "${_putgd_dropbox_oauth_header}")
    file(READ "${_putgd_dropbox_oauth_header}" _putgd_dropbox_existing_header)
    if("${_putgd_dropbox_existing_header}" STREQUAL "${_putgd_dropbox_header_content}")
      set(_putgd_dropbox_write_header FALSE)
    endif()
    unset(_putgd_dropbox_existing_header)
  endif()
  if(_putgd_dropbox_write_header)
    file(WRITE "${_putgd_dropbox_oauth_header}" "${_putgd_dropbox_header_content}")
  endif()
endif()
file(CHMOD "${_putgd_dropbox_oauth_header}" PERMISSIONS OWNER_READ OWNER_WRITE)

if(PUTGD_DROPBOX_HAS_BUILTIN_OAUTH)
  message(STATUS "Dropbox built-in OAuth App key: enabled (private worker header)")
else()
  message(STATUS "Dropbox built-in OAuth App key: disabled")
endif()

add_library(putgd_dropbox_rules STATIC src/storage/dropbox/DropboxCommon.cpp)
set_target_properties(putgd_dropbox_rules PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(putgd_dropbox_rules PUBLIC src)
target_link_libraries(putgd_dropbox_rules PUBLIC putgd_build_options Qt6::Core)
target_compile_definitions(putgd_dropbox_rules PRIVATE PUTGD_DROPBOX_HAS_BUILTIN_OAUTH=${PUTGD_DROPBOX_HAS_BUILTIN_OAUTH})

add_library(putgd_dropbox STATIC src/storage/dropbox/DropboxProvider.cpp)
target_link_libraries(putgd_dropbox PRIVATE putgd_provider_exchange PUBLIC putgd_dropbox_rules putgd_core putgd_credentials PRIVATE Qt6::Core)

add_executable(putgd-dropbox-worker src/storage/dropbox/DropboxWorkerMain.cpp)
target_include_directories(putgd-dropbox-worker PRIVATE "${_putgd_dropbox_oauth_dir}")
target_link_libraries(putgd-dropbox-worker PRIVATE putgd_dropbox_rules putgd_worker_stdio putgd_core putgd_build_identity Qt6::Network OpenSSL::Crypto Threads::Threads)
if(PUTGD_DROPBOX_HAS_BUILTIN_OAUTH)
  # Never store credential-bearing worker object files in a shared compiler cache (e.g. CI ccache).
  set_target_properties(putgd-dropbox-worker PROPERTIES CXX_COMPILER_LAUNCHER "")
endif()

unset(_putgd_dropbox_preserve_existing)
unset(_putgd_dropbox_app_key)
unset(_putgd_dropbox_key_len)
unset(_putgd_dropbox_key_esc)
unset(_putgd_dropbox_header_content)
unset(_putgd_dropbox_write_header)
unset(_putgd_dropbox_oauth_dir)
unset(_putgd_dropbox_oauth_header)

target_compile_definitions(putgd_dropbox PRIVATE
  PUTGD_DROPBOX_BUILD_APP_DIR="${CMAKE_CURRENT_BINARY_DIR}"
  PUTGD_DROPBOX_WORKER_PATH="$<TARGET_FILE:putgd-dropbox-worker>")
add_dependencies(putgd_dropbox putgd-dropbox-worker)
target_link_libraries(putgd PRIVATE putgd_dropbox)
target_link_libraries(putgd_ui PRIVATE putgd_dropbox_rules)

if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  set(dropbox_worker_identity_check [=[
    file(READ "@PUTGD_BUILD_IDENTITY_DIR@/build-info.json" expected_dropbox_manifest)
    execute_process(COMMAND "$<TARGET_FILE:putgd-dropbox-worker>" --version-json
      RESULT_VARIABLE dropbox_identity_result OUTPUT_VARIABLE dropbox_manifest
      ERROR_VARIABLE dropbox_identity_error OUTPUT_STRIP_TRAILING_WHITESPACE TIMEOUT 15)
    if(NOT dropbox_identity_result EQUAL 0)
      message(FATAL_ERROR "Build the Dropbox worker before installation or packaging")
    endif()
    string(JSON expected_dropbox_identity GET "${expected_dropbox_manifest}")
    string(JSON actual_dropbox_identity GET "${dropbox_manifest}")
    if(NOT actual_dropbox_identity STREQUAL expected_dropbox_identity)
      message(FATAL_ERROR "Dropbox worker does not match the compiled build manifest; build all product executables")
    endif()
  ]=])
  string(CONFIGURE "${dropbox_worker_identity_check}" dropbox_worker_identity_check @ONLY)
  install(CODE "${dropbox_worker_identity_check}")
  install(TARGETS putgd-dropbox-worker RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
endif()
