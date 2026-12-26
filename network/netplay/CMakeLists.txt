# RetroArch - GPLv3 or later. See COPYING.
cmake_minimum_required(VERSION 3.14)
project(libretro_netplay C)

set(lrc "${CMAKE_CURRENT_SOURCE_DIR}/../../libretro-common")
add_library(libretro_netplay STATIC
  netplay_frontend.c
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
target_include_directories(libretro_netplay PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}" "${lrc}/include")
target_compile_definitions(libretro_netplay PRIVATE NETPLAY_STANDALONE HAVE_DYNAMIC HAVE_NETWORKING)
set_target_properties(libretro_netplay PROPERTIES
  OUTPUT_NAME retro_netplay C_STANDARD 99 C_STANDARD_REQUIRED YES)
if(WIN32)
  target_link_libraries(libretro_netplay PRIVATE ws2_32)
else()
  target_link_libraries(libretro_netplay PRIVATE m)
endif()

option(LIBRETRO_NETPLAY_TEST_CLIENT "Build the direct-address test client" OFF)
if(LIBRETRO_NETPLAY_TEST_CLIENT)
  add_executable(netplay_test_client
    ../../samples/network/netplay_e2e/netplay_standalone_client.c
    ../../samples/network/netplay_e2e/netplay_e2e_core.c
  )
  set_target_properties(netplay_test_client PROPERTIES C_STANDARD 99 C_STANDARD_REQUIRED YES)
  target_link_libraries(netplay_test_client PRIVATE libretro_netplay)
endif()
