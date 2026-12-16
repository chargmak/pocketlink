cmake_minimum_required(VERSION 3.21)
# CI with ccache (PL_CCACHE=1): precompiled headers can't be reused from the cache.
if(DEFINED ENV{PL_CCACHE})
  set(CMAKE_DISABLE_PRECOMPILE_HEADERS ON)
endif()
project(PocketLink VERSION 0.1.0 LANGUAGES C CXX)
if(IOS)
  enable_language(OBJCXX)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
  set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

# mGBA 0.10.x declares cmake_minimum_required(3.1); CMake 4 refuses that
# without an explicit policy floor.
set(CMAKE_POLICY_VERSION_MINIMUM 3.5)

# Windows: build Microsoft's C/C++ runtime into the exe (/MT), so it runs on a
# fresh PC without the Visual C++ Redistributable. CMP0091 makes subprojects
# with old cmake_minimum_required (mGBA) follow the same setting.
set(CMAKE_POLICY_DEFAULT_CMP0091 NEW)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# ---- mGBA core (static library only, no frontends or optional deps) ----
set(LIBMGBA_ONLY ON CACHE BOOL "" FORCE)
set(M_CORE_GB ON CACHE BOOL "" FORCE)
set(M_CORE_GBA ON CACHE BOOL "" FORCE)
add_subdirectory(external/mgba EXCLUDE_FROM_ALL)

# ---- Device builds ----
# brick: TrimUI Brick (and other TrimUI tg5040 handhelds). Built with
# tools/brick/toolchain.cmake. SDL draws into memory and the app copies
# frames to the screen itself (/dev/fb0): the device's GPU driver only
# works with TrimUI's own SDL2.
set(PL_PLATFORM "" CACHE STRING "Device build: empty (normal) or brick")
if(PL_PLATFORM STREQUAL "brick")
  foreach(opt X11 WAYLAND KMSDRM OPENGL OPENGLES VULKAN RENDER_GPU GPU PULSEAUDIO PIPEWIRE JACK SNDIO
              DBUS IBUS LIBUDEV HIDAPI HIDAPI_LIBUSB LIBURING OSS DISKAUDIO DUMMYAUDIO DUMMYVIDEO CAMERA)
    set(SDL_${opt} OFF CACHE BOOL "" FORCE)
  endforeach()
  set(SDL_OFFSCREEN ON CACHE BOOL "" FORCE)
  set(SDL_UNIX_CONSOLE_BUILD ON CACHE BOOL "" FORCE)
  set(SDL_ALSA ON CACHE BOOL "" FORCE)
  set(SDL_ALSA_SHARED ON CACHE BOOL "" FORCE)
  # ALSA is loaded at run time from the device; SDL only needs the headers
  # and the library's name (libasound.so.2), so give it a stand-in file.
  set(PL_ALSA_INCLUDE "" CACHE PATH "Folder with alsa/asoundlib.h")
  set(_fake ${CMAKE_CURRENT_BINARY_DIR}/fake-alsa)
  file(WRITE ${_fake}/libasound.so.2.0.0 "")
  file(CREATE_LINK libasound.so.2.0.0 ${_fake}/libasound.so.2 SYMBOLIC)
  file(CREATE_LINK libasound.so.2 ${_fake}/libasound.so SYMBOLIC)
  set(ALSA_INCLUDE_DIR ${PL_ALSA_INCLUDE} CACHE PATH "" FORCE)
  set(ALSA_LIBRARY ${_fake}/libasound.so CACHE FILEPATH "" FORCE)
  set(ASOUND_LIB ${_fake}/libasound.so CACHE FILEPATH "" FORCE)
endif()

# ---- SDL3 (static) ----
set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_STATIC ON CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
add_subdirectory(external/SDL EXCLUDE_FROM_ALL)

# ---- Dear ImGui ----
set(IMGUI_DIR ${CMAKE_CURRENT_SOURCE_DIR}/external/imgui)
add_library(imgui STATIC
  ${IMGUI_DIR}/imgui.cpp ${IMGUI_DIR}/imgui_draw.cpp ${IMGUI_DIR}/imgui_tables.cpp
  ${IMGUI_DIR}/imgui_widgets.cpp
  ${IMGUI_DIR}/backends/imgui_impl_sdl3.cpp ${IMGUI_DIR}/backends/imgui_impl_sdlrenderer3.cpp)
target_include_directories(imgui PUBLIC ${IMGUI_DIR} ${IMGUI_DIR}/backends)
target_link_libraries(imgui PUBLIC SDL3::SDL3-static)

# ---- Emulator core wrapper (shared by desktop and Android) ----
add_library(pl_core STATIC src/core/EmuCore.cpp src/link/LinkEngine.cpp src/link/WirelessAdapter.cpp)
target_include_directories(pl_core PUBLIC src)
target_link_libraries(pl_core PUBLIC mgba)
if(WIN32)
  # mGBA headers pull in windows.h; keep its min/max macros out of C++ code.
  target_compile_definitions(pl_core PUBLIC NOMINMAX WIN32_LEAN_AND_MEAN)
endif()

# ---- Networking + save sync (shared by all platforms) ----
set(PL_SERVER_URL "https://pocketlink.stamatasdim.workers.dev" CACHE STRING "Default sync/update server, e.g. https://pocketlink.example.workers.dev")
set(_pl_ver "0.0.0-dev")
set(_pl_build "0")
if(DEFINED ENV{PL_VERSION_NAME})  # Android CI passes the version this way
  set(_pl_ver "$ENV{PL_VERSION_NAME}")
endif()
if(DEFINED ENV{PL_VERSION_CODE})
  set(_pl_build "$ENV{PL_VERSION_CODE}")
endif()
set(PL_VERSION "${_pl_ver}" CACHE STRING "App version shown to users (CI: 0.1.<run number>)")
set(PL_BUILD "${_pl_build}" CACHE STRING "Build number used to compare updates (CI: run number)")
add_library(monocypher STATIC external/monocypher/monocypher.c external/monocypher/monocypher-ed25519.c)
target_include_directories(monocypher PUBLIC external/monocypher)
# Public half of the key CI signs the update list with (private half: GitHub secret
# PL_UPDATE_SIGNING_KEY). Empty = accept the unsigned list (local dev builds).
set(PL_UPDATE_PUBKEY "11b0b387a2592486c570473803654bdd9645b6825c1baefb41b873900f0918fa" CACHE STRING "Ed25519 public key (hex) for update lists")
add_library(pl_sync STATIC src/net/Http.cpp src/net/WebSocket.cpp src/net/LanRoom.cpp src/sync/Sha256.cpp src/sync/SaveSync.cpp src/update/Updater.cpp)
target_link_libraries(pl_sync PRIVATE monocypher)
if(NOT ANDROID)
  # ---- mbedTLS (our own TLS for the link relay, and HTTPS where there's no system client) ----
  file(GLOB MBEDTLS_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/external/mbedtls/library/*.c)
  add_library(mbedtls_all STATIC ${MBEDTLS_SOURCES})
  target_include_directories(mbedtls_all PUBLIC external/mbedtls/include PRIVATE external/mbedtls/library)
  if(WIN32)
    target_link_libraries(mbedtls_all PUBLIC bcrypt)
  endif()
  target_sources(pl_sync PRIVATE src/net/Stream.cpp)
  target_link_libraries(pl_sync PRIVATE mbedtls_all)
  # Devices with no certificate store of their own (TrimUI Brick) get a copy
  # of a PEM bundle built in: -DPL_CA_BUNDLE=/etc/ssl/certs/ca-certificates.crt
  set(PL_CA_BUNDLE "" CACHE FILEPATH "PEM root certificates to build in (optional)")
  if(PL_CA_BUNDLE)
    file(READ ${PL_CA_BUNDLE} PL_CA_PEM)
    string(REPLACE ")PEM\"" "" PL_CA_PEM "${PL_CA_PEM}")
    file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/ca_bundle.cpp
      "const char* plCaBundle() {\n  static const char pem[] = R\"PEM(${PL_CA_PEM})PEM\";\n  return pem;\n}\n")
    target_sources(pl_sync PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/ca_bundle.cpp)
    target_compile_definitions(pl_sync PRIVATE PL_HAVE_CA_BUNDLE)
  endif()
endif()
target_compile_definitions(pl_sync PRIVATE PL_UPDATE_PUBKEY="${PL_UPDATE_PUBKEY}")
find_package(Threads REQUIRED)
target_link_libraries(pl_sync PUBLIC Threads::Threads)
target_include_directories(pl_sync PUBLIC src external)
target_compile_definitions(pl_sync PUBLIC PL_SERVER_URL="${PL_SERVER_URL}" PL_VERSION="${PL_VERSION}" PL_BUILD=${PL_BUILD})
if(WIN32)
  target_link_libraries(pl_sync PRIVATE winhttp ws2_32 crypt32)
elseif(ANDROID)
  target_link_libraries(pl_sync PRIVATE SDL3::SDL3-static)
elseif(IOS)
  # HTTPS through src/net/Stream.cpp with a built-in certificate list (-DPL_CA_BUNDLE)
  target_compile_definitions(pl_sync PRIVATE PL_IOS)
elseif(PL_PLATFORM STREQUAL "brick")
  # HTTPS through src/net/Stream.cpp (no libcurl on the device)
  target_compile_definitions(pl_sync PRIVATE PL_BRICK)
else()
  find_package(CURL)
  if(CURL_FOUND)
    target_link_libraries(pl_sync PRIVATE CURL::libcurl)
    target_compile_definitions(pl_sync PRIVATE PL_HAVE_CURL)
  else()
    message(STATUS "libcurl not found: using our own HTTPS client")
  endif()
endif()

# ---- Online link sessions (relay + lockstep engine) ----
add_library(pl_link STATIC src/link/LinkSession.cpp)
target_link_libraries(pl_link PUBLIC pl_core pl_sync)

# ---- App ----
set(PL_APP_SOURCES
  src/app/main.cpp src/app/App.cpp src/app/Input.cpp src/app/Paths.cpp src/app/TouchControls.cpp
  src/app/MobileUi.cpp src/app/LinkUi.cpp src/app/CheatsUi.cpp src/app/HandheldUi.cpp src/app/FbDisplay.cpp
  src/app/GlesOutput.cpp)
if(ANDROID)
  # SDLActivity loads libmain.so and calls SDL_main.
  add_library(pocketlink SHARED ${PL_APP_SOURCES})
  set_target_properties(pocketlink PROPERTIES OUTPUT_NAME main)
elseif(IOS)
  # iPhone: an app bundle; CI zips it into an unsigned .ipa that SideStore signs.
  set(PL_IOS_ICONS ${CMAKE_CURRENT_SOURCE_DIR}/ios/AppIcon60x60@2x.png ${CMAKE_CURRENT_SOURCE_DIR}/ios/AppIcon60x60@3x.png
                   ${CMAKE_CURRENT_SOURCE_DIR}/ios/AppIcon76x76@2x~ipad.png)
  add_executable(pocketlink MACOSX_BUNDLE ${PL_APP_SOURCES} src/app/IosBridge.mm ${PL_IOS_ICONS})
  set_source_files_properties(${PL_IOS_ICONS} PROPERTIES MACOSX_PACKAGE_LOCATION .)
  configure_file(ios/Info.plist.in ${CMAKE_CURRENT_BINARY_DIR}/Info.plist @ONLY)
  set_target_properties(pocketlink PROPERTIES
    MACOSX_BUNDLE_INFO_PLIST ${CMAKE_CURRENT_BINARY_DIR}/Info.plist
    XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED NO
    XCODE_ATTRIBUTE_TARGETED_DEVICE_FAMILY "1,2")
  target_compile_definitions(pocketlink PRIVATE PL_IOS)
  target_compile_options(pocketlink PRIVATE $<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>)
  target_link_libraries(pocketlink PRIVATE "-framework UIKit" "-framework UniformTypeIdentifiers" "-framework Foundation")
else()
  add_executable(pocketlink WIN32 ${PL_APP_SOURCES})
endif()
target_link_libraries(pocketlink PRIVATE pl_core pl_sync pl_link imgui SDL3::SDL3-static)
if(PL_PLATFORM STREQUAL "brick")
  target_compile_definitions(pocketlink PRIVATE PL_BRICK)
  target_link_libraries(pocketlink PRIVATE ${CMAKE_DL_LIBS})  # GPU libraries are loaded at run time
  target_link_options(pocketlink PRIVATE -s)  # smaller download for the device
endif()
if(MSVC)
  target_compile_options(pocketlink PRIVATE /W4 /utf-8)
else()
  target_compile_options(pocketlink PRIVATE -Wall -Wextra)
endif()

# ---- Tests ----
option(PL_BUILD_TESTS "Build headless core tests" ON)
if(PL_BUILD_TESTS)
  enable_testing()
  add_executable(core_smoke tests/core_smoke.cpp)
  target_link_libraries(core_smoke PRIVATE pl_core)
  add_executable(save_apply tests/save_apply.cpp)
  target_link_libraries(save_apply PRIVATE pl_core)
  add_executable(sync_test tests/sync_test.cpp)
  target_link_libraries(sync_test PRIVATE pl_sync)
  add_executable(link_test tests/link_test.cpp)
  target_link_libraries(link_test PRIVATE pl_core)
  add_executable(wireless_test tests/wireless_test.cpp)
  target_link_libraries(wireless_test PRIVATE pl_core)
  add_executable(link_session_test tests/link_session_test.cpp)
  target_link_libraries(link_session_test PRIVATE pl_link)
  add_executable(update_test tests/update_test.cpp)
  target_link_libraries(update_test PRIVATE pl_sync)
  if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT ANDROID)
    # GPU screen output, drawn off-screen (needs libEGL/libGLESv2, e.g. Mesa).
    add_executable(gles_test tests/gles_test.cpp src/app/GlesOutput.cpp)
    target_include_directories(gles_test PRIVATE src)
    target_link_libraries(gles_test PRIVATE imgui SDL3::SDL3-static ${CMAKE_DL_LIBS})
  endif()
endif()
