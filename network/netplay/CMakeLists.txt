# The netplay library: RetroArch's netplay engine for other libretro
# frontends. It builds netplay_frontend.c with netplay_session.c and the
# libretro-common code they use; see netplay_session.h.
cmake_minimum_required(VERSION 3.14)
project(libretro_netplay C)

set(lrc "${CMAKE_CURRENT_SOURCE_DIR}/../../libretro-common")

# The handshake reports the RetroArch version this library was built from
file(STRINGS "${CMAKE_CURRENT_SOURCE_DIR}/../../version.all" version_line
  REGEX "^#define PACKAGE_VERSION ")
string(REGEX REPLACE ".*\"(.*)\".*" "\\1" netplay_version "${version_line}")

add_library(libretro_netplay STATIC
  netplay_frontend.c
  netplay_session.c
  "${lrc}/compat/compat_strl.c"
  "${lrc}/compat/fopen_utf8.c"
  "${lrc}/encodings/encoding_base64.c"
  "${lrc}/encodings/encoding_crc32.c"
  "${lrc}/encodings/encoding_deflate.c"
  "${lrc}/encodings/encoding_utf.c"
  "${lrc}/features/features_cpu.c"
  "${lrc}/file/file_path.c"
  "${lrc}/file/file_path_io.c"
  "${lrc}/hash/lrc_hash.c"
  "${lrc}/lists/string_list.c"
  "${lrc}/net/net_compat.c"
  "${lrc}/net/net_socket.c"
  "${lrc}/streams/file_stream.c"
  "${lrc}/streams/trans_stream.c"
  "${lrc}/streams/trans_stream_deflate.c"
  "${lrc}/streams/trans_stream_pipe.c"
  "${lrc}/string/rstrtod.c"
  "${lrc}/string/stdstring.c"
  "${lrc}/time/rtime.c"
  "${lrc}/vfs/vfs_implementation.c"
)
target_include_directories(libretro_netplay
  PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}" "${lrc}/include")
target_compile_definitions(libretro_netplay
  PRIVATE HAVE_NETWORKING NETPLAY_SESSION_VERSION="${netplay_version}")
set_target_properties(libretro_netplay PROPERTIES
  OUTPUT_NAME retro_netplay C_STANDARD 99 C_STANDARD_REQUIRED YES)
if(WIN32)
  target_link_libraries(libretro_netplay PRIVATE ws2_32)
else()
  target_link_libraries(libretro_netplay PRIVATE m)
endif()

option(LIBRETRO_NETPLAY_TEST_CLIENT "Build the test client" OFF)
if(LIBRETRO_NETPLAY_TEST_CLIENT)
  add_executable(netplay_session_client
    ../../samples/network/netplay_e2e/netplay_session_client.c
    ../../samples/network/netplay_e2e/netplay_e2e_core.c
  )
  set_target_properties(netplay_session_client PROPERTIES
    C_STANDARD 99 C_STANDARD_REQUIRED YES)
  target_link_libraries(netplay_session_client PRIVATE libretro_netplay)
endif()
