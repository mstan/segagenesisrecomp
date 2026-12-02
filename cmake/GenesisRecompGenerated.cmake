# Generated 68000 translations are build products, never repository inputs.
#
# genesisrecomp_add_generated_sources(
#     <out-var> <prefix> <game-dir> <rom-name>
#     [REVERSE_DEBUG <bool>] [ROM_PATH <file>]
#     [SOFTWARE_OVERLAY_ADDRESS <address> SOFTWARE_OVERLAY_FILE <file>])
#
# The ROM is intentionally a build dependency.  This prevents a runner from
# silently compiling C generated from some older or different ROM image.

include_guard(GLOBAL)

# Runner source list + the build requirements the runner places on every
# executable that links it (also completes unmigrated consumers).
include("${CMAKE_CURRENT_LIST_DIR}/GenesisRecompRunner.cmake")

if(NOT DEFINED RECOMP_ROOT)
    message(FATAL_ERROR "RECOMP_ROOT must name the segagenesisrecomp checkout")
endif()

# Cross builds (e.g. MinGW from Linux) cannot run a recompiler built for the
# target platform. GENESIS_RECOMPILER_EXE names a prebuilt host GenesisRecomp
# to run instead of building one in this tree.
set(GENESIS_RECOMPILER_EXE "" CACHE FILEPATH
    "Prebuilt host GenesisRecomp executable (for cross-compiling)")
if(GENESIS_RECOMPILER_EXE)
    if(NOT EXISTS "${GENESIS_RECOMPILER_EXE}")
        message(FATAL_ERROR
            "GENESIS_RECOMPILER_EXE does not exist: ${GENESIS_RECOMPILER_EXE}")
    endif()
elseif(NOT TARGET GenesisRecomp)
    add_subdirectory("${RECOMP_ROOT}/recompiler"
                     "${CMAKE_BINARY_DIR}/genesis-recompiler")
endif()

function(genesisrecomp_add_generated_sources OUT_VAR PREFIX GAME_DIR ROM_NAME)
    set(one_value_args REVERSE_DEBUG ROM_PATH Z80_RECIPE SOFTWARE_OVERLAY_ADDRESS SOFTWARE_OVERLAY_FILE)
    cmake_parse_arguments(GRG "" "${one_value_args}" "SOFTWARE_OVERLAYS" ${ARGN})
    # The shared build command passes the player's original file directly.
    if(GENESIS_BUILD_ROM_${PREFIX})
        set(GRG_ROM_PATH "${GENESIS_BUILD_ROM_${PREFIX}}")
    elseif(GENESIS_BUILD_ROM AND GENESIS_BUILD_ROM_PREFIX STREQUAL PREFIX)
        set(GRG_ROM_PATH "${GENESIS_BUILD_ROM}")
    endif()

    # New consumers own their game sources/configuration and pass an absolute
    # directory. Preserve engine-relative paths for unmigrated consumers.
    if(IS_ABSOLUTE "${GAME_DIR}")
        set(_game "${GAME_DIR}")
    else()
        set(_game "${RECOMP_ROOT}/${GAME_DIR}")
    endif()
    set(_rom "${_game}/${ROM_NAME}")
    set(_rom_arg "${ROM_NAME}")
    if(GRG_ROM_PATH)
        get_filename_component(_rom "${GRG_ROM_PATH}" ABSOLUTE)
        set(_rom_arg "${_rom}")
    endif()
    if((GRG_SOFTWARE_OVERLAY_ADDRESS AND NOT GRG_SOFTWARE_OVERLAY_FILE) OR
       (GRG_SOFTWARE_OVERLAY_FILE AND NOT GRG_SOFTWARE_OVERLAY_ADDRESS))
        message(FATAL_ERROR "Software overlay requires an address and file")
    endif()
    set(_overlay_input "")
    if(GRG_SOFTWARE_OVERLAY_FILE)
        get_filename_component(_overlay_input "${GRG_SOFTWARE_OVERLAY_FILE}" ABSOLUTE)
    endif()
    # Each configured build owns its generated C. This prevents normal,
    # reverse-debug, and concurrent build trees from overwriting one another.
    set(_gen  "${CMAKE_CURRENT_BINARY_DIR}/generated/${PREFIX}")

    # The recompiler emits function bodies pre-split across a FIXED number
    # of balanced-size translation units (never one ~10+ MB monolith) so the
    # build can compile them in parallel. CMake must know every shard
    # filename at CONFIGURE time (generation is a build step), hence the
    # fixed count here — it MUST match GENESIS_SPLIT_PART_COUNT in
    # recompiler/src/code_generator.h.
    set(_split_part_count 32)
    math(EXPR _split_part_last "${_split_part_count} - 1")
    set(_part_indices "")
    foreach(_i RANGE 0 ${_split_part_last})
        if(_i LESS 10)
            list(APPEND _part_indices "0${_i}")
        else()
            list(APPEND _part_indices "${_i}")
        endif()
    endforeach()

    set(_header   "${_gen}/${PREFIX}_decls.h")
    set(_parts    "")
    foreach(_ii ${_part_indices})
        list(APPEND _parts "${_gen}/${PREFIX}_part${_ii}.c")
    endforeach()
    set(_dispatch "${_gen}/${PREFIX}_dispatch.c")
    set(_layout   "${_gen}/${PREFIX}_layout.c")
    set(_cycles   "${_gen}/${PREFIX}_cycles.c")
    set(_code_map "${_gen}/${PREFIX}_code.txt")
    set(_sources  ${_parts} "${_dispatch}" "${_layout}")
    set(_outputs  ${_sources} "${_header}" "${_cycles}")
    set(_audit    "${_gen}/${PREFIX}_dispatch_audit.log")
    set(_unresolved "${_gen}/${PREFIX}.unresolved_jumptables.log")

    set(_stage "${CMAKE_CURRENT_BINARY_DIR}/generation-stage/${PREFIX}")
    set(_stage_header     "${_stage}/${PREFIX}_decls.h")
    set(_stage_parts      "")
    foreach(_ii ${_part_indices})
        list(APPEND _stage_parts "${_stage}/${PREFIX}_part${_ii}.c")
    endforeach()
    set(_stage_dispatch   "${_stage}/${PREFIX}_dispatch.c")
    set(_stage_layout     "${_stage}/${PREFIX}_layout.c")
    set(_stage_cycles     "${_stage}/${PREFIX}_cycles.c")
    set(_stage_code_map   "${_stage}/${PREFIX}_code.txt")
    set(_stage_audit      "${_stage}/${PREFIX}_dispatch_audit.log")
    set(_stage_unresolved "${_stage}/${PREFIX}.unresolved_jumptables.log")
    set(_stamp "${CMAKE_CURRENT_BINARY_DIR}/${PREFIX}_generation.stamp")

    # All discovery/configuration inputs participate in freshness checking.
    # CONFIGURE_DEPENDS also makes newly added discovery fragments visible
    # without requiring a hand-maintained dependency list here.
    file(GLOB _config_inputs CONFIGURE_DEPENDS
        "${_game}/*.toml"
        "${_game}/*.txt"
        "${_game}/*.csv")
    # An exact CONFIGURE_DEPENDS glob lets configuration succeed without the
    # private ROM, then automatically adds it as a freshness dependency when
    # the user supplies it.
    file(GLOB _rom_input CONFIGURE_DEPENDS "${_rom}")
    if(_rom_input)
        set(_rom_present 1)
    else()
        set(_rom_present 0)
    endif()

    if(GENESIS_RECOMPILER_EXE)
        set(_genesis_recomp_cmd "${GENESIS_RECOMPILER_EXE}")
        set(_genesis_recomp_dep "${GENESIS_RECOMPILER_EXE}")
    else()
        set(_genesis_recomp_cmd "$<TARGET_FILE:GenesisRecomp>")
        set(_genesis_recomp_dep GenesisRecomp)
    endif()
    set(_recompiler_args "${_rom_arg}" --game game.toml
        --output-dir "${_stage}")
    if(_overlay_input)
        list(APPEND _recompiler_args --software-overlay
            "${GRG_SOFTWARE_OVERLAY_ADDRESS}" "${_overlay_input}")
    endif()
    list(LENGTH GRG_SOFTWARE_OVERLAYS _overlay_count)
    math(EXPR _overlay_odd "${_overlay_count} % 2")
    if(_overlay_odd)
        message(FATAL_ERROR "SOFTWARE_OVERLAYS requires address/file pairs in increasing address order")
    endif()
    set(_overlay_dependencies "")
    while(GRG_SOFTWARE_OVERLAYS)
        list(POP_FRONT GRG_SOFTWARE_OVERLAYS _address _file)
        get_filename_component(_file "${_file}" ABSOLUTE)
        list(APPEND _recompiler_args --software-overlay "${_address}" "${_file}")
        list(APPEND _overlay_dependencies "${_file}")
    endwhile()
    if(GRG_REVERSE_DEBUG)
        list(APPEND _recompiler_args --reverse-debug)
        set(_reverse_value 1)
    else()
        set(_reverse_value 0)
    endif()

    # CMake updates this file's timestamp only when its content changes. It
    # invalidates generated C for option switches and for input additions,
    # removals, or renames (paths removed from DEPENDS alone do not do that).
    list(SORT _config_inputs)
    string(JOIN "\ninput=" _input_paths ${_config_inputs})
    set(_options_file
        "${CMAKE_CURRENT_BINARY_DIR}/${PREFIX}_generation_options.txt")
    string(JOIN "\narg=" _argument_identity ${_recompiler_args})
    file(GENERATE OUTPUT "${_options_file}"
         CONTENT "pipeline=3\narg=${_argument_identity}\nprefix=${PREFIX}\ngame=${_game}\nrom=${_rom}\nsoftware_overlay_address=${GRG_SOFTWARE_OVERLAY_ADDRESS}\nsoftware_overlay_file=${_overlay_input}\nreverse_debug=${_reverse_value}\nrom_present=${_rom_present}\ninput=${_input_paths}\n")

    add_custom_command(
        OUTPUT "${_stamp}"
        BYPRODUCTS
            "${_stage_header}" ${_stage_parts}
            "${_stage_dispatch}" "${_stage_layout}"
            "${_stage_cycles}" "${_stage_audit}" "${_stage_unresolved}"
            "${_stage_code_map}" "${_code_map}" "${_audit}" "${_unresolved}"
        # Invalidate the old stamp and compiled outputs before doing any work.
        # A failed or interrupted generator therefore cannot authorize stale C.
        COMMAND "${CMAKE_COMMAND}" -E remove -f
            "${_stamp}" ${_outputs} "${_code_map}" "${_audit}" "${_unresolved}"
        COMMAND "${CMAKE_COMMAND}" -E remove_directory "${_stage}"
        COMMAND "${CMAKE_COMMAND}"
            "-DREQUIRED_FILE=${_rom}"
            "-DREQUIRED_LABEL=${PREFIX} ROM"
            -P "${RECOMP_ROOT}/cmake/RequireFile.cmake"
        COMMAND "${CMAKE_COMMAND}" -E make_directory "${_stage}" "${_gen}"
        COMMAND "${_genesis_recomp_cmd}" ${_recompiler_args}
        # Diagnostics are promoted with the generation. Compiled outputs have
        # explicit rules below so Visual Studio orders them before compilation.
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_stage_audit}" "${_audit}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_stage_unresolved}" "${_unresolved}"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_stage_code_map}" "${_code_map}"
        COMMAND "${CMAKE_COMMAND}" -E touch "${_stamp}"
        DEPENDS
            ${_genesis_recomp_dep}
            ${_rom_input}
            ${_overlay_input} ${_overlay_dependencies}
            "${_game}/game.toml"
            "${_options_file}"
            ${_config_inputs}
        WORKING_DIRECTORY "${_game}"
        COMMENT "Regenerating ${PREFIX} native C from ${ROM_NAME}"
        VERBATIM
        COMMAND_EXPAND_LISTS)

    # The shared header must land in ${_gen} before any part TU that
    # #include "${PREFIX}_decls.h"s it (quote-include resolves against the
    # including file's own directory) is compiled. Each part's copy rule
    # below DEPENDS on this OUTPUT too, which orders "copy header" before
    # "copy part" before "compile part" in the Ninja/MSBuild graph.
    add_custom_command(OUTPUT "${_header}"
        COMMAND "${CMAKE_COMMAND}" -E copy "${_stage_header}" "${_header}"
        COMMAND "${CMAKE_COMMAND}" -E touch "${_header}"
        DEPENDS "${_stamp}" VERBATIM)
    foreach(_ii ${_part_indices})
        add_custom_command(OUTPUT "${_gen}/${PREFIX}_part${_ii}.c"
            COMMAND "${CMAKE_COMMAND}" -E copy
                "${_stage}/${PREFIX}_part${_ii}.c" "${_gen}/${PREFIX}_part${_ii}.c"
            COMMAND "${CMAKE_COMMAND}" -E touch "${_gen}/${PREFIX}_part${_ii}.c"
            DEPENDS "${_stamp}" "${_header}" VERBATIM)
    endforeach()
    add_custom_command(OUTPUT "${_dispatch}"
        COMMAND "${CMAKE_COMMAND}" -E copy "${_stage_dispatch}" "${_dispatch}"
        COMMAND "${CMAKE_COMMAND}" -E touch "${_dispatch}"
        DEPENDS "${_stamp}" VERBATIM)
    add_custom_command(OUTPUT "${_layout}"
        COMMAND "${CMAKE_COMMAND}" -E copy "${_stage_layout}" "${_layout}"
        COMMAND "${CMAKE_COMMAND}" -E touch "${_layout}"
        DEPENDS "${_stamp}" VERBATIM)
    add_custom_command(OUTPUT "${_cycles}"
        COMMAND "${CMAKE_COMMAND}" -E copy "${_stage_cycles}" "${_cycles}"
        COMMAND "${CMAKE_COMMAND}" -E touch "${_cycles}"
        DEPENDS "${_stamp}" VERBATIM)

    # The header is a build product too (freshness/regen tracking) but is
    # deliberately excluded from ${OUT_VAR}: it's #include-d by every part,
    # never compiled or listed as a target source itself.
    set_source_files_properties(${_outputs} PROPERTIES GENERATED TRUE)
    set(_z80_recipe "${GRG_Z80_RECIPE}")
    if(NOT _z80_recipe AND EXISTS "${_game}/z80.json")
        set(_z80_recipe "${_game}/z80.json")
    endif()
    set_source_files_properties(${_sources} PROPERTIES
        GENESIS_PROGRAM_PREFIX "${PREFIX}"
        GENESIS_Z80_RECIPE "${_z80_recipe}"
        GENESIS_Z80_ROM "${_rom}"
        GENESIS_Z80_SOFTWARE "${GRG_SOFTWARE_OVERLAY_FILE}")
    add_custom_target("genesisrecomp_generate_${PREFIX}" DEPENDS ${_outputs})
    set(${OUT_VAR} ${_sources} PARENT_SCOPE)
    set(${OUT_VAR}_HEADER "${_header}" PARENT_SCOPE)
    set(${OUT_VAR}_CYCLES "${_cycles}" PARENT_SCOPE)
    set(${OUT_VAR}_CODE_MAP "${_code_map}" PARENT_SCOPE)
    set(${OUT_VAR}_DIR "${_gen}" PARENT_SCOPE)
    set(${OUT_VAR}_ROM "${_rom}" PARENT_SCOPE)
    set(${OUT_VAR}_TARGET "genesisrecomp_generate_${PREFIX}" PARENT_SCOPE)
endfunction()

foreach(_tool M68kStepRecomp M68kSpanRecomp)
    if(_tool STREQUAL M68kStepRecomp)
        set(_path "${GENESIS_M68K_STEP_RECOMPILER_EXE}")
    else()
        set(_path "${GENESIS_M68K_SPAN_RECOMPILER_EXE}")
    endif()
    if(_path AND NOT TARGET ${_tool})
        if(NOT EXISTS "${_path}")
            message(FATAL_ERROR "Missing host ${_tool}: ${_path}")
        endif()
        add_executable(${_tool} IMPORTED GLOBAL)
        set_target_properties(${_tool} PROPERTIES IMPORTED_LOCATION "${_path}")
    endif()
endforeach()
