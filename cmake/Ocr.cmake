# The putgd-ocr text recognition helper.
# Text recognition and QR codes (#1428): Tesseract and ZXing-cpp live in this
# temporary process only; the resident, putgd-ui, putgd-record and the workers
# never link or load them. AUTO builds the helper when both libraries are
# present, as a developer build does for PUTGD_RECORDING; every package build
# sets ON, and a package build without the libraries fails.
set(PUTGD_OCR "AUTO" CACHE STRING "Build the putgd-ocr text recognition helper: AUTO (when Tesseract and ZXing-cpp are present), ON (required) or OFF")
set_property(CACHE PUTGD_OCR PROPERTY STRINGS AUTO ON OFF)
if(NOT PUTGD_OCR MATCHES "^(AUTO|ON|OFF)$")
  message(FATAL_ERROR "PUTGD_OCR must be AUTO, ON or OFF")
endif()
if(PUTGD_OCR STREQUAL "OFF")
  return()
endif()
set(putgd_ocr_missing "")
if(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" OR NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
  # The seccomp filter is written for x86_64, the only packaged architecture.
  set(putgd_ocr_missing "Linux on x86_64")
else()
  find_package(PkgConfig REQUIRED)
  # Tesseract 5.3.4 (Ubuntu 24.04, Mint 22) or later; its .pc requires lept.
  pkg_check_modules(PUTGD_TESSERACT IMPORTED_TARGET tesseract>=5.3.4)
  # ZXing-cpp 2.2.1 (Ubuntu 24.04, Mint 22, Fedora), 2.3.0 (Debian 13, Ubuntu 26.04), 3.1.1 (Arch).
  pkg_check_modules(PUTGD_ZXING IMPORTED_TARGET zxing>=2.2.1)
  if(NOT PUTGD_TESSERACT_FOUND)
    list(APPEND putgd_ocr_missing "tesseract>=5.3.4 and lept (libtesseract-dev, libleptonica-dev)")
  endif()
  if(NOT PUTGD_ZXING_FOUND)
    list(APPEND putgd_ocr_missing "zxing>=2.2.1 (libzxing-dev)")
  endif()
endif()
if(putgd_ocr_missing)
  if(PUTGD_OCR STREQUAL "ON")
    message(FATAL_ERROR "PUTGD_OCR=ON needs ${putgd_ocr_missing}")
  endif()
  message(STATUS "putgd-ocr is not built: it needs ${putgd_ocr_missing}")
  return()
endif()

# The engine-free parts: scale and bands, band copies, words, emoji and the
# copied text. The contract (putgd_text_protocol) owns the sanitizers and the result.
add_library(putgd_ocr_logic STATIC src/ocr/Layout.cpp src/ocr/Words.cpp src/ocr/Emoji.cpp src/ocr/Cores.cpp src/ocr/Script.cpp)
target_include_directories(putgd_ocr_logic PUBLIC src)
target_link_libraries(putgd_ocr_logic PUBLIC putgd_text_protocol Qt6::Core putgd_build_options)
# The emoji templates (#1748), built into the binary that links this. The
# file's hash is a definition, so a compiler cache rebuilds the object when
# only the file changed, and a changed file configures again.
set(putgd_emoji_templates "${CMAKE_CURRENT_SOURCE_DIR}/src/ocr/emoji/templates.bin")
file(SHA256 "${putgd_emoji_templates}" putgd_emoji_templates_sha256)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${putgd_emoji_templates}")
add_library(putgd_ocr_emoji_data STATIC src/ocr/EmojiData.cpp)
target_link_libraries(putgd_ocr_emoji_data PUBLIC putgd_ocr_logic)
target_compile_definitions(putgd_ocr_emoji_data PRIVATE
  "PUTGD_EMOJI_TEMPLATES=\"${putgd_emoji_templates}\"" "PUTGD_EMOJI_TEMPLATES_SHA256=\"${putgd_emoji_templates_sha256}\"")
set_source_files_properties(src/ocr/EmojiData.cpp PROPERTIES OBJECT_DEPENDS "${putgd_emoji_templates}")
# The engines and the confinement.
add_library(putgd_ocr_engine STATIC src/ocr/TextEngine.cpp src/ocr/CodeReader.cpp src/ocr/Recognize.cpp src/ocr/Confinement.cpp src/ocr/OrtLoader.cpp src/ocr/PaddleEngine.cpp)
target_link_libraries(putgd_ocr_engine PUBLIC putgd_ocr_logic PRIVATE PkgConfig::PUTGD_TESSERACT PkgConfig::PUTGD_ZXING ${CMAKE_DL_LIBS})
target_compile_definitions(putgd_ocr_engine PRIVATE "PUTGD_INSTALL_LIBDIR=\"${CMAKE_INSTALL_LIBDIR}\"")
set(PUTGD_OCR_RUNTIME_LIBDIRS "" CACHE STRING "Additional read-only library directories for the confined OCR engine")
if(PUTGD_OCR_RUNTIME_LIBDIRS)
  target_compile_definitions(putgd_ocr_engine PRIVATE
    "PUTGD_OCR_RUNTIME_LIBDIRS=\"${PUTGD_OCR_RUNTIME_LIBDIRS}\"")
endif()
add_executable(putgd-ocr src/ocr/main.cpp)
# Keep the read-only model in the confined helper alone, including in AppImages.
set(pack_dir "${PROJECT_SOURCE_DIR}/src/ocr/ppocrv6-tiny")
set(pack_manifest "${PROJECT_SOURCE_DIR}/src/core/PaddleModelManifest.h")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${pack_manifest}")
file(READ "${pack_manifest}" pins)
set(pack_files "")
foreach(name det.onnx rec.onnx ppocrv6_rec.yml LICENSE)
  set(path "${pack_dir}/${name}")
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${path}")
  file(SIZE "${path}" bytes)
  file(SHA256 "${path}" digest)
  string(REGEX MATCH "\"${name}\",[^,]+,[ \n]+${bytes},[ \n]+\"${digest}\"" matched "${pins}")
  if(NOT matched)
    message(FATAL_ERROR "Unexpected PaddleOCR model file: ${name}")
  endif()
  list(APPEND pack_files "${path}")
endforeach()
qt_add_resources(putgd-ocr paddle_pack PREFIX "/paddle" BASE "${pack_dir}"
  FILES ${pack_files} OPTIONS -no-compress)
target_link_libraries(putgd-ocr PRIVATE putgd_ocr_engine putgd_ocr_emoji_data putgd_text_child Qt6::Core)
if(BUILD_TESTING AND PUTGD_RELEASE_TAG STREQUAL "")
  target_compile_definitions(putgd-ocr PRIVATE PUTGD_ENABLE_UNVERIFIED_TEST_MODEL=1)
endif()
# Some distributions' tesseract.pc lists libcurl and libarchive among its own
# Libs; the helper needs neither directly.
target_link_options(putgd-ocr PRIVATE "LINKER:--as-needed")
set(ocr_worker_identity_check [=[
  file(READ "@PUTGD_BUILD_IDENTITY_DIR@/build-info.json" expected_ocr_manifest)
  execute_process(COMMAND "$<TARGET_FILE:putgd-ocr>" --version-json
    RESULT_VARIABLE ocr_identity_result OUTPUT_VARIABLE ocr_manifest
    ERROR_VARIABLE ocr_identity_error OUTPUT_STRIP_TRAILING_WHITESPACE TIMEOUT 15)
  if(NOT ocr_identity_result EQUAL 0)
    message(FATAL_ERROR "Build the OCR worker before installation or packaging")
  endif()
  string(JSON expected_ocr_identity GET "${expected_ocr_manifest}")
  string(JSON actual_ocr_identity GET "${ocr_manifest}")
  if(NOT actual_ocr_identity STREQUAL expected_ocr_identity)
    message(FATAL_ERROR "OCR worker does not match the compiled build manifest; build all product executables")
  endif()
]=])
string(CONFIGURE "${ocr_worker_identity_check}" ocr_worker_identity_check @ONLY)
install(CODE "${ocr_worker_identity_check}")
install(TARGETS putgd-ocr RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})

if(BUILD_TESTING)
  # From inside a test build of the helper, each forbidden thing fails.
  add_executable(test_ocr_confinement_probe tests/integration/ocr/confinement_probe.cpp)
  target_link_libraries(test_ocr_confinement_probe PRIVATE putgd_ocr_engine)
  add_executable(test_ocr_confinement tests/integration/test_ocr_confinement.cpp)
  target_link_libraries(test_ocr_confinement PRIVATE putgd_ocr_engine putgd_core Qt6::Gui Qt6::Test)
  add_dependencies(test_ocr_confinement test_ocr_confinement_probe putgd-ocr)
  add_test(NAME ocr_confinement_integration COMMAND test_ocr_confinement)
  set_tests_properties(ocr_confinement_integration PROPERTIES TIMEOUT 120 ENVIRONMENT "QT_QPA_PLATFORM=offscreen;PUTGD_OCR_PROBE=$<TARGET_FILE:test_ocr_confinement_probe>;PUTGD_OCR_HELPER=$<TARGET_FILE:putgd-ocr>")
  # The order of the copied text on a page with columns (#2852), with a stand-in engine.
  add_executable(test_text_order tests/unit/test_text_order.cpp)
  target_link_libraries(test_text_order PRIVATE putgd_ocr_engine putgd_editor putgd_core Qt6::Test)
  # One test reads a page with the bundled model.
  target_compile_definitions(test_text_order PRIVATE "PUTGD_PADDLE_PACK_DIR=\"${pack_dir}\"")
  add_test(NAME text_order_contract COMMAND test_text_order)
  set_tests_properties(text_order_contract PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen" TIMEOUT 60)
  # Measurement tools, not tests: test_ocr_run drives the real helper through
  # TextJob (stage times, the helper's peak RSS); bench_ocr_method runs the
  # method comparisons of decision 4 in process.
  add_executable(test_ocr_run tests/integration/ocr/ocr_run.cpp)
  target_link_libraries(test_ocr_run PRIVATE putgd_core Qt6::Gui)
  add_executable(bench_ocr_method tests/integration/ocr/ocr_method.cpp)
  target_link_libraries(bench_ocr_method PRIVATE putgd_ocr_engine putgd_ocr_emoji_data Qt6::Gui)
  # Emoji matching alone on PNG files (#1748), no engine.
  add_executable(bench_emoji tests/integration/ocr/emoji_bench.cpp)
  target_link_libraries(bench_emoji PRIVATE putgd_ocr_logic putgd_ocr_emoji_data Qt6::Gui)
endif()
