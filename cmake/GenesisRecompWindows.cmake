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
    set(_sdl_dll SDL2.dll)
    set(_sdl_search "")
    if(GENESIS_SDL_BACKEND STREQUAL "SDL3")
        set(_sdl_dll SDL3.dll)
        # An SDL3 package keeps its DLL in its own prefix, not GENESIS_MINGW_ROOT,
        # so stage it from there. A static SDL3 (GENESIS_SDL3_FETCH) has no DLL.
        foreach(_candidate SDL3::SDL3-shared SDL3::SDL3)
            if(TARGET ${_candidate})
                get_target_property(_real ${_candidate} ALIASED_TARGET)
                if(NOT _real)
                    set(_real ${_candidate})
                endif()
                get_target_property(_type ${_real} TYPE)
                if(_type STREQUAL "SHARED_LIBRARY")
                    set(_sdl_dll "")
                    set(_sdl_search "-DRECOMP_RUNTIME_SEARCH_DIRS=$<TARGET_FILE_DIR:${_real}>")
                    break()
                endif()
            endif()
        endforeach()
    endif()
    foreach(_dll ${_sdl_dll} libgcc_s_seh-1.dll libstdc++-6.dll libwinpthread-1.dll)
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
            ${_sdl_search}
            -P "${GENESIS_RUNNER_ENGINE_ROOT}/external/shared-cores/recomp-platform-core/windows/StageRuntime.cmake"
        VERBATIM)
endfunction()
