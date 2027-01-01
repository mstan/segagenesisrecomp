# SDL backend selection, shared by titles, the runner tests and the launcher.
#
#   cmake ...                                   # SDL2 (the default)
#   cmake ... -DGENESIS_SDL_BACKEND=SDL3        # SDL3
#
# The runner and its tests build on both backends. Android and Switch always
# use SDL2.
#
# Runner sources include SDL only through runner/sdl_compat.h, which selects
# the headers from the GENESIS_SDL3 definition that genesisrecomp_target_sdl()
# puts on each target.
include_guard(GLOBAL)

set(GENESIS_SDL_BACKEND "SDL2" CACHE STRING "Runner SDL backend (SDL2 or SDL3)")
set_property(CACHE GENESIS_SDL_BACKEND PROPERTY STRINGS SDL2 SDL3)
string(TOUPPER "${GENESIS_SDL_BACKEND}" _genesis_sdl_backend)
if(NOT _genesis_sdl_backend STREQUAL "SDL2" AND NOT _genesis_sdl_backend STREQUAL "SDL3")
    message(FATAL_ERROR "GENESIS_SDL_BACKEND must be SDL2 or SDL3 (got '${GENESIS_SDL_BACKEND}')")
endif()
if(_genesis_sdl_backend STREQUAL "SDL3" AND (ANDROID OR NINTENDO_SWITCH))
    message(WARNING "GENESIS_SDL_BACKEND=SDL3 is not supported on this platform; using SDL2")
    set(_genesis_sdl_backend "SDL2")
endif()
set(GENESIS_SDL_BACKEND "${_genesis_sdl_backend}" CACHE STRING "Runner SDL backend (SDL2 or SDL3)" FORCE)
set(GENESIS_SDL_TARGET "${GENESIS_SDL_BACKEND}::${GENESIS_SDL_BACKEND}" CACHE INTERNAL "Imported SDL target")
unset(_genesis_sdl_backend)

# The oldest SDL3 the runner accepts. Newer APIs must be guarded at compile
# time (SDL_VERSION_ATLEAST) and at run time (SDL_GetVersion). Cached, because
# include_guard(GLOBAL) skips this file in a second directory that includes it.
set(GENESIS_SDL3_MIN_VERSION "3.2.0" CACHE INTERNAL "Oldest SDL3 the runner accepts")

option(GENESIS_SDL3_FETCH
    "When no SDL3 package is found, build the pinned SDL3 release from source" ON)
set(GENESIS_SDL3_FETCH_VERSION "3.4.22" CACHE STRING
    "SDL3 release built when GENESIS_SDL3_FETCH is used (set GENESIS_SDL3_FETCH_SHA256 to match)")
set(GENESIS_SDL3_FETCH_SHA256
    "60311d7eb782ba4db8dcf29c01c25e04071973a464a31dd96016dcdbe3ec9427"
    CACHE STRING "SHA-256 of the SDL3 release tarball")
set(GENESIS_SDL3_SOURCE_DIR "" CACHE PATH
    "Optional SDL3 source tree to build instead of downloading the release")
# Set again below when this configure builds SDL3 from source. Packaging reads
# it: a static SDL3 leaves no library beside the program to show it is there.
set(GENESIS_SDL3_BUILT_SOURCE_DIR "" CACHE INTERNAL "Source tree of the SDL3 built into this tree")

# recomp-ui's launcher compiles against the same SDL as the runner it is
# linked into. Set this before recomp_ui.cmake is included.
if(GENESIS_SDL_BACKEND STREQUAL "SDL3")
    set(RECOMP_UI_SDL3 ON CACHE BOOL "Build recomp-ui against SDL3 instead of the SDL2 fallback" FORCE)
else()
    set(RECOMP_UI_SDL3 OFF CACHE BOOL "Build recomp-ui against SDL3 instead of the SDL2 fallback" FORCE)
endif()

# Stop unless the SDL3 source tree in `dir` is GENESIS_SDL3_MIN_VERSION or newer.
function(_genesisrecomp_check_sdl3_source dir)
    set(header "${dir}/include/SDL3/SDL_version.h")
    if(NOT EXISTS "${dir}/CMakeLists.txt" OR NOT EXISTS "${header}")
        message(FATAL_ERROR "GENESIS_SDL3_SOURCE_DIR is not an SDL3 source tree: ${dir}")
    endif()
    set(version "")
    foreach(part MAJOR MINOR MICRO)
        file(STRINGS "${header}" line REGEX "^#define[ \t]+SDL_${part}_VERSION[ \t]+[0-9]+")
        if(NOT line MATCHES "_VERSION[ \t]+([0-9]+)")
            message(FATAL_ERROR "Cannot read SDL_${part}_VERSION from ${header}")
        endif()
        list(APPEND version ${CMAKE_MATCH_1})
    endforeach()
    string(REPLACE ";" "." version "${version}")
    if(version VERSION_LESS GENESIS_SDL3_MIN_VERSION)
        message(FATAL_ERROR "GENESIS_SDL3_SOURCE_DIR is SDL ${version}, but the runner needs SDL "
            "${GENESIS_SDL3_MIN_VERSION} or newer: ${dir}")
    endif()
endfunction()

# Find SDL3: an installed package first, then the pinned release from source.
macro(genesisrecomp_find_sdl3)
    if(NOT TARGET SDL3::SDL3)
        if(APPLE)
            find_program(_genesis_sdl_brew brew)
            if(_genesis_sdl_brew)
                execute_process(COMMAND "${_genesis_sdl_brew}" --prefix sdl3
                    OUTPUT_VARIABLE _genesis_sdl_prefix OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
                if(_genesis_sdl_prefix)
                    list(APPEND CMAKE_PREFIX_PATH "${_genesis_sdl_prefix}")
                endif()
            endif()
        endif()
        find_package(SDL3 ${GENESIS_SDL3_MIN_VERSION} CONFIG QUIET)
        if(NOT TARGET SDL3::SDL3 AND GENESIS_SDL3_FETCH)
            message(STATUS "No SDL3 package found; building SDL3 ${GENESIS_SDL3_FETCH_VERSION} from source "
                "(-DGENESIS_SDL3_FETCH=OFF to require an installed one)")
            include(FetchContent)
            # Static, so the runner carries its SDL and needs no library beside it.
            set(SDL_SHARED OFF CACHE BOOL "" FORCE)
            set(SDL_STATIC ON CACHE BOOL "" FORCE)
            set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
            set(SDL_TESTS OFF CACHE BOOL "" FORCE)
            set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
            set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
            if(GENESIS_SDL3_SOURCE_DIR)
                _genesisrecomp_check_sdl3_source("${GENESIS_SDL3_SOURCE_DIR}")
                FetchContent_Declare(SDL3 SOURCE_DIR "${GENESIS_SDL3_SOURCE_DIR}")
            else()
                set(_genesis_sdl_timestamp "")
                if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.24)
                    set(_genesis_sdl_timestamp DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
                endif()
                FetchContent_Declare(SDL3
                    URL "https://github.com/libsdl-org/SDL/releases/download/release-${GENESIS_SDL3_FETCH_VERSION}/SDL3-${GENESIS_SDL3_FETCH_VERSION}.tar.gz"
                    URL_HASH "SHA256=${GENESIS_SDL3_FETCH_SHA256}"
                    ${_genesis_sdl_timestamp})
            endif()
            FetchContent_MakeAvailable(SDL3)
            set(GENESIS_SDL3_BUILT_SOURCE_DIR "${sdl3_SOURCE_DIR}" CACHE INTERNAL
                "Source tree of the SDL3 built into this tree")
        endif()
        if(NOT TARGET SDL3::SDL3)
            message(FATAL_ERROR "SDL3 ${GENESIS_SDL3_MIN_VERSION} or newer was not found. Install an SDL3 "
                "development package, pass -DSDL3_DIR=<directory with SDL3Config.cmake>, turn "
                "GENESIS_SDL3_FETCH on, or configure with -DGENESIS_SDL_BACKEND=SDL2.")
        endif()
        message(STATUS "Runner SDL backend: SDL3")
    endif()
endmacro()

# Find the selected backend's package with each backend's plain discovery.
macro(genesisrecomp_find_sdl)
    if(GENESIS_SDL_BACKEND STREQUAL "SDL3")
        genesisrecomp_find_sdl3()
    else()
        find_package(SDL2 REQUIRED CONFIG)
    endif()
endmacro()

# Link a target to the selected SDL and tell runner/sdl_compat.h which one.
function(genesisrecomp_target_sdl target)
    if(GENESIS_SDL_BACKEND STREQUAL "SDL3")
        target_link_libraries(${target} PRIVATE SDL3::SDL3)
        target_compile_definitions(${target} PRIVATE GENESIS_SDL3=1)
    else()
        target_link_libraries(${target} PRIVATE SDL2::SDL2)
        target_compile_definitions(${target} PRIVATE GENESIS_SDL3=0)
    endif()
endfunction()

# Which SDL major versions a link list names, following targets. Conditional
# generator expressions have no value at configure time, so they are ignored.
function(_genesisrecomp_sdl_link_versions out links)
    set(found "")
    # An optional target that does not exist links nothing.
    while(links MATCHES "\\$<TARGET_NAME_IF_EXISTS:([^$<>]*)>")
        set(expression "${CMAKE_MATCH_0}")
        set(optional "${CMAKE_MATCH_1}")
        if(NOT TARGET "${optional}")
            set(optional "")
        endif()
        string(REPLACE "${expression}" "${optional}" links "${links}")
    endwhile()
    # Unwrap the expressions that always link their content, innermost first,
    # then drop the rest.
    set(before "")
    while(NOT links STREQUAL before)
        set(before "${links}")
        string(REGEX REPLACE
            "\\$<(1|LINK_ONLY|LINK_LIBRARY|LINK_GROUP|BUILD_INTERFACE|BUILD_LOCAL_INTERFACE|TARGET_NAME|TARGET_FILE|TARGET_LINKER_FILE):([^$<>]*)>"
            "\\2" links "${links}")
    endwhile()
    string(GENEX_STRIP "${links}" links)
    string(REGEX MATCHALL "[^$<>:;,]+(::[^$<>:;,]+)?" tokens "${links}")
    foreach(token IN LISTS tokens)
        if(token MATCHES "^SDL([23])::")
            list(APPEND found ${CMAKE_MATCH_1})
        elseif(token MATCHES "^(-l)?SDL([23])(main|-static|-shared)?$")
            list(APPEND found ${CMAKE_MATCH_2})
        elseif(token MATCHES "(^|[/\\\\])(lib)?SDL([23])(main)?([-.][^/\\\\]*)?\\.(a|so|dylib|tbd|lib|dll)(\\.[0-9.]+)*$")
            list(APPEND found ${CMAKE_MATCH_3})
        elseif(TARGET "${token}")
            get_property(cached GLOBAL PROPERTY "_GENESIS_SDL_LINKS_${token}" SET)
            if(NOT cached)
                # Mark first, so a link cycle ends here.
                set_property(GLOBAL PROPERTY "_GENESIS_SDL_LINKS_${token}" "")
                set(target_found "")
                foreach(property LINK_LIBRARIES INTERFACE_LINK_LIBRARIES)
                    get_target_property(links "${token}" ${property})
                    if(links)
                        _genesisrecomp_sdl_link_versions(link_found "${links}")
                        list(APPEND target_found ${link_found})
                    endif()
                endforeach()
                list(REMOVE_DUPLICATES target_found)
                set_property(GLOBAL PROPERTY "_GENESIS_SDL_LINKS_${token}" "${target_found}")
            endif()
            get_property(target_found GLOBAL PROPERTY "_GENESIS_SDL_LINKS_${token}")
            list(APPEND found ${target_found})
        endif()
    endforeach()
    list(REMOVE_DUPLICATES found)
    set(${out} "${found}" PARENT_SCOPE)
endfunction()

function(_genesisrecomp_sdl_directory_targets out dir)
    get_property(targets DIRECTORY "${dir}" PROPERTY BUILDSYSTEM_TARGETS)
    get_property(subdirs DIRECTORY "${dir}" PROPERTY SUBDIRECTORIES)
    foreach(subdir IN LISTS subdirs)
        _genesisrecomp_sdl_directory_targets(sub_targets "${subdir}")
        list(APPEND targets ${sub_targets})
    endforeach()
    set(${out} "${targets}" PARENT_SCOPE)
endfunction()

# Two SDL libraries in one process do not fail at link time: each keeps its own
# globals, and the program fails later at run time. Refuse that at configure.
# Not covered: CMake older than 3.19, conditional generator expressions, and
# imported targets that are only visible in a subdirectory.
function(_genesisrecomp_check_sdl_links)
    _genesisrecomp_sdl_directory_targets(targets "${CMAKE_SOURCE_DIR}")
    set(both "")
    set(other "")
    string(REPLACE "SDL" "" selected "${GENESIS_SDL_BACKEND}")
    foreach(target IN LISTS targets)
        get_target_property(type ${target} TYPE)
        if(type STREQUAL "UTILITY")
            continue()
        endif()
        _genesisrecomp_sdl_link_versions(versions "${target}")
        list(LENGTH versions count)
        if(count GREATER 1)
            list(APPEND both ${target})
        elseif(count EQUAL 1 AND NOT versions STREQUAL selected)
            list(APPEND other ${target})
        endif()
    endforeach()
    if(other)
        list(JOIN other ", " other)
        message(WARNING "GENESIS_SDL_BACKEND is ${GENESIS_SDL_BACKEND}, but these targets link the other SDL: ${other}")
    endif()
    if(both)
        list(JOIN both ", " both)
        message(FATAL_ERROR "These targets link both SDL2 and SDL3: ${both}. Link SDL with "
            "genesisrecomp_target_sdl(), which follows GENESIS_SDL_BACKEND.")
    endif()
endfunction()

if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.19)
    cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL _genesisrecomp_check_sdl_links)
endif()
