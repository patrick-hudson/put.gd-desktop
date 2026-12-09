# Imgur destination. putgd_imgur_rules holds the settings, link and browser-name rules (Qt Core
# only), shared by the resident, the Settings form and the worker. The resident links
# putgd_imgur; every request runs in putgd-imgur-worker, which starts the user's own browser
# for it (Chromium over --remote-debugging-pipe, Firefox over WebDriver BiDi) and is the only
# target with Qt Network for it.
add_library(putgd_imgur_rules STATIC src/storage/imgur/ImgurCommon.cpp)
set_target_properties(putgd_imgur_rules PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(putgd_imgur_rules PUBLIC src)
target_link_libraries(putgd_imgur_rules PUBLIC putgd_build_options putgd_strings Qt6::Core)
add_library(putgd_imgur STATIC src/storage/imgur/ImgurProvider.cpp)
target_link_libraries(putgd_imgur PRIVATE putgd_provider_exchange PUBLIC putgd_imgur_rules putgd_core PRIVATE Qt6::Core)
add_executable(putgd-imgur-worker src/storage/imgur/ImgurWorkerMain.cpp src/storage/imgur/ImgurBrowser.cpp)
target_link_libraries(putgd-imgur-worker PRIVATE putgd_worker_stdio putgd_imgur_rules putgd_core putgd_build_identity Qt6::Network Threads::Threads)
target_compile_definitions(putgd_imgur PRIVATE
  PUTGD_IMGUR_BUILD_APP_DIR="${CMAKE_CURRENT_BINARY_DIR}"
  PUTGD_IMGUR_WORKER_PATH="$<TARGET_FILE:putgd-imgur-worker>")
add_dependencies(putgd_imgur putgd-imgur-worker)
target_link_libraries(putgd PRIVATE putgd_imgur)
target_link_libraries(putgd_ui PRIVATE putgd_imgur_rules)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
  set(imgur_worker_identity_check [=[
    file(READ "@PUTGD_BUILD_IDENTITY_DIR@/build-info.json" expected_imgur_manifest)
    execute_process(COMMAND "$<TARGET_FILE:putgd-imgur-worker>" --version-json
      RESULT_VARIABLE imgur_identity_result OUTPUT_VARIABLE imgur_manifest
      ERROR_VARIABLE imgur_identity_error OUTPUT_STRIP_TRAILING_WHITESPACE TIMEOUT 15)
    if(NOT imgur_identity_result EQUAL 0)
      message(FATAL_ERROR "Build the Imgur worker before installation or packaging")
    endif()
    string(JSON expected_imgur_identity GET "${expected_imgur_manifest}")
    string(JSON actual_imgur_identity GET "${imgur_manifest}")
    if(NOT actual_imgur_identity STREQUAL expected_imgur_identity)
      message(FATAL_ERROR "Imgur worker does not match the compiled build manifest; build all product executables")
    endif()
  ]=])
  string(CONFIGURE "${imgur_worker_identity_check}" imgur_worker_identity_check @ONLY)
  install(CODE "${imgur_worker_identity_check}")
  install(TARGETS putgd-imgur-worker RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
endif()
