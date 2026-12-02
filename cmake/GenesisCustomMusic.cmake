# Shared VGM import dependency. Titles opt in; the engine owns its source,
# build options, runtime staging and replaceable-library source distribution.
include_guard(GLOBAL)

set(GENESIS_GME_SOURCE_DIR "" CACHE PATH
    "Explicit qualification override for the pinned Game_Music_Emu source")

# Keep the source pin on the owned fork's default-branch lineage.
# A feature-branch commit must never become a consumer dependency.
function(_genesis_custom_music_library)
    set(_GENESIS_GME_REVISION "8179691b79757bf48cfad99c31b7d8ce9d3a4071")
    if(GENESIS_GME_SOURCE_DIR AND NOT GENESIS_BUILD_PROFILE STREQUAL "quick")
        message(FATAL_ERROR
            "GENESIS_GME_SOURCE_DIR is quick-profile qualification only; releases require the committed default-branch source pin")
    endif()
    if(TARGET gme::gme)
        get_property(_owned GLOBAL PROPERTY GENESIS_CUSTOM_MUSIC_LIBRARY)
        if(NOT _owned)
            message(FATAL_ERROR "Game_Music_Emu must use the engine's shared dependency configuration")
        endif()
        return()
    endif()

    string(LENGTH "${_GENESIS_GME_REVISION}" _revision_length)
    if(NOT _GENESIS_GME_REVISION MATCHES "^[0-9a-f]+$" OR
       NOT _revision_length EQUAL 40)
        if(NOT GENESIS_GME_SOURCE_DIR OR GENESIS_BUILD_PROFILE STREQUAL "release")
            message(FATAL_ERROR
                "Game_Music_Emu awaits its committed source fix on mstan/game-music-emu master; set the engine pin after that merge")
        endif()
        message(STATUS "Game_Music_Emu: explicit qualification source; default-branch pin still pending")
    endif()

    # VGM with Nuked OPN2 is the replaceable LGPL library used for import.
    # Other formats, tools and examples are outside the dependency contract.
    foreach(_format AY GBS GYM HES KSS NSF NSFE SAP SP2 SPC)
        set(USE_GME_${_format} OFF CACHE BOOL "" FORCE)
    endforeach()
    set(USE_GME_VGM ON CACHE BOOL "" FORCE)
    set(GME_ZLIB OFF CACHE BOOL "" FORCE)
    set(GME_YM2612_EMU "Nuked" CACHE STRING "" FORCE)
    set(GME_BUILD_SHARED ON CACHE BOOL "" FORCE)
    set(GME_BUILD_STATIC OFF CACHE BOOL "" FORCE)
    set(GME_BUILD_FRAMEWORK OFF CACHE BOOL "" FORCE)
    set(GME_BUILD_TESTING OFF CACHE BOOL "" FORCE)
    set(GME_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)

    if(GENESIS_GME_SOURCE_DIR)
        get_filename_component(_source "${GENESIS_GME_SOURCE_DIR}" ABSOLUTE)
        message(STATUS "Game_Music_Emu qualification source: ${_source}")
        add_subdirectory("${_source}" "${CMAKE_BINARY_DIR}/gme" EXCLUDE_FROM_ALL)
    else()
        include(FetchContent)
        FetchContent_Declare(genesis_gme
            GIT_REPOSITORY https://github.com/mstan/game-music-emu.git
            GIT_TAG "${_GENESIS_GME_REVISION}"
            GIT_SHALLOW FALSE)
        FetchContent_MakeAvailable(genesis_gme)
        # FetchContent source overrides/caches must still be the exact
        # committed source, not an edited or exported qualification tree.
        # These identity checks are local. FetchContent above may fetch the
        # pinned repository during configure.
        find_package(Git REQUIRED)
        execute_process(COMMAND "${GIT_EXECUTABLE}" -c core.fsmonitor=false
            -C "${genesis_gme_SOURCE_DIR}" rev-parse HEAD
            OUTPUT_VARIABLE _source_head OUTPUT_STRIP_TRAILING_WHITESPACE
            RESULT_VARIABLE _head_result ERROR_QUIET)
        execute_process(COMMAND "${GIT_EXECUTABLE}" -c core.fsmonitor=false
            -C "${genesis_gme_SOURCE_DIR}" status --porcelain --untracked-files=all --ignored
            OUTPUT_VARIABLE _source_status OUTPUT_STRIP_TRAILING_WHITESPACE
            RESULT_VARIABLE _status_result ERROR_QUIET)
        if(NOT _head_result EQUAL 0 OR NOT _status_result EQUAL 0 OR
           NOT _source_head STREQUAL _GENESIS_GME_REVISION OR
           NOT _source_status STREQUAL "")
            message(FATAL_ERROR
                "Game_Music_Emu fetched source must have the pinned Git HEAD and a clean tree (including ignored/untracked files)")
        endif()
    endif()
    if(NOT TARGET gme_shared OR NOT TARGET gme::gme)
        message(FATAL_ERROR "Pinned Game_Music_Emu must provide the shared gme::gme library")
    endif()
    set_property(GLOBAL PROPERTY GENESIS_CUSTOM_MUSIC_LIBRARY ON)
endfunction()

function(genesisrecomp_link_custom_music target)
    if(NOT TARGET "${target}")
        message(FATAL_ERROR "Custom music requires an existing game target")
    endif()
    _genesis_custom_music_library()
    target_link_libraries(${target} PRIVATE gme::gme)
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "$<TARGET_FILE:gme_shared>" "$<TARGET_FILE_DIR:${target}>"
        VERBATIM)
    if(UNIX)
        add_custom_command(TARGET ${target} POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                "$<TARGET_SONAME_FILE:gme_shared>" "$<TARGET_FILE_DIR:${target}>"
            VERBATIM)
        if(APPLE)
            set_target_properties(${target} PROPERTIES
                BUILD_RPATH "@loader_path" INSTALL_RPATH "@loader_path")
        else()
            set_target_properties(${target} PROPERTIES BUILD_RPATH "$ORIGIN"
                INSTALL_RPATH "$ORIGIN" BUILD_RPATH_USE_ORIGIN ON)
        endif()
    endif()

    # Ship the exact library source and licenses for replacing/rebuilding it.
    # This copies committed source as a deliverable; it never changes a checkout.
    get_target_property(_gme_dir gme_shared SOURCE_DIR)
    get_filename_component(_gme_root "${_gme_dir}" DIRECTORY)
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E make_directory
            "$<TARGET_FILE_DIR:${target}>/docs/libgme-source"
        COMMAND "${CMAKE_COMMAND}" -E copy_directory
            "${_gme_root}/gme" "$<TARGET_FILE_DIR:${target}>/docs/libgme-source/gme"
        COMMAND "${CMAKE_COMMAND}" -E copy_directory
            "${_gme_root}/cmake" "$<TARGET_FILE_DIR:${target}>/docs/libgme-source/cmake"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${_gme_root}/CMakeLists.txt" "${_gme_root}/license.txt"
            "${_gme_root}/license.gpl2.txt" "${_gme_root}/readme.txt"
            "${_gme_root}/gme.txt" "$<TARGET_FILE_DIR:${target}>/docs/libgme-source"
        VERBATIM)
endfunction()
