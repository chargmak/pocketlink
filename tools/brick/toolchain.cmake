# Cross-build for the TrimUI Brick (Allwinner A133P, arm64 Linux, glibc 2.23+)
# with zig as the compiler: one static binary that needs nothing from the
# device but glibc and (loaded at run time) ALSA.
#   ZIG=/path/to/zig cmake -S . -B build-brick -DCMAKE_TOOLCHAIN_FILE=tools/brick/toolchain.cmake \
#       -DPL_PLATFORM=brick -DPL_ALSA_INCLUDE=<dir containing alsa/asoundlib.h>
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)
set(CMAKE_C_COMPILER ${CMAKE_CURRENT_LIST_DIR}/zig-cc)
set(CMAKE_CXX_COMPILER ${CMAKE_CURRENT_LIST_DIR}/zig-c++)
set(CMAKE_AR ${CMAKE_CURRENT_LIST_DIR}/zig-ar CACHE FILEPATH "" FORCE)
set(CMAKE_RANLIB ${CMAKE_CURRENT_LIST_DIR}/zig-ranlib CACHE FILEPATH "" FORCE)
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
set(CMAKE_FIND_ROOT_PATH /nonexistent)  # never pick up the build machine's libraries
