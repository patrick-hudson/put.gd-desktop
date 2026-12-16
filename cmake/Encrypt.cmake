# Encrypted links (#2079) and pages (#2179). The viewer page's exact bytes are compiled in, the
# current src/encrypt/viewer.html and every earlier released viewer under src/encrypt/viewers/
# (named by its SHA-256), so links already shared still open. The crypto links OpenSSL and only
# putgd-cli (and tests) link it: the resident runs `putgd-cli --encrypt-job`.
function(putgd_encrypt_bytes path out_bytes out_size)
  file(READ "${path}" hex HEX)
  file(SIZE "${path}" size)
  string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," bytes "${hex}")
  set(${out_bytes} "${bytes}" PARENT_SCOPE)
  set(${out_size} "${size}" PARENT_SCOPE)
endfunction()
set(putgd_encrypt_viewer "${CMAKE_CURRENT_SOURCE_DIR}/src/encrypt/viewer.html")
file(GLOB putgd_encrypt_earlier_viewers CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/encrypt/viewers/*.html")
list(SORT putgd_encrypt_earlier_viewers)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${putgd_encrypt_viewer}" ${putgd_encrypt_earlier_viewers})
putgd_encrypt_bytes("${putgd_encrypt_viewer}" putgd_encrypt_viewer_bytes putgd_encrypt_viewer_size)
set(putgd_encrypt_earlier_arrays "")
set(putgd_encrypt_earlier_table "")
set(putgd_encrypt_index 0)
foreach(earlier IN LISTS putgd_encrypt_earlier_viewers)
  get_filename_component(pin "${earlier}" NAME_WE)
  if(NOT pin MATCHES "^[0-9a-f]+$")
    message(FATAL_ERROR "src/encrypt/viewers/ holds only <sha256>.html files: ${earlier}")
  endif()
  putgd_encrypt_bytes("${earlier}" bytes size)
  string(APPEND putgd_encrypt_earlier_arrays "const unsigned char earlier${putgd_encrypt_index}[]={${bytes}};\n")
  string(APPEND putgd_encrypt_earlier_table " {\"${pin}\",earlier${putgd_encrypt_index},${size}},\n")
  math(EXPR putgd_encrypt_index "${putgd_encrypt_index}+1")
endforeach()
file(CONFIGURE OUTPUT "${CMAKE_BINARY_DIR}/generated/encrypt/EncryptViewerBytes.cpp" CONTENT
"// Generated from src/encrypt/viewer.html and src/encrypt/viewers/ by cmake/Encrypt.cmake.
#include \"encrypt/CompiledViewers.h\"
namespace putgd::encrypt {
extern const unsigned char encryptViewerBytes[]={${putgd_encrypt_viewer_bytes}};
extern const unsigned long long encryptViewerSize=${putgd_encrypt_viewer_size};
namespace {
${putgd_encrypt_earlier_arrays}}
extern const CompiledViewer encryptEarlierViewers[]={
${putgd_encrypt_earlier_table} {nullptr,nullptr,0}};
}
" @ONLY)
# Qt Core only: page assembly and checking and the page bundle format, no crypto.
add_library(putgd_encrypt_page STATIC src/encrypt/EncryptPage.cpp src/encrypt/PageBundle.cpp "${CMAKE_BINARY_DIR}/generated/encrypt/EncryptViewerBytes.cpp")
target_include_directories(putgd_encrypt_page PUBLIC src)
target_link_libraries(putgd_encrypt_page PUBLIC Qt6::Core putgd_build_options putgd_strings)
add_library(putgd_encrypt STATIC src/encrypt/EncryptCrypto.cpp src/encrypt/EncryptJobMain.cpp)
target_include_directories(putgd_encrypt PUBLIC src)
target_link_libraries(putgd_encrypt PUBLIC putgd_encrypt_page Qt6::Core putgd_build_options PRIVATE OpenSSL::Crypto)
