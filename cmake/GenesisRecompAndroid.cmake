include_guard(GLOBAL)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
# Android's system zlib hides newer entry points at our minimum API level.
# Use the persistence core's existing pinned provider on this platform.
set(RECOMP_PERSISTENCE_ZLIB BUNDLED CACHE STRING "Android persistence zlib provider" FORCE)
set(GENESIS_ANDROID_TARGET "" CACHE STRING "Cartridge program selected for this application")
if(NOT ANDROID)
    message(FATAL_ERROR "GenesisRecompAndroid is only for the Android toolchain")
endif()
get_filename_component(_genesis_root "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(SDL2_SOURCE_DIR "${_genesis_root}/external/SDL2" CACHE PATH "SDL2 source dependency")
if(NOT EXISTS "${SDL2_SOURCE_DIR}/CMakeLists.txt")
    message(FATAL_ERROR "Android needs the SDL2 submodule: git submodule update --init --recursive")
endif()
set(SDL_SHARED ON CACHE BOOL "" FORCE)
set(SDL_STATIC OFF CACHE BOOL "" FORCE)
add_subdirectory("${SDL2_SOURCE_DIR}" "${CMAKE_BINARY_DIR}/SDL2")
# Existing consumers include SDL2/SDL.h; SDL's source target exposes SDL.h.
# Stage just the public headers in this build, without changing the SDL source.
file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/sdl-include/SDL2")
file(COPY "${SDL2_SOURCE_DIR}/include/" DESTINATION "${CMAKE_BINARY_DIR}/sdl-include/SDL2")
set(SDL2_PARENT_INCLUDE_DIRS "${CMAKE_BINARY_DIR}/sdl-include")
set(RECOMP_PLATFORM_ROOT "${_genesis_root}/external/shared-cores/recomp-platform-core" CACHE PATH "Shared platform provider")
add_subdirectory("${RECOMP_PLATFORM_ROOT}"
                 "${CMAKE_BINARY_DIR}/recomp-platform-core")
