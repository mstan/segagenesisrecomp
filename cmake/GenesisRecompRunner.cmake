# Shared Genesis runner: source list and target requirements.
#
# This file is the engine's single statement of which runner translation
# units a game executable must compile, and which build settings the runner
# needs from the executable that links it.
#
#   genesisrecomp_runner_sources(<out-var>
#       [TRACE <bool>]            # cmd_server + frame_snapshots, else the stub
#       [REVERSE_DEBUG <bool>])   # reverse_debug.c
#   genesisrecomp_runner_target(<target>)
#       # applies the runner's link/compile requirements to <target>
#
# GENESIS_RUNNER_CORE_SOURCES lists the unconditional core (paths relative to
# runner/). A game adopting this module replaces its hand-maintained list with
#   genesisrecomp_runner_sources(RUNNER_SOURCES TRACE ${GEN_ENABLE_TRACE} ...)
# and calls genesisrecomp_runner_target() on every runner executable.
#
# Unmigrated consumers.  Game repositories that still list runner sources by
# hand keep building when the engine adds a core translation unit: every
# consumer includes GenesisRecompGenerated.cmake, which includes this file,
# and a deferred reconciler then visits each executable in that directory
# that compiles runner/glue.c (i.e. links the runner), appends any core
# source it does not already list, and applies genesisrecomp_runner_target().
# Reconciliation is idempotent, adds nothing to targets already using this
# module, and prints one STATUS line per target it had to complete so the
# game repository can migrate.

include_guard(GLOBAL)
include("${CMAKE_CURRENT_LIST_DIR}/GenesisBuildProfile.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/GenesisRecompWindows.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/SharedCoreIntegration.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/GenesisRecompZ80.cmake")
include("${CMAKE_CURRENT_LIST_DIR}/GenesisRecompOptimization.cmake")
option(GENESIS_FM_BLOCK_SAMPLES "Batch faithful FM samples between register writes" ON)
option(GENESIS_FAST_RB_DIGEST "Use portable XXH64 for complete rollback section bytes" ON)
option(GENESIS_ENGINE_WORKERS "Allow same-drain synthesis of the opted-in FM shadow on a host worker" ON)
set(GENESIS_VDP_PLANE_IMPL "BATCHED" CACHE STRING "VDP scanline renderer (planes, sprites and composition)")
set_property(CACHE GENESIS_VDP_PLANE_IMPL PROPERTY STRINGS SCALAR BATCHED)
if(NOT GENESIS_VDP_PLANE_IMPL MATCHES "^(SCALAR|BATCHED)$")
    message(FATAL_ERROR "GENESIS_VDP_PLANE_IMPL must be SCALAR or BATCHED")
endif()
message(STATUS "Genesis VDP planes = ${GENESIS_VDP_PLANE_IMPL} (build-fixed)")

get_filename_component(GENESIS_RUNNER_ENGINE_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(_genesis_rbe_root "${GENESIS_RUNNER_ENGINE_ROOT}/external/rbengine")
if(NOT EXISTS "${_genesis_rbe_root}/CMakeLists.txt")
    message(FATAL_ERROR "Local rewind needs external/rbengine; initialize that submodule")
endif()
set(RBE_BUILD_TESTS OFF CACHE BOOL "" FORCE)
if(NOT TARGET retcomm_rbengine)
    add_subdirectory("${_genesis_rbe_root}" "${CMAKE_BINARY_DIR}/rbengine" EXCLUDE_FROM_ALL)
endif()

set(GENESIS_RUNNER_CORE_SOURCES
    main.c
    app_launcher.c
    android_host.c
    genesis_stage.c
    host_wait.c
    sim_step.c
    engine_worker.c
    host_stream.c
    host_atomic_file.c
    persist_writer.c
    mod_transaction.c
    preloaded_mods.cpp
    rb_state.c
    rb_capture.c
    rb_probe.c
    local_states.c
    load_hold.c
    overlay_draw.c
    perf_overlay.c
    pause_menu.c
    cheats.c
    audio.c
    glue.c
    runtime_evidence.c
    build_quality.c
    diagnostic_replay.c
    replay_writer.c
    console_capture.c
    online_diagnostics.c
    fiber_compat.c
    crash_report.c
    input_script.c
    gamepad.c
    input_map.c
    app_config.c
    chip_trace.c
    cosim_state.c
    audio/event_queue.c
    audio/ym2612_ymfm.cpp
    external/ymfm/src/ymfm_opn.cpp
    external/ymfm/src/ymfm_ssg.cpp
    external/ymfm/src/ymfm_adpcm.cpp
    external/ymfm/src/ymfm_pcm.cpp
    audio/sn76489.c
    audio/mixer.c
    audio/observability.c
    audio/audio_shadow.c
    sound/clone_driver_runtime.c
    audio/fm_shadow.cpp
    video/color_lut.c
    video/genesis_raster_jobs.c
    video/genesis_hd_gpu.c
    video/genesis_vdp.c
    video/genesis_bus.c
    video/genesis_machine.c
    external/superzazu/z80.c
    m68k_interp.c)

# Core sources an unmigrated consumer may be missing and that the reconciler
# is allowed to add. Everything else in the core list predates this module
# and is listed by every consumer; a consumer lacking one of those is a
# deliberate divergence the reconciler must not paper over.
set(GENESIS_RUNNER_RECONCILED_SOURCES
    app_launcher.c
    android_host.c
    rb_capture.c
    genesis_stage.c
    host_wait.c
    cosim_state.c
    sim_step.c
    engine_worker.c
    host_stream.c
    host_atomic_file.c
    persist_writer.c
    mod_transaction.c
    preloaded_mods.cpp
    rb_state.c
    rb_probe.c
    local_states.c
    load_hold.c
    overlay_draw.c
    perf_overlay.c
    pause_menu.c
    cheats.c
    runtime_evidence.c
    build_quality.c
    diagnostic_replay.c
    replay_writer.c
    console_capture.c
    online_diagnostics.c)
if(GENESIS_DEBUG_RINGS)
    list(APPEND GENESIS_RUNNER_RECONCILED_SOURCES frame_history.c)
endif()
list(APPEND GENESIS_RUNNER_RECONCILED_SOURCES video/genesis_raster_jobs.c video/genesis_hd_gpu.c sound/clone_driver_runtime.c)

function(genesisrecomp_runner_sources out_var)
    cmake_parse_arguments(GRS "" "TRACE;REVERSE_DEBUG" "" ${ARGN})
    set(GRS_TRACE "${GENESIS_DEBUG_RINGS}")
    set(_root "${GENESIS_RUNNER_ENGINE_ROOT}/runner")
    set(_list "")
    foreach(_s IN LISTS GENESIS_RUNNER_CORE_SOURCES)
        list(APPEND _list "${_root}/${_s}")
    endforeach()
    if(GRS_TRACE)
        list(APPEND _list "${_root}/cmd_server.c" "${_root}/frame_snapshots.c" "${_root}/frame_history.c")
    else()
        list(APPEND _list "${_root}/cmd_server_stub.c")
    endif()
    if(GRS_REVERSE_DEBUG)
        list(APPEND _list "${_root}/reverse_debug.c")
    endif()
    list(APPEND _list
        "${GENESIS_RUNNER_ENGINE_ROOT}/recompiler/src/m68k_decoder.c"
        "${GENESIS_RUNNER_ENGINE_ROOT}/recompiler/src/rom_parser.c")
    set(${out_var} "${_list}" PARENT_SCOPE)
endfunction()

# Build requirements the runner places on the executable that links it.
function(genesisrecomp_runner_target target)
    get_target_property(_machine ${target} GENESIS_MACHINE)
    if(_machine AND NOT _machine STREQUAL "genesis")
        genesisrecomp_z80_target(${target} CATALOG_ONLY)
    else()
        genesisrecomp_z80_target(${target})
    endif()
    target_compile_definitions(${target} PRIVATE
        GENESIS_BUILD_PROFILE="${GENESIS_BUILD_PROFILE}"
        GENESIS_PRELOADED_MODS=1
        GENESIS_EXECUTION_PROFILE="${GENESIS_EXECUTION_PROFILE}"
        GENESIS_LLE_BUILD=$<STREQUAL:${GENESIS_EXECUTION_PROFILE},lle>
        GENESIS_QA_STOP=$<STREQUAL:${GENESIS_EXECUTION_PROFILE},qa-stop>
        GENESIS_HD_JOBS=1
        GENESIS_FM_BLOCK_SAMPLES=$<BOOL:${GENESIS_FM_BLOCK_SAMPLES}>
        GENESIS_FAST_RB_DIGEST=$<BOOL:${GENESIS_FAST_RB_DIGEST}>
        GENESIS_ENGINE_WORKERS=$<BOOL:${GENESIS_ENGINE_WORKERS}>
        GENESIS_BATCHED_PLANES=$<STREQUAL:${GENESIS_VDP_PLANE_IMPL},BATCHED>)
    get_target_property(_done ${target} GENESIS_RUNNER_REQUIREMENTS)
    if(_done)
        return()
    endif()
    set_property(TARGET ${target} PROPERTY GENESIS_RUNNER_REQUIREMENTS ON)
    target_sources(${target} PRIVATE "${GENESIS_RUNNER_ENGINE_ROOT}/recompiler/src/toml.c")
    if(MSVC)
        # The vendored parser uses int-sized lengths; retain the frontend's
        # narrow warning exception for this unchanged third-party source only.
        set_source_files_properties("${GENESIS_RUNNER_ENGINE_ROOT}/recompiler/src/toml.c"
            PROPERTIES COMPILE_OPTIONS "/wd4244;/wd4267")
    endif()
    # Declare only bundled manifest paths, not their features or options. This
    # also lets Android read APK assets without a filesystem directory scan.
    get_target_property(_mod_source ${target} SOURCE_DIR)
    file(GLOB _mod_manifests CONFIGURE_DEPENDS RELATIVE "${_mod_source}"
        "${_mod_source}/mods/preloaded/packages/*/*/manifest.toml")
    list(SORT _mod_manifests)
    set(_mod_catalog "static const char *const genesis_preloaded_manifests[] = {\n")
    foreach(_mod_manifest IN LISTS _mod_manifests)
        string(APPEND _mod_catalog "    \"${_mod_manifest}\",\n")
    endforeach()
    string(APPEND _mod_catalog "    nullptr\n};\n")
    set(_mod_include "${CMAKE_CURRENT_BINARY_DIR}/preloaded-mods/${target}")
    file(GENERATE OUTPUT "${_mod_include}/genesis_preloaded_catalog.h" CONTENT "${_mod_catalog}")
    target_include_directories(${target} PRIVATE "${_mod_include}")
    if(CMAKE_RUNTIME_OUTPUT_DIRECTORY)
        set_property(TARGET ${target} PROPERTY RUNTIME_OUTPUT_DIRECTORY "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}")
    else()
        set_property(TARGET ${target} PROPERTY RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
    endif()
    target_link_libraries(${target} PRIVATE retcomm_rbengine recomp-audio::core recomp-persistence-core::core recomp-input::core sega-psg::core retro-runtime::presentation recomp-diagnostics-core::core recomp-mod-core::core)
    if(WIN32)
        target_link_libraries(${target} PRIVATE ws2_32)
    endif()
    _genesisrecomp_build_info(${target})
    # The game fiber's context switch (runner/fiber_compat.c, minicoro)
    # replaces the stack pointer without a shadow-stack switch, so the image
    # must not opt in to user-mode hardware shadow stacks (Intel CET).
    # fiber_convert_thread() also verifies the policy at startup.
    if(MSVC)
        target_link_options(${target} PRIVATE "/CETCOMPAT:NO")
        # Local change: saved execution states hold host addresses (the game
        # fiber's stack frames return into this image). A fixed image base and
        # no per-process stack cookies make them the same in every run of one
        # build, so states load across sessions (runner/main.c,
        # state_layout_portable). The fiber stack itself is mapped at a fixed
        # address by runner/fiber_compat.c.
        target_link_options(${target} PRIVATE "/DYNAMICBASE:NO")
        target_compile_options(${target} PRIVATE "$<$<COMPILE_LANGUAGE:C,CXX>:/GS->")
    elseif(MINGW)
        # Local change: the same fixed image base for MinGW builds (see above).
        target_link_options(${target} PRIVATE "-Wl,--disable-dynamicbase")
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND
           CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$" AND
           CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
        # An object without the SHSTK property keeps the whole ELF unmarked,
        # so glibc never enables shadow stacks for the process.
        target_compile_options(${target} PRIVATE
            "$<$<COMPILE_LANGUAGE:C,CXX>:-fcf-protection=none>")
    endif()
    # Page-by-page stack probes for large frames on the game fiber, so a frame
    # bigger than the fiber guard region (FIBER_GUARD_BYTES, fiber_compat.h)
    # faults inside the guard instead of jumping over it into the coroutine
    # header. MSVC's __chkstk already does this. The define lets
    # tests/runtime/fiber_snapshot_test.c assert it (--overflow-huge).
    if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang" AND NOT MSVC)
        include(CheckCCompilerFlag)
        include(CMakePushCheckState)
        cmake_push_check_state()
        if(CMAKE_C_COMPILER_ID MATCHES "Clang")
            # A recognized option can still be ignored on the target architecture.
            string(APPEND CMAKE_REQUIRED_FLAGS " -Werror=unused-command-line-argument")
        endif()
        check_c_compiler_flag(-fstack-clash-protection GENESIS_HAVE_TARGET_STACK_CLASH)
        cmake_pop_check_state()
        if(GENESIS_HAVE_TARGET_STACK_CLASH)
            target_compile_options(${target} PRIVATE
                "$<$<COMPILE_LANGUAGE:C,CXX>:-fstack-clash-protection>")
            target_compile_definitions(${target} PRIVATE GENESIS_STACK_CLASH_PROTECTION=1)
        endif()
    endif()
endfunction()

# Build description for runner/runtime_evidence.c (runtime evidence headers):
# engine + game commit IDs, refreshed before every build of <target> and
# rewritten only when it changes. The exact build identity is the executable
# fingerprint, computed at run time; this is the readable part.
function(_genesisrecomp_build_info target)
    find_package(Git QUIET)
    set(_dir "${CMAKE_CURRENT_BINARY_DIR}/genesis_build_info/${target}")
    set(_hdr "${_dir}/genesis_build_info.h")
    set(_version "${CMAKE_PROJECT_VERSION}")
    if(DEFINED GENESIS_GAME_VERSION AND NOT GENESIS_GAME_VERSION STREQUAL "")
        set(_version "${GENESIS_GAME_VERSION}")
    endif()
    set(_args
        "-DOUT=${_hdr}"
        "-DENGINE_DIR=${GENESIS_RUNNER_ENGINE_ROOT}"
        "-DGAME_DIR=${CMAKE_SOURCE_DIR}"
        "-DUI_DIR=${RECOMP_UI_ROOT}"
        "-DCOMPANION_DIR=${GENESIS_COMPANION_ROOT}"
        "-DGIT=${GIT_EXECUTABLE}"
        "-DGAME_VERSION=${_version}"
        -P "${GENESIS_RUNNER_ENGINE_ROOT}/cmake/GenesisBuildInfo.cmake")
    file(MAKE_DIRECTORY "${_dir}")
    execute_process(COMMAND "${CMAKE_COMMAND}" ${_args})
    add_custom_target(${target}_build_info
        COMMAND "${CMAKE_COMMAND}" ${_args}
        BYPRODUCTS "${_hdr}"
        COMMENT "Refreshing ${target} build info"
        VERBATIM)
    set_target_properties(${target}_build_info PROPERTIES FOLDER "genesis")
    add_dependencies(${target} ${target}_build_info)
    target_include_directories(${target} PRIVATE "${_dir}")
endfunction()

function(_genesisrecomp_norm out path base)
    if(NOT IS_ABSOLUTE "${path}")
        set(path "${base}/${path}")
    endif()
    get_filename_component(_real "${path}" REALPATH)
    string(TOLOWER "${_real}" _real)
    set(${out} "${_real}" PARENT_SCOPE)
endfunction()

function(_genesisrecomp_reconcile_runner_targets)
    if(DEFINED RUNNER_ROOT)
        set(_root "${RUNNER_ROOT}")
    else()
        set(_root "${GENESIS_RUNNER_ENGINE_ROOT}/runner")
    endif()
    _genesisrecomp_norm(_glue "${_root}/glue.c" "${CMAKE_CURRENT_SOURCE_DIR}")
    get_property(_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
    foreach(_t IN LISTS _targets)
        get_target_property(_type ${_t} TYPE)
        if(NOT _type STREQUAL "EXECUTABLE" AND NOT _type STREQUAL "SHARED_LIBRARY")
            continue()
        endif()
        get_target_property(_srcs ${_t} SOURCES)
        get_target_property(_sdir ${_t} SOURCE_DIR)
        set(_have "")
        foreach(_s IN LISTS _srcs)
            if(_s MATCHES "^\\$<")
                continue()
            endif()
            _genesisrecomp_norm(_n "${_s}" "${_sdir}")
            list(APPEND _have "${_n}")
        endforeach()
        if(NOT _glue IN_LIST _have)
            continue()
        endif()
        set(_added "")
        foreach(_rel IN LISTS GENESIS_RUNNER_RECONCILED_SOURCES)
            _genesisrecomp_norm(_n "${_root}/${_rel}" "${_sdir}")
            if(NOT _n IN_LIST _have)
                target_sources(${_t} PRIVATE "${_root}/${_rel}")
                list(APPEND _added "${_rel}")
            endif()
        endforeach()
        genesisrecomp_runner_target(${_t})
        genesisrecomp_native_optimization(${_t})
        if(MINGW)
            genesisrecomp_windows_runtime(${_t})
        endif()
        if(_added)
            string(REPLACE ";" ", " _added_s "${_added}")
            message(STATUS "genesis runner: ${_t} did not list ${_added_s}; added "
                           "(migrate to cmake/GenesisRecompRunner.cmake)")
        endif()
    endforeach()
endfunction()

# One deferred reconciliation per including directory.
get_property(_genesis_runner_deferred DIRECTORY PROPERTY GENESIS_RUNNER_RECONCILE_DEFERRED)
if(NOT _genesis_runner_deferred)
    set_property(DIRECTORY PROPERTY GENESIS_RUNNER_RECONCILE_DEFERRED ON)
    cmake_language(DEFER CALL _genesisrecomp_reconcile_runner_targets)
endif()
unset(_genesis_runner_deferred)

# Android loads the same runner as an SDL library. Desktop uses an executable.
function(genesisrecomp_add_program target)
    if(ANDROID)
        add_library(${target} SHARED ${ARGN})
    else()
        add_executable(${target} ${ARGN})
    endif()
endfunction()
