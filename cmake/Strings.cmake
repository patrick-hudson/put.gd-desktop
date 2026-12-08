# The English string catalog: src/strings/en.toml, generated at build time by
# tools/strings/generate.py into one header per area (putgd/strings/<area>.h), the
# catalog's own source (its slot bases and fingerprint), en.cat and the non-Qt
# consumers' files. Everything else reaches it through putgd_core.
find_package(Python3 3.11 REQUIRED COMPONENTS Interpreter)
set(putgd_strings_catalog "${PROJECT_SOURCE_DIR}/src/strings/en.toml")
set(putgd_strings_generator "${PROJECT_SOURCE_DIR}/tools/strings/generate.py")
set(putgd_strings_dir "${CMAKE_BINARY_DIR}/generated/strings")
# The build tree's executables find it as installed ones do: <their folder>/share/putgd/strings.
set(putgd_strings_cat "${CMAKE_BINARY_DIR}/share/putgd/strings/en.cat")
# Ninja must know every header the generator writes, or a build that rewrites one would
# compile against the old copy. The areas come from the catalog, so a catalog edit
# reconfigures; the generator itself runs at build time.
execute_process(COMMAND "${Python3_EXECUTABLE}" "${putgd_strings_generator}" --catalog "${putgd_strings_catalog}" --list-areas
  OUTPUT_VARIABLE putgd_strings_areas ERROR_VARIABLE putgd_strings_error RESULT_VARIABLE putgd_strings_result)
if(NOT putgd_strings_result EQUAL 0)
  message(FATAL_ERROR "src/strings/en.toml is invalid:\n${putgd_strings_error}")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${putgd_strings_catalog}" "${putgd_strings_generator}")
string(REPLACE "\n" ";" putgd_strings_areas "${putgd_strings_areas}")
set(putgd_strings_headers "")
foreach(area IN LISTS putgd_strings_areas)
  if(NOT area STREQUAL "")
    list(APPEND putgd_strings_headers "${putgd_strings_dir}/putgd/strings/${area}.h")
  endif()
endforeach()
set(putgd_strings_outputs
  "${putgd_strings_dir}/catalog.cpp" "${putgd_strings_cat}"
  "${putgd_strings_dir}/gnome/strings.js" "${putgd_strings_dir}/shell/strings.sh"
  "${putgd_strings_dir}/c/putgd-strings.h" "${putgd_strings_dir}/mcp/strings.py")
add_custom_command(OUTPUT ${putgd_strings_outputs} ${putgd_strings_headers}
  COMMAND "${Python3_EXECUTABLE}" "${putgd_strings_generator}" --catalog "${putgd_strings_catalog}"
    --headers "${putgd_strings_dir}" --catalog-cpp "${putgd_strings_dir}/catalog.cpp" --cat "${putgd_strings_cat}"
    --js "${putgd_strings_dir}/gnome/strings.js" --sh "${putgd_strings_dir}/shell/strings.sh"
    --c-header "${putgd_strings_dir}/c/putgd-strings.h" --python "${putgd_strings_dir}/mcp/strings.py"
  DEPENDS "${putgd_strings_catalog}" "${putgd_strings_generator}"
  COMMENT "Generating the English string catalog"
  VERBATIM)
add_library(putgd_strings STATIC src/core/Strings.cpp "${putgd_strings_dir}/catalog.cpp" ${putgd_strings_headers}
  "${putgd_strings_cat}")
set_target_properties(putgd_strings PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(putgd_strings PUBLIC src "${putgd_strings_dir}")
target_link_libraries(putgd_strings PUBLIC Qt6::Core putgd_build_options PRIVATE putgd_log)
install(FILES "${putgd_strings_cat}" DESTINATION "${CMAKE_INSTALL_DATADIR}/putgd/strings")
