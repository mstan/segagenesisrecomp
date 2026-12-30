# Tests for the optional Visual Remix adapter (docs/VISUAL_REMIX.md).
# Present only when the adapter is built.
include("${CMAKE_CURRENT_LIST_DIR}/../../cmake/GenesisVisualRemix.cmake")
if(NOT GENESIS_ENABLE_VISUAL_REMIX)
    return()
endif()

set(_remix_runner "${CMAKE_CURRENT_LIST_DIR}/../../runner")

# The adapter against the real VDP renderer, with a recording core defined in
# the test, for both plane implementations.
foreach(_remix_planes 0 1)
    set(_remix_target visual_remix_capture_${_remix_planes}_test)
    add_executable(${_remix_target} "${CMAKE_CURRENT_LIST_DIR}/visual_remix_capture_test.c"
        "${_remix_runner}/video/genesis_remix.c" "${_remix_runner}/video/genesis_vdp.c"
        "${_remix_runner}/video/genesis_raster_jobs.c")
    target_include_directories(${_remix_target} PRIVATE "${_remix_runner}/video" "${_remix_runner}")
    target_compile_features(${_remix_target} PRIVATE c_std_11)
    target_compile_definitions(${_remix_target} PRIVATE GENESIS_VISUAL_REMIX=1
        GENESIS_PRELOADED_MODS_STUBS=1 GENESIS_HD_JOBS=1 GENESIS_BATCHED_PLANES=${_remix_planes})
    target_link_libraries(${_remix_target} PRIVATE recomp-remix-api::headers)
    add_test(NAME visual_remix_capture_${_remix_planes} COMMAND ${_remix_target}
        WORKING_DIRECTORY "$<TARGET_FILE_DIR:${_remix_target}>")
endforeach()

# The adapter with the implementation this build links: the stub, the public
# sample core or a core named by RECOMP_REMIX_CORE_DIR.
add_executable(visual_remix_adapter_test "${CMAKE_CURRENT_LIST_DIR}/visual_remix_adapter_test.c"
    "${_remix_runner}/video/genesis_remix.c" "${_remix_runner}/video/genesis_vdp.c"
    "${_remix_runner}/video/genesis_raster_jobs.c")
target_include_directories(visual_remix_adapter_test PRIVATE "${_remix_runner}/video" "${_remix_runner}")
target_compile_features(visual_remix_adapter_test PRIVATE c_std_11)
target_compile_definitions(visual_remix_adapter_test PRIVATE GENESIS_VISUAL_REMIX=1
    GENESIS_PRELOADED_MODS_STUBS=1)
target_link_libraries(visual_remix_adapter_test PRIVATE genesis_remix_impl recomp-remix-api::headers)
add_test(NAME visual_remix_adapter COMMAND visual_remix_adapter_test "${GENESIS_REMIX_API_ROOT}/examples"
    WORKING_DIRECTORY "$<TARGET_FILE_DIR:visual_remix_adapter_test>")

# End to end through the real preloaded mod runtime. The runtime reads its
# catalog once per process, so each case is its own run.
if(TARGET SDL2::SDL2)
    set(_remix_mods "${CMAKE_CURRENT_BINARY_DIR}/visual-remix-mods")
    set(_remix_packages "mods/preloaded/packages")
    file(WRITE "${_remix_mods}/include/genesis_preloaded_catalog.h"
"static const char *const genesis_preloaded_manifests[] = {
    \"${_remix_packages}/example.remix/1.0.0/manifest.toml\",
    \"${_remix_packages}/example.wrong-game/1.0.0/manifest.toml\",
    nullptr
};
")
    foreach(_remix_package example.remix example.wrong-game)
        file(WRITE "${_remix_mods}/files/${_remix_packages}/${_remix_package}/1.0.0/manifest.toml"
"format_version = 1
id = \"${_remix_package}\"
version = \"1.0.0\"
name = \"Example picture pack\"

[[target]]
game_id = \"example-game-us\"
rom_sha256 = \"00000000000000000000000000000000000000000000000000000000000000aa\"

[[feature]]
id = \"remix\"
name = \"Visual Remix\"
default_enabled = false

[[plugin]]
feature = \"remix\"
id = \"segagenesisrecomp.visual_remix\"
")
    endforeach()
    configure_file("${GENESIS_REMIX_API_ROOT}/examples/sample-remix-pack/remix.json"
        "${_remix_mods}/files/${_remix_packages}/example.remix/1.0.0/remix.json" COPYONLY)
    file(READ "${GENESIS_REMIX_API_ROOT}/examples/sample-remix-pack/remix.json" _remix_json)
    string(REPLACE "example-game-us" "another-game" _remix_json "${_remix_json}")
    file(WRITE "${_remix_mods}/files/${_remix_packages}/example.wrong-game/1.0.0/remix.json" "${_remix_json}")

    add_executable(visual_remix_mods_test "${CMAKE_CURRENT_LIST_DIR}/visual_remix_mods_test.cpp"
        "${_remix_runner}/video/genesis_remix.c" "${_remix_runner}/video/genesis_vdp.c"
        "${_remix_runner}/video/genesis_raster_jobs.c" "${_remix_runner}/preloaded_mods.cpp"
        "${_remix_runner}/../recompiler/src/toml.c")
    target_include_directories(visual_remix_mods_test PRIVATE "${_remix_mods}/include"
        "${_remix_runner}/video" "${_remix_runner}" ${SDL2_PARENT_INCLUDE_DIRS})
    target_compile_features(visual_remix_mods_test PRIVATE c_std_11 cxx_std_17)
    target_compile_definitions(visual_remix_mods_test PRIVATE GENESIS_VISUAL_REMIX=1 GENESIS_PRELOADED_MODS=1)
    target_link_libraries(visual_remix_mods_test PRIVATE genesis_remix_impl recomp-remix-api::headers SDL2::SDL2)
    add_custom_command(TARGET visual_remix_mods_test POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_directory "${_remix_mods}/files/mods"
            "$<TARGET_FILE_DIR:visual_remix_mods_test>/mods" VERBATIM)
    foreach(_remix_case disabled enabled disabled_again unregistered wrong_image wrong_game)
        add_test(NAME visual_remix_mods_${_remix_case} COMMAND visual_remix_mods_test ${_remix_case}
            WORKING_DIRECTORY "$<TARGET_FILE_DIR:visual_remix_mods_test>")
    endforeach()
endif()
