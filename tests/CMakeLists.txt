# Framework-level tests for segagenesisrecomp.
#
# Builds:
#   l1_decoder_test  â€” per-instruction decoder correctness harness.
#                      Reads fixture + ROM, runs m68k_decode per row,
#                      buckets failures by (level, expected, got).
#
# The retired clown68000 L3 oracle and its generated manifest are intentionally
# absent. The supported cross-check is recomp-vs-clean-room-interpreter cosim
# (GENESIS_BUILD_COSIM); see COSIM.md.
#
# Depends on the recompiler sources (decoder, rom parser). Configured by
# including this directory from the parent project's CMakeLists.

cmake_minimum_required(VERSION 3.16)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(GenesisRecompTests C)
endif()
include("${CMAKE_CURRENT_LIST_DIR}/../cmake/GenesisSDL.cmake")
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    # Game projects normally supply this imported target. The documented
    # standalone test build must discover the same dependency itself.
    genesisrecomp_find_sdl()
endif()

# This directory is consumed from game repositories rather than configured as
# a top-level project.  Keep its ROM-independent harnesses runnable directly
# with `ctest --test-dir <game-build>/tests -C <config>`.
enable_testing()
foreach(_shadow_variant scalar batched packed hd)
    add_executable(vdp_shadow_${_shadow_variant}_test runtime/vdp_shadow_highlight_test.c
        ../runner/video/genesis_vdp.c ../runner/video/genesis_raster_jobs.c)
    target_include_directories(vdp_shadow_${_shadow_variant}_test PRIVATE ../runner/video)
    target_compile_features(vdp_shadow_${_shadow_variant}_test PRIVATE c_std_11)
    if(_shadow_variant STREQUAL "scalar")
        target_compile_definitions(vdp_shadow_${_shadow_variant}_test PRIVATE GENESIS_BATCHED_PLANES=0 GENESIS_NATIVE_COMPOSE=0)
    elseif(_shadow_variant STREQUAL "batched")
        target_compile_definitions(vdp_shadow_${_shadow_variant}_test PRIVATE GENESIS_BATCHED_PLANES=1 GENESIS_NATIVE_COMPOSE=0)
    else()
        target_compile_definitions(vdp_shadow_${_shadow_variant}_test PRIVATE GENESIS_BATCHED_PLANES=1 GENESIS_NATIVE_COMPOSE=1)
    endif()
    if(_shadow_variant STREQUAL "hd")
        target_compile_definitions(vdp_shadow_${_shadow_variant}_test PRIVATE GENESIS_HD_JOBS=1)
    endif()
    add_test(NAME vdp_shadow_${_shadow_variant} COMMAND vdp_shadow_${_shadow_variant}_test)
endforeach()
if(TARGET ${GENESIS_SDL_TARGET})
    add_executable(vdp_shadow_gpu_test runtime/vdp_shadow_highlight_test.c
        ../runner/video/genesis_vdp.c ../runner/video/genesis_raster_jobs.c ../runner/video/genesis_hd_gpu.c)
    target_include_directories(vdp_shadow_gpu_test PRIVATE ../runner/video ../runner ${SDL2_PARENT_INCLUDE_DIRS})
    target_compile_definitions(vdp_shadow_gpu_test PRIVATE GENESIS_HD_JOBS=1 GVDP_TEST_GPU=1 GENESIS_BATCHED_PLANES=1)
    target_compile_features(vdp_shadow_gpu_test PRIVATE c_std_11)
    genesisrecomp_target_sdl(vdp_shadow_gpu_test)
    # Requires an actual GL device; run explicitly under the hidden GPU gate.
endif()
foreach(_hd_planes 0 1)
    add_executable(vdp_hd_jobs_${_hd_planes}_test runtime/vdp_hd_jobs_test.c
        ../runner/video/genesis_vdp.c ../runner/video/genesis_raster_jobs.c)
    target_include_directories(vdp_hd_jobs_${_hd_planes}_test PRIVATE ../runner/video)
    target_compile_features(vdp_hd_jobs_${_hd_planes}_test PRIVATE c_std_11)
    target_compile_definitions(vdp_hd_jobs_${_hd_planes}_test PRIVATE
        GENESIS_HD_JOBS=1 GENESIS_BATCHED_PLANES=${_hd_planes})
    add_test(NAME vdp_hd_jobs_${_hd_planes} COMMAND vdp_hd_jobs_${_hd_planes}_test)
endforeach()
add_executable(vdp_hd_machine_restore_test runtime/vdp_hd_machine_restore_test.c
    ../runner/video/genesis_machine.c ../runner/genesis_stage.c ../runner/video/genesis_vdp.c ../runner/video/genesis_raster_jobs.c)
target_include_directories(vdp_hd_machine_restore_test PRIVATE ../runner/video ../runner ../runner/include ../runner/external/superzazu)
target_compile_features(vdp_hd_machine_restore_test PRIVATE c_std_11)
target_compile_definitions(vdp_hd_machine_restore_test PRIVATE GENESIS_HD_JOBS=1 GENESIS_BATCHED_PLANES=1)
if(MSVC)
    target_compile_definitions(vdp_hd_machine_restore_test PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
add_test(NAME vdp_hd_machine_restore COMMAND vdp_hd_machine_restore_test)
include("${CMAKE_CURRENT_LIST_DIR}/runtime/layout_emit.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/runtime/final_pixels.cmake")
add_executable(game_video_frame_test runtime/game_video_frame_test.c)
target_include_directories(game_video_frame_test PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../runner")
target_compile_features(game_video_frame_test PRIVATE c_std_11)
if(MSVC)
    target_compile_options(game_video_frame_test PRIVATE /W4 /WX)
else()
    # This fixture deliberately compiles an old positional prefix. C guarantees
    # zero initialization for appended optional callbacks.
    target_compile_options(game_video_frame_test PRIVATE -Wall -Wextra -Werror
        -Wno-missing-field-initializers)
endif()
add_test(NAME game_video_frame COMMAND game_video_frame_test)
enable_language(CXX)
add_executable(sim_step_test runtime/sim_step_test.c "${CMAKE_CURRENT_LIST_DIR}/../runner/sim_step.c" "${CMAKE_CURRENT_LIST_DIR}/../runner/genesis_stage.c")
target_include_directories(sim_step_test PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../runner" "${CMAKE_CURRENT_LIST_DIR}/../runner/include" "${CMAKE_CURRENT_LIST_DIR}/../runner/external/superzazu" "${CMAKE_CURRENT_LIST_DIR}/../runner/external/clowncommon")
add_test(NAME sim_step COMMAND sim_step_test)

set(_psg_wrapper "${CMAKE_CURRENT_LIST_DIR}/../runner/audio/sn76489.c")
add_library(psg_scalar_test_model OBJECT "${RECOMP_SHARED_CORE_ROOT}/sega-psg-core/tests/oracles/genesis/sn76489.c")
target_include_directories(psg_scalar_test_model PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../runner" "${CMAKE_CURRENT_LIST_DIR}/../runner/include")
target_compile_definitions(psg_scalar_test_model PRIVATE GENESIS_PSG_SILENT_SPANS=0)
foreach(_psg_api init advance write render render_pair set_audition_channels peek_audition samples_available sample_rate reset_leftover save_state load_state cosim_hash rb_save rb_load)
    target_compile_definitions(psg_scalar_test_model PRIVATE psg_${_psg_api}=ref_psg_${_psg_api})
endforeach()
add_executable(psg_span_test runtime/psg_span_test.c "${_psg_wrapper}" $<TARGET_OBJECTS:psg_scalar_test_model>)
target_include_directories(psg_span_test PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../runner" "${CMAKE_CURRENT_LIST_DIR}/../runner/include")
target_compile_definitions(psg_span_test PRIVATE GENESIS_PSG_SILENT_SPANS=1)
add_test(NAME psg_span COMMAND psg_span_test)

add_executable(audio_event_order_test runtime/audio_event_order_test.c)
target_include_directories(audio_event_order_test PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../runner")
add_test(NAME audio_event_order COMMAND audio_event_order_test)

add_executable(audio_event_state_test runtime/audio_event_state_test.c
    "${CMAKE_CURRENT_LIST_DIR}/../runner/audio/event_queue.c")
target_include_directories(audio_event_state_test PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../runner")
target_compile_features(audio_event_state_test PRIVATE c_std_11)
if(MSVC)
    target_compile_definitions(audio_event_state_test PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
add_test(NAME audio_event_state COMMAND audio_event_state_test)

add_executable(audio_latched_write_test runtime/audio_latched_write_test.c)
target_include_directories(audio_latched_write_test PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../runner")
add_test(NAME audio_latched_write COMMAND audio_latched_write_test)

# Compile the same public wrapper under both fixed implementations. Share the
# unmodified ymfm chip, compare full state and PCM, and exercise pending output.
set(_fm_wrapper "${CMAKE_CURRENT_LIST_DIR}/../runner/audio/ym2612_ymfm.cpp")
set(_ymfm "${CMAKE_CURRENT_LIST_DIR}/../runner/external/ymfm/src")
add_library(fm_scalar_test_model OBJECT "${_fm_wrapper}")
target_include_directories(fm_scalar_test_model PRIVATE "${_ymfm}"
    "${CMAKE_CURRENT_LIST_DIR}/../runner")
target_compile_definitions(fm_scalar_test_model PRIVATE GENESIS_FM_BLOCK_SAMPLES=0)
foreach(_fm_api init advance write render render_pair set_audition_channels peek_audition samples_available sample_rate save_state load_state cosim_hash rb_save rb_load)
    target_compile_definitions(fm_scalar_test_model PRIVATE ym2612_${_fm_api}=ref_ym2612_${_fm_api})
endforeach()
add_executable(fm_block_test runtime/fm_block_test.cpp "${_fm_wrapper}"
    $<TARGET_OBJECTS:fm_scalar_test_model>
    "${_ymfm}/ymfm_opn.cpp" "${_ymfm}/ymfm_ssg.cpp"
    "${_ymfm}/ymfm_adpcm.cpp" "${_ymfm}/ymfm_pcm.cpp")
target_include_directories(fm_block_test PRIVATE "${_ymfm}"
    "${CMAKE_CURRENT_LIST_DIR}/../runner")
target_compile_definitions(fm_block_test PRIVATE GENESIS_FM_BLOCK_SAMPLES=1)
add_test(NAME fm_block COMMAND fm_block_test)

add_executable(fm_reset_test runtime/fm_reset_test.cpp "${_fm_wrapper}"
    "${_ymfm}/ymfm_opn.cpp" "${_ymfm}/ymfm_ssg.cpp"
    "${_ymfm}/ymfm_adpcm.cpp" "${_ymfm}/ymfm_pcm.cpp")
target_include_directories(fm_reset_test PRIVATE "${_ymfm}"
    "${CMAKE_CURRENT_LIST_DIR}/../runner")
add_test(NAME fm_reset COMMAND fm_reset_test)

add_executable(audio_filter_test runtime/audio_filter_test.cpp
    "${_fm_wrapper}" "${_psg_wrapper}"
    "${CMAKE_CURRENT_LIST_DIR}/../runner/audio/mixer.c"
    "${_ymfm}/ymfm_opn.cpp" "${_ymfm}/ymfm_ssg.cpp"
    "${_ymfm}/ymfm_adpcm.cpp" "${_ymfm}/ymfm_pcm.cpp")
target_include_directories(audio_filter_test PRIVATE "${_ymfm}"
    "${CMAKE_CURRENT_LIST_DIR}/../runner" "${CMAKE_CURRENT_LIST_DIR}/../runner/include")
add_test(NAME audio_filter COMMAND audio_filter_test)

if(TARGET ${GENESIS_SDL_TARGET})
    add_executable(replay_hash_test runtime/replay_hash_test.c)
    target_compile_features(replay_hash_test PRIVATE c_std_11)
    target_compile_definitions(replay_hash_test PRIVATE _CRT_SECURE_NO_WARNINGS)
    genesisrecomp_target_sdl(replay_hash_test)
    add_test(NAME replay_hash COMMAND replay_hash_test)
    foreach(_writer_threads 1 0)
        foreach(_fixture host_writers evidence_ownership persist_callbacks)
            set(_target ${_fixture}_${_writer_threads}_test)
            add_executable(${_target} runtime/${_fixture}_test.c)
            target_compile_features(${_target} PRIVATE c_std_11)
            target_compile_definitions(${_target} PRIVATE
                GENESIS_ENGINE_WORKERS=${_writer_threads} _CRT_SECURE_NO_WARNINGS)
            genesisrecomp_target_sdl(${_target})
            if(_fixture STREQUAL "host_writers" OR _fixture STREQUAL "persist_callbacks")
                target_link_libraries(${_target} PRIVATE recomp-persistence-core::core)
            endif()
            set(_output "${CMAKE_CURRENT_BINARY_DIR}/${_fixture}-${_writer_threads}")
            file(MAKE_DIRECTORY "${_output}")
            add_test(NAME ${_fixture}_${_writer_threads} COMMAND ${_target} "${_output}")
        endforeach()
        add_test(NAME host_stream_format_failure_${_writer_threads}
            COMMAND host_writers_${_writer_threads}_test --format-failure)
        foreach(_quit_first 0 1)
            add_test(NAME host_stream_exit_${_writer_threads}_${_quit_first}
                COMMAND "${CMAKE_COMMAND}"
                    "-DEXE=$<TARGET_FILE:host_writers_${_writer_threads}_test>"
                    "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/host-exit-${_writer_threads}-${_quit_first}.bin"
                    "-DQUIT_FIRST=${_quit_first}"
                    -P "${CMAKE_CURRENT_LIST_DIR}/runtime/host_stream_exit.cmake")
        endforeach()
    endforeach()
    foreach(_host_wait_variant native portable)
        add_executable(host_wait_${_host_wait_variant}_test runtime/host_wait_test.c
            "${CMAKE_CURRENT_LIST_DIR}/../runner/host_wait.c")
        target_include_directories(host_wait_${_host_wait_variant}_test PRIVATE
            "${CMAKE_CURRENT_LIST_DIR}/../runner")
        genesisrecomp_target_sdl(host_wait_${_host_wait_variant}_test)
        if(_host_wait_variant STREQUAL "portable")
            target_compile_definitions(host_wait_${_host_wait_variant}_test PRIVATE GENESIS_DISABLE_NATIVE_HOST_WAIT=1)
        endif()
        add_test(NAME host_wait_${_host_wait_variant} COMMAND host_wait_${_host_wait_variant}_test)
    endforeach()
    add_executable(diagnostic_replay_test runtime/diagnostic_replay_test.c
        "${CMAKE_CURRENT_LIST_DIR}/../runner/diagnostic_replay.c"
        "${CMAKE_CURRENT_LIST_DIR}/../runner/replay_writer.c")
    target_include_directories(diagnostic_replay_test PRIVATE
        "${CMAKE_CURRENT_LIST_DIR}/../runner"
        "${CMAKE_CURRENT_LIST_DIR}/../runner/external/superzazu")
    genesisrecomp_target_sdl(diagnostic_replay_test)
    if(EXISTS "${CMAKE_SOURCE_DIR}/recomp-ui/src/recomp_launcher.h")
        target_compile_definitions(diagnostic_replay_test PRIVATE RECOMP_LAUNCHER=1)
        target_include_directories(diagnostic_replay_test PRIVATE "${CMAKE_SOURCE_DIR}/recomp-ui/src")
    endif()
    add_executable(audio_extra_test runtime/audio_extra_test.c
        "${CMAKE_CURRENT_LIST_DIR}/../runner/audio.c"
        "${CMAKE_CURRENT_LIST_DIR}/../runner/host_stream.c"
        "${CMAKE_CURRENT_LIST_DIR}/../runner/engine_worker.c")
    target_include_directories(audio_extra_test PRIVATE
        "${CMAKE_CURRENT_LIST_DIR}/../runner")
    genesisrecomp_target_sdl(audio_extra_test)
    if(UNIX)
        target_link_libraries(audio_extra_test PRIVATE m)
    endif()
    add_test(NAME audio_extra COMMAND audio_extra_test "${CMAKE_CURRENT_BINARY_DIR}/audio-extra-test.wav")
    add_executable(audio_buffer_test runtime/audio_buffer_test.c
        "${CMAKE_CURRENT_LIST_DIR}/../runner/host_stream.c"
        "${CMAKE_CURRENT_LIST_DIR}/../runner/engine_worker.c")
    target_include_directories(audio_buffer_test PRIVATE
        "${CMAKE_CURRENT_LIST_DIR}/../runner")
    genesisrecomp_target_sdl(audio_buffer_test)
    if(UNIX)
        target_link_libraries(audio_buffer_test PRIVATE m)
    endif()
    add_test(NAME audio_buffer COMMAND audio_buffer_test "${CMAKE_CURRENT_BINARY_DIR}/audio-buffer-test.wav")
endif()

include("${CMAKE_CURRENT_LIST_DIR}/../cmake/GenesisRecompRunner.cmake")
add_executable(local_states_test runtime/local_states_test.c
    "${CMAKE_CURRENT_LIST_DIR}/../runner/rb_capture.c"
    "${CMAKE_CURRENT_LIST_DIR}/../runner/local_states.c"
    "${CMAKE_CURRENT_LIST_DIR}/../runner/overlay_draw.c")
target_include_directories(local_states_test PRIVATE
    "${CMAKE_CURRENT_LIST_DIR}/../runner")
target_compile_definitions(local_states_test PRIVATE GENESIS_LOCAL_HISTORY_LIMIT=262144)
target_link_libraries(local_states_test PRIVATE retcomm_rbengine)
add_test(NAME local_states COMMAND local_states_test "${CMAKE_CURRENT_BINARY_DIR}/")

add_executable(render_adapter_test runtime/render_adapter_test.c
    "${CMAKE_CURRENT_LIST_DIR}/../runner/video/render_adapter.c")
target_include_directories(render_adapter_test PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../runner/video")
add_test(NAME render_adapter COMMAND render_adapter_test)

add_executable(load_hold_test runtime/load_hold_test.c
    "${CMAKE_CURRENT_LIST_DIR}/../runner/load_hold.c"
    "${CMAKE_CURRENT_LIST_DIR}/../runner/overlay_draw.c")
target_include_directories(load_hold_test PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../runner")
add_test(NAME load_hold COMMAND load_hold_test)

add_executable(owner_review_test runtime/owner_review_test.c)
target_include_directories(owner_review_test PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../runner")
# The bridge is compiled only into review builds (cmd_server_stub.c).
target_compile_definitions(owner_review_test PRIVATE GENESIS_REVIEW_INTERFACE=1)
if(WIN32)
    target_link_libraries(owner_review_test PRIVATE ws2_32)
endif()
add_test(NAME owner_review COMMAND owner_review_test)

add_executable(host_state_test runtime/host_state_test.c)
target_include_directories(host_state_test PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../runner")
genesisrecomp_target_sdl(host_state_test)
if(MSVC)
    target_compile_definitions(host_state_test PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
add_test(NAME host_state COMMAND host_state_test "${CMAKE_CURRENT_BINARY_DIR}")

add_executable(host_state_link_test runtime/host_state_link_test.c)
target_include_directories(host_state_link_test PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../runner")
genesisrecomp_target_sdl(host_state_link_test)
add_test(NAME host_state_link COMMAND host_state_link_test "${CMAKE_CURRENT_BINARY_DIR}")
set_tests_properties(host_state_link PROPERTIES SKIP_RETURN_CODE 77)

# Both fixtures include production sources directly for allocator interception.
# Do not also link retcomm_rbengine or compile rb_capture.c into these targets.
foreach(_fixture rb_capture state_crc)
    add_executable(${_fixture}_test runtime/${_fixture}_test.c)
    target_compile_features(${_fixture}_test PRIVATE c_std_11)
    target_include_directories(${_fixture}_test PRIVATE
        "${CMAKE_CURRENT_LIST_DIR}/../runner"
        "${CMAKE_CURRENT_LIST_DIR}/../external/rbengine/include")
    if(MSVC)
        target_compile_definitions(${_fixture}_test PRIVATE _CRT_SECURE_NO_WARNINGS)
        target_compile_options(${_fixture}_test PRIVATE /W4 /WX)
    else()
        target_compile_options(${_fixture}_test PRIVATE -Wall -Wextra -Werror)
    endif()
    add_test(NAME ${_fixture} COMMAND ${_fixture}_test)
endforeach()

add_executable(frame_pacer_test runtime/frame_pacer_test.c)
target_include_directories(frame_pacer_test PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../runner")
if(MSVC)
    target_compile_options(frame_pacer_test PRIVATE /UNDEBUG)
else()
    target_compile_options(frame_pacer_test PRIVATE -UNDEBUG)
    target_link_libraries(frame_pacer_test PRIVATE m)
endif()
add_test(NAME frame_pacer COMMAND frame_pacer_test)
add_executable(audio_drc_test runtime/audio_drc_test.c)
target_include_directories(audio_drc_test PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../runner")
if(MSVC)
    target_compile_options(audio_drc_test PRIVATE /UNDEBUG)
else()
    target_compile_options(audio_drc_test PRIVATE -UNDEBUG)
    target_link_libraries(audio_drc_test PRIVATE m)
endif()
add_test(NAME audio_drc COMMAND audio_drc_test)

find_package(Python3 QUIET COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
    add_test(NAME paired_benchmark_gate COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_LIST_DIR}/runtime/test_paired_benchmark.py")
    if(TARGET diagnostic_replay_test)
        add_test(NAME diagnostic_replay COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_LIST_DIR}/runtime/test_diagnostic_replay.py"
            --fixture "$<TARGET_FILE:diagnostic_replay_test>")
    endif()
    add_test(NAME segacd_owned_extract COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_LIST_DIR}/../tools/segacd/test_sgcd_owned_extract.py")
    add_test(NAME segacd_disc_converter COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_LIST_DIR}/../tools/segacd/test_disc_image.py")
    add_test(NAME segacd_owned_media COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_LIST_DIR}/../tools/segacd/test_owned_media.py")
    find_package(Git QUIET)
    if(GIT_FOUND)
        add_test(NAME build_info COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_LIST_DIR}/tools/test_build_info.py"
            --cmake "${CMAKE_COMMAND}" --git "${GIT_EXECUTABLE}")
    endif()
    add_test(NAME disasm_inline_tables COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_LIST_DIR}/tools/test_disasm_inline_tables.py")
    add_test(NAME sonic_disassembly_provenance COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_LIST_DIR}/tools/test_sonic_disassembly.py")
    add_test(NAME package_title_notices COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_LIST_DIR}/tools/test_package_title.py")
    if(TARGET GenesisRecomp)
        add_test(NAME expansion_generation COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_LIST_DIR}/tools/test_expansion_generation.py"
            --recompiler "$<TARGET_FILE:GenesisRecomp>")
        add_test(NAME cli_strict COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_LIST_DIR}/tools/test_cli_strict.py"
            --recompiler "$<TARGET_FILE:GenesisRecomp>")
        set(_binary_outputs_tools)
        if(TARGET M68kModuleRecomp)
            list(APPEND _binary_outputs_tools --module-recompiler "$<TARGET_FILE:M68kModuleRecomp>")
        endif()
        if(TARGET GenesisZ80Recomp)
            list(APPEND _binary_outputs_tools --z80-recompiler "$<TARGET_FILE:GenesisZ80Recomp>")
        endif()
        add_test(NAME binary_outputs COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_LIST_DIR}/tools/test_binary_outputs.py"
            --recompiler "$<TARGET_FILE:GenesisRecomp>" --cc "${CMAKE_C_COMPILER}"
            ${_binary_outputs_tools})
    endif()
    add_test(NAME mem_trace_sites COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_LIST_DIR}/tools/test_mem_trace_sites.py")
    if(NOT MSVC)
        add_test(NAME sram_refused COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_LIST_DIR}/tools/test_sram_refused.py"
            --cc "${CMAKE_C_COMPILER}" --cxx "${CMAKE_CXX_COMPILER}")
        set_tests_properties(sram_refused PROPERTIES SKIP_RETURN_CODE 77)
        add_test(NAME sram_link COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_LIST_DIR}/tools/test_sram_link.py"
            --cc "${CMAKE_C_COMPILER}" --cxx "${CMAKE_CXX_COMPILER}")
        set_tests_properties(sram_link PROPERTIES SKIP_RETURN_CODE 77)
        add_test(NAME state_save_kept COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_LIST_DIR}/tools/test_state_save_kept.py"
            --cc "${CMAKE_C_COMPILER}")
        set_tests_properties(state_save_kept PROPERTIES SKIP_RETURN_CODE 77)
    endif()
    add_test(NAME generated_input_paths COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_LIST_DIR}/tools/test_generated_paths.py"
        --cmake "${CMAKE_COMMAND}" --generator "${CMAKE_GENERATOR}")
    if(NOT MSVC)
        add_test(NAME sram_autosave COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_LIST_DIR}/tools/test_sram_autosave.py"
            --cc "${CMAKE_C_COMPILER}" --cxx "${CMAKE_CXX_COMPILER}")
        set_tests_properties(sram_autosave PROPERTIES SKIP_RETURN_CODE 77)
        add_test(NAME rb_load_torn COMMAND "${Python3_EXECUTABLE}"
            "${CMAKE_CURRENT_LIST_DIR}/tools/test_rb_load_torn.py"
            --cc "${CMAKE_C_COMPILER}" --cxx "${CMAKE_CXX_COMPILER}")
        set_tests_properties(rb_load_torn PROPERTIES SKIP_RETURN_CODE 77)
    endif()
endif()

add_executable(input_script_party_test runtime/input_script_party_test.c
    "${CMAKE_CURRENT_LIST_DIR}/../runner/input_script.c")
target_include_directories(input_script_party_test PRIVATE
    "${CMAKE_CURRENT_LIST_DIR}/../runner" "${CMAKE_CURRENT_LIST_DIR}/../runner/include")
add_test(NAME input_script_party COMMAND input_script_party_test
    "${CMAKE_CURRENT_LIST_DIR}/runtime/input_script_party.input"
    "${CMAKE_CURRENT_LIST_DIR}/runtime/input_script_invalid_a7.input"
    "${CMAKE_CURRENT_LIST_DIR}/runtime/input_script_invalid_restart.input")
add_executable(input_script_parse_test runtime/input_script_parse_test.c
    "${CMAKE_CURRENT_LIST_DIR}/../runner/input_script.c")
target_include_directories(input_script_parse_test PRIVATE
    "${CMAKE_CURRENT_LIST_DIR}/../runner" "${CMAKE_CURRENT_LIST_DIR}/../runner/include")
add_test(NAME input_script_parse COMMAND input_script_parse_test
    "${CMAKE_CURRENT_BINARY_DIR}/input_script_parse.input")

# Shared GameVideo behavior is covered by game_video_frame_test's neutral
# synthetic adapter. Title renderers and their tests belong to their titles.
add_executable(tile_row_test runtime/tile_row_test.c)
target_include_directories(tile_row_test PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../runner")
add_test(NAME tile_row COMMAND tile_row_test)
add_executable(vdp_compose_test runtime/vdp_compose_test.c)
target_include_directories(vdp_compose_test PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../runner")
add_test(NAME vdp_compose COMMAND vdp_compose_test)
add_executable(graphics_derivation_test runtime/graphics_derivation_test.c)
target_compile_features(graphics_derivation_test PRIVATE c_std_11)
add_test(NAME graphics_derivation COMMAND graphics_derivation_test)
foreach(_digest_variant fast reference)
    add_executable(rb_digest_${_digest_variant}_test runtime/rb_digest_test.c)
    target_include_directories(rb_digest_${_digest_variant}_test PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../runner")
    if(_digest_variant STREQUAL "reference")
        target_compile_definitions(rb_digest_${_digest_variant}_test PRIVATE GENESIS_FAST_RB_DIGEST=0)
    endif()
    add_test(NAME rb_digest_${_digest_variant} COMMAND rb_digest_${_digest_variant}_test)
endforeach()

# Snapshottable game fiber (runner/fiber_compat.c + vendored minicoro):
# save/restore/reset contract the rollback netplay core depends on.
include("${CMAKE_CURRENT_LIST_DIR}/../cmake/GenesisRecompRunner.cmake")
add_executable(fiber_snapshot_test runtime/fiber_snapshot_test.c
    "${CMAKE_CURRENT_LIST_DIR}/../runner/fiber_compat.c")
target_include_directories(fiber_snapshot_test PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../runner")
genesisrecomp_runner_target(fiber_snapshot_test)
add_test(NAME fiber_snapshot COMMAND fiber_snapshot_test)

if(TARGET ${GENESIS_SDL_TARGET})
    add_executable(load_hold_gamepad_test runtime/load_hold_gamepad_test.c
        "${CMAKE_CURRENT_LIST_DIR}/../runner/gamepad.c"
        "${CMAKE_CURRENT_LIST_DIR}/../runner/input_map.c"
        "${CMAKE_CURRENT_LIST_DIR}/../runner/load_hold.c"
        "${CMAKE_CURRENT_LIST_DIR}/../runner/overlay_draw.c")
    target_include_directories(load_hold_gamepad_test PRIVATE
        "${CMAKE_CURRENT_LIST_DIR}/../runner"
        "${CMAKE_CURRENT_LIST_DIR}/../runner/include"
        "${CMAKE_CURRENT_LIST_DIR}/../runner/external/clowncommon"
        ${SDL2_PARENT_INCLUDE_DIRS})
    target_compile_definitions(load_hold_gamepad_test PRIVATE OWN_BACKEND=1)
    genesisrecomp_target_sdl(load_hold_gamepad_test)
    genesisrecomp_runner_target(load_hold_gamepad_test)
    add_test(NAME load_hold_gamepad COMMAND load_hold_gamepad_test)

    add_executable(pad_identity_test runtime/pad_identity_test.c
        "${CMAKE_CURRENT_LIST_DIR}/../runner/input_map.c"
        "${CMAKE_CURRENT_LIST_DIR}/../runner/app_config.c")
    target_include_directories(pad_identity_test PRIVATE
        "${CMAKE_CURRENT_LIST_DIR}/../runner"
        "${CMAKE_CURRENT_LIST_DIR}/../runner/include"
        "${CMAKE_CURRENT_LIST_DIR}/../runner/external/clowncommon"
        ${SDL2_PARENT_INCLUDE_DIRS})
    target_compile_definitions(pad_identity_test PRIVATE OWN_BACKEND=1)
    genesisrecomp_target_sdl(pad_identity_test)
    genesisrecomp_runner_target(pad_identity_test)
    add_test(NAME pad_identity COMMAND pad_identity_test "${CMAKE_CURRENT_BINARY_DIR}/pad-identity-test.ini")

    add_executable(window_events_test runtime/window_events_test.c
        "${CMAKE_CURRENT_LIST_DIR}/../runner/fiber_compat.c")
    target_include_directories(window_events_test PRIVATE
        "${CMAKE_CURRENT_LIST_DIR}/../runner" ${SDL2_PARENT_INCLUDE_DIRS})
    genesisrecomp_target_sdl(window_events_test)
    genesisrecomp_runner_target(window_events_test)
    add_test(NAME window_events COMMAND window_events_test)

    add_executable(sdl_compat_test runtime/sdl_compat_test.c)
    target_compile_features(sdl_compat_test PRIVATE c_std_11)
    target_include_directories(sdl_compat_test PRIVATE ${SDL2_PARENT_INCLUDE_DIRS})
    genesisrecomp_target_sdl(sdl_compat_test)
    add_test(NAME sdl_compat COMMAND sdl_compat_test)
    if(WIN32)
        set_tests_properties(window_events PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=windows;SDL_AUDIODRIVER=dummy")
    endif()
endif()

add_executable(vdp_sprite_limit_test runtime/vdp_sprite_limit_test.c
    "${CMAKE_CURRENT_LIST_DIR}/../runner/video/genesis_vdp.c")
target_include_directories(vdp_sprite_limit_test PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../runner/video")
add_test(NAME vdp_sprite_limit COMMAND vdp_sprite_limit_test)

add_executable(vdp_host_sprite_test runtime/vdp_host_sprite_test.c
    "${CMAKE_CURRENT_LIST_DIR}/../runner/video/genesis_vdp.c"
    "${CMAKE_CURRENT_LIST_DIR}/../runner/video/genesis_machine.c"
    "${CMAKE_CURRENT_LIST_DIR}/../runner/genesis_stage.c"
    "${CMAKE_CURRENT_LIST_DIR}/../runner/external/superzazu/z80.c")
target_include_directories(vdp_host_sprite_test PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../runner/video"
    "${CMAKE_CURRENT_LIST_DIR}/../runner" "${CMAKE_CURRENT_LIST_DIR}/../runner/external/superzazu")
add_test(NAME vdp_host_sprite COMMAND vdp_host_sprite_test)
add_executable(vdp_host_sprite_batched_test runtime/vdp_host_sprite_test.c
    "${CMAKE_CURRENT_LIST_DIR}/../runner/video/genesis_vdp.c"
    "${CMAKE_CURRENT_LIST_DIR}/../runner/video/genesis_machine.c"
    "${CMAKE_CURRENT_LIST_DIR}/../runner/genesis_stage.c"
    "${CMAKE_CURRENT_LIST_DIR}/../runner/external/superzazu/z80.c")
target_include_directories(vdp_host_sprite_batched_test PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../runner/video"
    "${CMAKE_CURRENT_LIST_DIR}/../runner" "${CMAKE_CURRENT_LIST_DIR}/../runner/external/superzazu")
target_compile_definitions(vdp_host_sprite_batched_test PRIVATE GENESIS_BATCHED_PLANES=1)
add_test(NAME vdp_host_sprite_batched COMMAND vdp_host_sprite_batched_test)
add_executable(expansion_rom_test runtime/expansion_rom_test.c)
target_include_directories(expansion_rom_test PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../runner/video")
add_test(NAME expansion_rom COMMAND expansion_rom_test)

add_executable(expansion_ram_test runtime/expansion_ram_test.c
    "${CMAKE_CURRENT_LIST_DIR}/../runner/video/genesis_bus.c")
target_include_directories(expansion_ram_test PRIVATE
    "${CMAKE_CURRENT_LIST_DIR}/../runner/video"
    "${CMAKE_CURRENT_LIST_DIR}/../runner")
add_test(NAME expansion_ram COMMAND expansion_ram_test)

add_executable(genesis_bus_sram_test runtime/genesis_bus_sram_test.c)
target_include_directories(genesis_bus_sram_test PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../runner/video")
add_test(NAME genesis_bus_sram COMMAND genesis_bus_sram_test)

add_executable(genesis_machine_sram_state_test
    runtime/genesis_machine_sram_state_test.c
    "${CMAKE_CURRENT_LIST_DIR}/../runner/video/genesis_machine.c"
    "${CMAKE_CURRENT_LIST_DIR}/../runner/genesis_stage.c")
target_include_directories(genesis_machine_sram_state_test PRIVATE
    "${CMAKE_CURRENT_LIST_DIR}/../runner"
    "${CMAKE_CURRENT_LIST_DIR}/../runner/video"
    "${CMAKE_CURRENT_LIST_DIR}/../runner/external/superzazu")
add_test(NAME genesis_machine_sram_state COMMAND genesis_machine_sram_state_test)

if(EXISTS "${CMAKE_SOURCE_DIR}/recomp-ui/src/recomp_launcher.h")
    if(TARGET ${GENESIS_SDL_TARGET})
        add_executable(party_input_test runtime/party_input_test.c
            "${CMAKE_CURRENT_LIST_DIR}/../runner/gamepad.c"
            "${CMAKE_CURRENT_LIST_DIR}/../runner/app_config.c"
            "${CMAKE_SOURCE_DIR}/recomp-ui/src/common/recomp_runtime_ui.c"
            "${CMAKE_SOURCE_DIR}/recomp-ui/src/common/recomp_runtime_settings.c"
            "${CMAKE_SOURCE_DIR}/recomp-ui/src/consoles/genesis/genesis_binds.c")
        # The runtime menu takes its colours from here in current recomp-ui.
        if(EXISTS "${CMAKE_SOURCE_DIR}/recomp-ui/src/common/launcher_theme_overrides.c")
            target_sources(party_input_test PRIVATE "${CMAKE_SOURCE_DIR}/recomp-ui/src/common/launcher_theme_overrides.c")
        endif()
        target_include_directories(party_input_test PRIVATE
            "${CMAKE_CURRENT_LIST_DIR}/../runner"
            "${CMAKE_CURRENT_LIST_DIR}/../runner/include"
            "${CMAKE_CURRENT_LIST_DIR}/../runner/external/clowncommon"
            "${CMAKE_SOURCE_DIR}/recomp-ui/src"
            "${CMAKE_SOURCE_DIR}/recomp-ui/src/common"
            "${CMAKE_SOURCE_DIR}/recomp-ui/src/platform"
            ${SDL2_PARENT_INCLUDE_DIRS})
        genesisrecomp_target_sdl(party_input_test)
        set(_sdl_runtime ${GENESIS_SDL_TARGET})
        if(GENESIS_SDL_BACKEND STREQUAL "SDL3")
            set(_sdl_runtime SDL3::SDL3-shared)
            # The launcher sources' SDL3 switch. They include SDL_main.h too, and the test has its own main.
            target_compile_definitions(party_input_test PRIVATE LNG_SDL3=1 SDL_MAIN_HANDLED=)
        endif()
        if(WIN32 AND TARGET ${_sdl_runtime})
            add_custom_command(TARGET party_input_test POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
                "$<TARGET_FILE:${_sdl_runtime}>" "$<TARGET_FILE_DIR:party_input_test>" VERBATIM)
        endif()
        add_test(NAME party_input COMMAND party_input_test "${CMAKE_CURRENT_BINARY_DIR}/party-input-test.ini")
    endif()
    add_executable(video_mod_test runtime/video_mod_test.c "${CMAKE_CURRENT_LIST_DIR}/../runner/app_config.c")
    # Exercise the real launcher model with the consumer's actual compile gate:
    # a working provider alone does not guarantee the Mods entry is visible.
    target_sources(video_mod_test PRIVATE
        "${CMAKE_SOURCE_DIR}/recomp-ui/src/common/launcher_model.c"
        "${CMAKE_SOURCE_DIR}/recomp-ui/src/common/crc32.c"
        "${CMAKE_SOURCE_DIR}/recomp-ui/src/common/sha256.c"
        "${CMAKE_SOURCE_DIR}/recomp-ui/src/common/sha1.c"
        "${CMAKE_SOURCE_DIR}/recomp-ui/src/common/ips_patch.c"
        "${CMAKE_SOURCE_DIR}/recomp-ui/src/consoles/psx/memcard_format.c")
    target_compile_definitions(video_mod_test PRIVATE RECOMP_LAUNCHER=1
        RECOMP_UI_ENABLE_MODS=$<BOOL:${RECOMP_UI_ENABLE_MODS}>)
    if(RECOMP_UI_ENABLE_MODS)
        target_compile_definitions(video_mod_test PRIVATE EXPECT_CUSTOM_VIDEO_MODS=1)
    endif()
    target_include_directories(video_mod_test PRIVATE
        "${CMAKE_CURRENT_LIST_DIR}/../runner"
        "${CMAKE_CURRENT_LIST_DIR}/../runner/external/clowncommon"
        "${CMAKE_SOURCE_DIR}/recomp-ui/src/common"
        "${CMAKE_SOURCE_DIR}/recomp-ui/src")
    add_test(NAME video_mod COMMAND video_mod_test "${CMAKE_CURRENT_BINARY_DIR}/video-mod-test.ini")
endif()

# A failed settings save keeps the previous file. RLIMIT_FSIZE injects the
# mid-write failure, so this is POSIX only.
if(NOT WIN32)
    add_executable(app_config_save_test runtime/app_config_save_test.c "${CMAKE_CURRENT_LIST_DIR}/../runner/app_config.c")
    target_compile_definitions(app_config_save_test PRIVATE GENESIS_PRELOADED_MODS_STUBS=1)
    target_include_directories(app_config_save_test PRIVATE
        "${CMAKE_CURRENT_LIST_DIR}/../runner"
        "${CMAKE_CURRENT_LIST_DIR}/../runner/external/clowncommon")
    add_test(NAME app_config_save COMMAND app_config_save_test "${CMAKE_CURRENT_BINARY_DIR}/app-config-save-test.ini")
endif()

add_executable(app_config_store_test runtime/app_config_store_test.c "${CMAKE_CURRENT_LIST_DIR}/../runner/app_config.c")
target_compile_definitions(app_config_store_test PRIVATE GENESIS_PRELOADED_MODS_STUBS=1)
if(NOT WIN32)
    target_compile_definitions(app_config_store_test PRIVATE fchmod=app_config_test_fchmod)
endif()
target_include_directories(app_config_store_test PRIVATE
    "${CMAKE_CURRENT_LIST_DIR}/../runner"
    "${CMAKE_CURRENT_LIST_DIR}/../runner/external/clowncommon")
add_test(NAME app_config_store COMMAND app_config_store_test "${CMAKE_CURRENT_BINARY_DIR}/app-config-store-test.ini")

add_executable(console_capture_test runtime/console_capture_test.c "${CMAKE_CURRENT_LIST_DIR}/../runner/console_capture.c")
target_include_directories(console_capture_test PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../runner")
if(NOT WIN32)
    find_package(Threads REQUIRED)
    target_link_libraries(console_capture_test PRIVATE Threads::Threads)
endif()
add_test(NAME console_capture COMMAND console_capture_test "${CMAKE_CURRENT_BINARY_DIR}/console-capture-test.txt")

# POSIX only: the failed save is injected with RLIMIT_FSIZE.
if(NOT WIN32)
    add_executable(cheats_save_test runtime/cheats_save_test.c "${CMAKE_CURRENT_LIST_DIR}/../runner/cheats.c"
        "${CMAKE_CURRENT_LIST_DIR}/../runner/host_atomic_file.c")
    target_include_directories(cheats_save_test PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../runner")
    # Fault hooks (fgets, ferror, fclose, realpath) for cheats.c; see the header.
    target_compile_options(cheats_save_test PRIVATE
        -include "${CMAKE_CURRENT_LIST_DIR}/runtime/cheats_save_faults.h")
    add_test(NAME cheats_save COMMAND cheats_save_test "${CMAKE_CURRENT_BINARY_DIR}/cheats-save-test")
endif()
# A cheat file in a folder with a non-ASCII name (ANSI code page on Windows).
add_executable(cheats_save_path_test runtime/cheats_save_path_test.c "${CMAKE_CURRENT_LIST_DIR}/../runner/cheats.c"
    "${CMAKE_CURRENT_LIST_DIR}/../runner/host_atomic_file.c")
target_include_directories(cheats_save_path_test PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../runner")
add_test(NAME cheats_save_path COMMAND cheats_save_path_test "${CMAKE_CURRENT_BINARY_DIR}/cheats-save-path-test")
set_tests_properties(cheats_save_path PROPERTIES SKIP_RETURN_CODE 77)

set(RECOMP_SRC "${CMAKE_CURRENT_LIST_DIR}/../recompiler/src")
add_executable(main_cpu_clock_test runtime/main_cpu_clock_test.c)
if(MSVC)
    target_compile_options(main_cpu_clock_test PRIVATE /UNDEBUG)
else()
    target_compile_options(main_cpu_clock_test PRIVATE -UNDEBUG)
endif()
add_test(NAME main_cpu_clock COMMAND main_cpu_clock_test)
add_executable(native_interrupt_frame_test runtime/native_interrupt_frame_test.c)
if(MSVC)
    target_compile_options(native_interrupt_frame_test PRIVATE /UNDEBUG)
else()
    target_compile_options(native_interrupt_frame_test PRIVATE -UNDEBUG)
endif()
add_test(NAME native_interrupt_frame COMMAND native_interrupt_frame_test)
add_executable(mem_trace_test runtime/mem_trace_test.c)
if(MSVC)
    target_compile_options(mem_trace_test PRIVATE /UNDEBUG)
else()
    target_compile_options(mem_trace_test PRIVATE -UNDEBUG)
endif()
add_test(NAME mem_trace COMMAND mem_trace_test)

function(genesisrecomp_configure_test TARGET)
    target_include_directories(${TARGET} PRIVATE "${RECOMP_SRC}")
    if(MSVC)
        target_compile_definitions(${TARGET} PRIVATE _CRT_SECURE_NO_WARNINGS)
        target_compile_options(${TARGET} PRIVATE /W3 /wd4996)
    endif()
endfunction()

function(genesisrecomp_register_test TARGET)
    genesisrecomp_configure_test(${TARGET})
    string(REGEX REPLACE "_test$" "" TEST_NAME "${TARGET}")
    add_test(NAME ${TEST_NAME} COMMAND ${TARGET})
endfunction()

set(GENESISRECOMP_DECODER_SOURCES
    "${RECOMP_SRC}/m68k_decoder.c"
    "${RECOMP_SRC}/rom_parser.c"
)

add_executable(rom_parser_test
    harness/rom_parser_test.c
    "${RECOMP_SRC}/rom_parser.c"
)
genesisrecomp_register_test(rom_parser_test)

add_executable(l1_decoder_test
    harness/l1_decoder_test.c
    ${GENESISRECOMP_DECODER_SOURCES}
)
genesisrecomp_configure_test(l1_decoder_test)

# ---------------------------------------------------------------------------
# m68k_validator_test â€” synthetic legality fixtures (Phase 5).
# ---------------------------------------------------------------------------
add_executable(m68k_validator_test
    harness/m68k_validator_test.c
    ${GENESISRECOMP_DECODER_SOURCES}
    "${RECOMP_SRC}/m68k_validator.c"
)
genesisrecomp_register_test(m68k_validator_test)

# ---------------------------------------------------------------------------
# m68k_decoder_synth_test â€” synthetic decoder fixtures for instruction
# forms Sonic's disasm doesn't exercise (MOVE_CCR/SR direction, CMPM,
# immediate-to-CCR/SR, ADDX/SUBX memory-predec, etc.). Grows phase-by-phase.
# ---------------------------------------------------------------------------
add_executable(m68k_decoder_synth_test
    harness/m68k_decoder_synth_test.c
    ${GENESISRECOMP_DECODER_SOURCES}
)
genesisrecomp_register_test(m68k_decoder_synth_test)

# ---------------------------------------------------------------------------
# codegen_diag_test â€” unit smoke test for the diagnostics module.
# Exercises codegen_diag directly without spinning up a ROM/codegen
# pipeline; ensures recording, counting, and summary stay correct as
# new diag kinds are added in later phases.
# ---------------------------------------------------------------------------
add_executable(codegen_diag_test
    harness/codegen_diag_test.c
    ${GENESISRECOMP_DECODER_SOURCES}
    "${RECOMP_SRC}/codegen_diag.c"
)
genesisrecomp_register_test(codegen_diag_test)

# ---------------------------------------------------------------------------
# return_capture_test â€” all-path proof for callees that consume JSR return PCs.
# ---------------------------------------------------------------------------
add_executable(return_capture_test
    harness/return_capture_test.c
    ${GENESISRECOMP_DECODER_SOURCES}
    "${CMAKE_CURRENT_LIST_DIR}/../external/m68k-recomp-core/profiles/genesis/return_capture.c"
)
genesisrecomp_register_test(return_capture_test)
target_include_directories(return_capture_test PRIVATE
    "${CMAKE_CURRENT_LIST_DIR}/../external/m68k-recomp-core/profiles/genesis"
)

# ---------------------------------------------------------------------------
# m68k_effective_address_test â€” brief-extension W/L index semantics shared by
# generated code and the clean-room Tier-3 interpreter.
# ---------------------------------------------------------------------------
add_executable(m68k_effective_address_test
    harness/m68k_effective_address_test.c
)
genesisrecomp_register_test(m68k_effective_address_test)
target_include_directories(m68k_effective_address_test PRIVATE
    "${CMAKE_CURRENT_LIST_DIR}/../runner/include"
)

# The pure generator/runtime gates remain usable without an SDL development
# package. Enable the host-worker ownership fixtures on SDL-equipped targets.
option(GENESIS_ENGINE_WORK_TESTS "Build SDL host-worker ownership fixtures" OFF)
if(GENESIS_ENGINE_WORK_TESTS)
    include("${CMAKE_CURRENT_LIST_DIR}/runtime/engine_work.cmake")
    include("${CMAKE_CURRENT_LIST_DIR}/runtime/audio_work.cmake")
endif()

# The frozen pre-extraction PSG is an independent scalar reference. The live
# wrapper and matching producer fixtures use the same providers as the game.
get_property(_integration_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
foreach(_target IN LISTS _integration_targets)
  get_target_property(_integration_type ${_target} TYPE)
  if(_integration_type STREQUAL "UTILITY")
    continue()
  endif()
  get_target_property(_sources ${_target} SOURCES)
  if("${_sources}" MATCHES "runner/audio/sn76489[.]c")
    target_link_libraries(${_target} PRIVATE sega-psg::core)
  endif()
  if("${_sources}" MATCHES "replay_writer[.]c")
    target_link_libraries(${_target} PRIVATE recomp-diagnostics-core::core)
  endif()
  if("${_sources}" MATCHES "(host_atomic_file|persist_writer)[.](c|cpp)")
    target_link_libraries(${_target} PRIVATE recomp-persistence-core::core)
  endif()
  if("${_sources}" MATCHES "(runner/audio[.]c|runtime/audio_buffer_test[.]c)")
    target_link_libraries(${_target} PRIVATE recomp-audio::core)
  endif()
  if("${_sources}" MATCHES "evidence_ownership_test[.]c")
    target_sources(${_target} PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../runner/build_quality.c")
    _genesisrecomp_build_info(${_target})
    target_compile_definitions(${_target} PRIVATE
      GENESIS_BUILD_PROFILE="${GENESIS_BUILD_PROFILE}" GENESIS_EXECUTION_PROFILE="${GENESIS_EXECUTION_PROFILE}")
  endif()
  if("${_sources}" MATCHES "gamepad[.]c")
    target_link_libraries(${_target} PRIVATE recomp-input::core)
  endif()
  target_compile_definitions(${_target} PRIVATE GENESIS_PRELOADED_MODS_STUBS=1)
  if("${_sources}" MATCHES "mod_transaction[.]c")
    target_link_libraries(${_target} PRIVATE recomp-mod-core::core)
  endif()
endforeach()
target_link_libraries(frame_pacer_test PRIVATE retro-runtime::presentation)
target_link_libraries(audio_drc_test PRIVATE recomp-audio::core)
if(TARGET replay_hash_test)
  # This fixture includes replay_writer.c itself, so source-list matching
  # cannot discover its provider's headers or link dependency.
  target_link_libraries(replay_hash_test PRIVATE recomp-diagnostics-core::core)
endif()
