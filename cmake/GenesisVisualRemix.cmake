# Optional Visual Remix presentation adapter (recomp-remix-api).
#
# Off by default. A build without this option contains none of the adapter,
# needs no extra submodule and behaves exactly as before. With it, the adapter
# stays inert until the player enables a data-only preloaded mod package whose
# manifest names the trusted plugin "segagenesisrecomp.visual_remix".
# See docs/VISUAL_REMIX.md.
include_guard(GLOBAL)

option(GENESIS_ENABLE_VISUAL_REMIX
    "Build the optional Visual Remix presentation adapter" OFF)
set(RECOMP_REMIX_CORE_DIR "" CACHE PATH
    "Optional path to a separately distributed remix core (empty links the public stub)")
option(GENESIS_REMIX_USE_SAMPLE_CORE
    "Link the small public recomp-remix-api sample core instead of the stub (public tests only)" OFF)

get_filename_component(GENESIS_REMIX_ENGINE_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(GENESIS_REMIX_API_ROOT "${GENESIS_REMIX_ENGINE_ROOT}/external/shared-cores/recomp-remix-api")

# Adds the adapter to one runner executable. A no-op unless the option is on.
function(genesisrecomp_visual_remix_target target)
    if(NOT GENESIS_ENABLE_VISUAL_REMIX)
        return()
    endif()
    get_target_property(_done ${target} GENESIS_VISUAL_REMIX_TARGET)
    if(_done)
        return()
    endif()
    set_property(TARGET ${target} PROPERTY GENESIS_VISUAL_REMIX_TARGET ON)
    target_sources(${target} PRIVATE "${GENESIS_REMIX_ENGINE_ROOT}/runner/video/genesis_remix.c")
    target_compile_definitions(${target} PRIVATE GENESIS_VISUAL_REMIX=1)
    target_link_libraries(${target} PRIVATE genesis_remix_impl)
endfunction()

if(NOT GENESIS_ENABLE_VISUAL_REMIX)
    return()
endif()

# The interface project. Its own tests stay out of this build; the sample core
# is only compiled when a target links it. Function scope keeps both settings
# away from the including project.
function(_genesis_remix_add_api)
    if(NOT EXISTS "${GENESIS_REMIX_API_ROOT}/CMakeLists.txt")
        message(FATAL_ERROR
            "Missing recomp-remix-api submodule at '${GENESIS_REMIX_API_ROOT}'. Run "
            "`git submodule update --init external/shared-cores/recomp-remix-api` and re-configure.")
    endif()
    set(BUILD_TESTING OFF)
    set(RECOMP_REMIX_API_BUILD_SAMPLE ON)
    add_subdirectory("${GENESIS_REMIX_API_ROOT}"
        "${CMAKE_BINARY_DIR}/shared-cores/recomp-remix-api" EXCLUDE_FROM_ALL)
endfunction()
if(NOT TARGET recomp-remix-api::headers)
    _genesis_remix_add_api()
endif()

if(NOT TARGET genesis_remix_impl)
    # Imported, so a project that walks its own build targets does not see it.
    add_library(genesis_remix_impl INTERFACE IMPORTED GLOBAL)
    if(RECOMP_REMIX_CORE_DIR)
        if(NOT EXISTS "${RECOMP_REMIX_CORE_DIR}/CMakeLists.txt")
            message(FATAL_ERROR
                "RECOMP_REMIX_CORE_DIR='${RECOMP_REMIX_CORE_DIR}' does not contain CMakeLists.txt")
        endif()
        if(NOT TARGET recomp-remix-core::core)
            set(RECOMP_REMIX_BUILD_PURPOSE "player" CACHE STRING "Build purpose" FORCE)
            set(RECOMP_REMIX_ENABLE_DEV_TOOLS OFF CACHE BOOL "" FORCE)
            add_subdirectory("${RECOMP_REMIX_CORE_DIR}"
                "${CMAKE_BINARY_DIR}/remix-core" EXCLUDE_FROM_ALL)
        endif()
        target_link_libraries(genesis_remix_impl INTERFACE recomp-remix-core::core)
        message(STATUS "Genesis Visual Remix linked: core at (${RECOMP_REMIX_CORE_DIR})")
    elseif(GENESIS_REMIX_USE_SAMPLE_CORE)
        target_link_libraries(genesis_remix_impl INTERFACE recomp-remix-api::sample_core)
        message(STATUS "Genesis Visual Remix linked: recomp-remix-api::sample_core")
    else()
        target_link_libraries(genesis_remix_impl INTERFACE recomp-remix-api::stub)
        message(STATUS "Genesis Visual Remix linked: recomp-remix-api::stub")
    endif()
endif()
