# Existing title lists may discover the legacy VC SDL package before including
# the engine. Bind those imported targets to the selected MinGW installation.
include_guard(GLOBAL)
if(NOT MINGW)
    return()
endif()
get_filename_component(_genesis_compiler_dir "${CMAKE_C_COMPILER}" DIRECTORY)
get_filename_component(_genesis_mingw_default "${_genesis_compiler_dir}/.." REALPATH)
set(GENESIS_MINGW_ROOT "${_genesis_mingw_default}" CACHE PATH "MinGW SDL/runtime prefix (also used by cross builds)")
foreach(_component SDL2 SDL2main)
    if(TARGET SDL2::${_component})
        find_library(GENESIS_MINGW_${_component}_LIBRARY NAMES ${_component}
            PATHS "${GENESIS_MINGW_ROOT}/lib" NO_DEFAULT_PATH REQUIRED)
        if(_component STREQUAL SDL2)
            set(_property IMPORTED_IMPLIB)
        else()
            set(_property IMPORTED_LOCATION)
        endif()
        set_property(TARGET SDL2::${_component} PROPERTY ${_property}
            "${GENESIS_MINGW_${_component}_LIBRARY}")
        foreach(_config DEBUG RELEASE RELWITHDEBINFO MINSIZEREL)
            set_property(TARGET SDL2::${_component} PROPERTY ${_property}_${_config}
                "${GENESIS_MINGW_${_component}_LIBRARY}")
        endforeach()
        set_property(TARGET SDL2::${_component} PROPERTY INTERFACE_INCLUDE_DIRECTORIES
            "${GENESIS_MINGW_ROOT}/include/SDL2;${GENESIS_MINGW_ROOT}/include")
    endif()
endforeach()

function(genesisrecomp_windows_runtime target)
    # Do this after a legacy title's staging commands, so it cannot replace the
    # selected SDL runtime with the VC package's different version.
    foreach(_dll SDL2.dll libgcc_s_seh-1.dll libstdc++-6.dll libwinpthread-1.dll)
        if(EXISTS "${GENESIS_MINGW_ROOT}/bin/${_dll}")
            add_custom_command(TARGET ${target} POST_BUILD
                COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                    "${GENESIS_MINGW_ROOT}/bin/${_dll}" "$<TARGET_FILE_DIR:${target}>"
                VERBATIM)
        endif()
    endforeach()
    add_custom_command(TARGET ${target} POST_BUILD
        COMMAND "${CMAKE_COMMAND}"
            "-DRECOMP_RUNTIME_EXE=$<TARGET_FILE:${target}>"
            "-DRECOMP_RUNTIME_BIN=${GENESIS_MINGW_ROOT}/bin"
            "-DRECOMP_RUNTIME_OBJDUMP=${CMAKE_OBJDUMP}"
            -P "${GENESIS_RUNNER_ENGINE_ROOT}/external/shared-cores/recomp-platform-core/windows/StageRuntime.cmake"
        VERBATIM)
endfunction()
