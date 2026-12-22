cmake_minimum_required(VERSION 3.28)
project(my_airplay_receiver VERSION 2.0.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_C_STANDARD 17)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>DLL")

if(NOT WIN32)
  message(FATAL_ERROR "my-airplay-receiver targets Windows only")
endif()

find_package(spdlog CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(PThreads4W REQUIRED)
find_package(unofficial-libplist CONFIG REQUIRED)
find_package(FFMPEG REQUIRED)
find_package(imgui CONFIG REQUIRED)

# ---------------------------------------------------------------------------
# UxPlay protocol library (GPL-3.0), built with MSVC through a POSIX compat layer.
# lib/dnssd.c is replaced by src/protocol/dnssd_shim.c because
# advertising is done by src/discovery.
#
# One patch (2.0, docs/security-hardening-design.md 3): report_client_request also receives the
# address of the connection that sent the SETUP, so the touch / keyboard target is that sender and
# never another TCP peer. cmake/patch_uxplay.cmake applies it to a copy of lib/ in the build tree;
# the submodule stays untouched, and the fp-setup sources (playfair/, fairplay*) are not changed.
# ---------------------------------------------------------------------------
set(UXPLAY_SRC_LIB ${CMAKE_CURRENT_SOURCE_DIR}/third_party/uxplay/lib)
set(UXPLAY_LIB ${CMAKE_CURRENT_BINARY_DIR}/uxplay-patched/lib)
file(GLOB_RECURSE UXPLAY_ORIGINALS CONFIGURE_DEPENDS ${UXPLAY_SRC_LIB}/*.c ${UXPLAY_SRC_LIB}/*.h)
include(${CMAKE_CURRENT_SOURCE_DIR}/cmake/patch_uxplay.cmake)
mar_patch_uxplay(${UXPLAY_SRC_LIB} ${UXPLAY_LIB})
file(GLOB UXPLAY_SRCS CONFIGURE_DEPENDS ${UXPLAY_LIB}/*.c)
list(REMOVE_ITEM UXPLAY_SRCS ${UXPLAY_LIB}/dnssd.c)
file(GLOB UXPLAY_PLAYFAIR_SRCS CONFIGURE_DEPENDS ${UXPLAY_LIB}/playfair/*.c)
file(GLOB UXPLAY_LLHTTP_SRCS CONFIGURE_DEPENDS ${UXPLAY_LIB}/llhttp/*.c)

add_library(uxplay_proto STATIC
  ${UXPLAY_SRCS} ${UXPLAY_PLAYFAIR_SRCS} ${UXPLAY_LLHTTP_SRCS}
  src/protocol/dnssd_shim.c
  third_party/compat/posix_compat_sockets.c)
target_include_directories(uxplay_proto
  PUBLIC ${UXPLAY_LIB} ${CMAKE_CURRENT_SOURCE_DIR}/src/protocol
  PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/third_party/compat/include
          ${UXPLAY_LIB}/playfair ${UXPLAY_LIB}/llhttp)
target_compile_definitions(uxplay_proto PRIVATE
  WIN32 _WIN32_WINNT=0x0A00 WIN32_LEAN_AND_MEAN STANDALONE NOHOLD
  __STDC_CONSTANT_MACROS __STDC_LIMIT_MACROS PLIST_210 PLIST_230
  PUBLIC OPENSSL_API_COMPAT=0x10101000L)
target_compile_options(uxplay_proto PRIVATE
  /FI${CMAKE_CURRENT_SOURCE_DIR}/third_party/compat/posix_compat.h
  /utf-8 /W1 /experimental:c11atomics
  /wd4996 /wd4244 /wd4267 /wd4018 /wd4146 /wd4090 /wd4133 /wd4047 /wd4024)
target_link_libraries(uxplay_proto PUBLIC
  OpenSSL::Crypto PThreads4W::PThreads4W unofficial::libplist::libplist ws2_32 iphlpapi crypt32)

# ---------------------------------------------------------------------------
# Application core
# ---------------------------------------------------------------------------
add_library(mar_core STATIC
  src/common/config.cpp
  src/common/display.cpp
  src/common/log.cpp
  src/common/strings.cpp
  src/net/network_monitor.cpp
  src/net/wifi_streaming.cpp
  src/discovery/txt_records.cpp
  src/discovery/dnsapi_advertiser.cpp
  src/sync/media_clock.cpp
  src/protocol/airplay_server.cpp
  src/video/video_renderer.cpp
  src/audio/audio_player.cpp
  src/audio/audio_devices.cpp
  src/ui/overlay.cpp
  src/ui/home_model.cpp
  src/ui/pairing_input.cpp
  src/input/touch_protocol.cpp
  src/input/gesture_engine.cpp
  src/input/touch_sender.cpp
  src/input/keyboard_map.cpp
)
target_include_directories(mar_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src ${FFMPEG_INCLUDE_DIRS})
target_link_directories(mar_core PUBLIC ${FFMPEG_LIBRARY_DIRS})
target_compile_definitions(mar_core PUBLIC
  UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00
  MAR_VERSION="${PROJECT_VERSION}")
target_compile_options(mar_core PUBLIC /utf-8 /W4 /permissive-)
target_link_libraries(mar_core PUBLIC
  uxplay_proto ${FFMPEG_LIBRARIES}
  spdlog::spdlog nlohmann_json::nlohmann_json imgui::imgui
  ws2_32 iphlpapi dnsapi bcrypt rpcrt4 shell32 ole32 user32 imm32
  d3d11 dxgi d3dcompiler avrt ksuser mfplat mfuuid strmiids secur32 bcrypt)

add_executable(my-airplay-receiver WIN32 src/app/main.cpp)
target_link_libraries(my-airplay-receiver PRIVATE mar_core)

include(CTest)
if(BUILD_TESTING)
  add_executable(txt_records_test tests/txt_records_test.cpp)
  target_link_libraries(txt_records_test PRIVATE mar_core)
  add_test(NAME txt_records_test COMMAND txt_records_test)

  add_executable(media_clock_test tests/media_clock_test.cpp)
  target_link_libraries(media_clock_test PRIVATE mar_core)
  add_test(NAME media_clock_test COMMAND media_clock_test)

  add_executable(uxplay_link_test tests/uxplay_link_test.cpp)
  target_link_libraries(uxplay_link_test PRIVATE mar_core)
  add_test(NAME uxplay_link_test COMMAND uxplay_link_test)

  add_executable(config_test tests/config_test.cpp)
  target_link_libraries(config_test PRIVATE mar_core)
  add_test(NAME config_test COMMAND config_test)

  add_executable(overlay_test tests/overlay_test.cpp)
  target_link_libraries(overlay_test PRIVATE mar_core)
  add_test(NAME overlay_test COMMAND overlay_test)

  add_executable(pairing_input_test tests/pairing_input_test.cpp)
  target_link_libraries(pairing_input_test PRIVATE mar_core)
  add_test(NAME pairing_input_test COMMAND pairing_input_test)

  add_executable(touch_test tests/touch_test.cpp)
  target_link_libraries(touch_test PRIVATE mar_core)
  add_test(NAME touch_test COMMAND touch_test)

  add_executable(keyboard_test tests/keyboard_test.cpp)
  target_link_libraries(keyboard_test PRIVATE mar_core)
  add_test(NAME keyboard_test COMMAND keyboard_test)

  add_executable(compat_socket_test tests/compat_socket_test.cpp)
  target_link_libraries(compat_socket_test PRIVATE mar_core)
  add_test(NAME compat_socket_test COMMAND compat_socket_test)
endif()
