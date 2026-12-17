# Host-portable PE dependency staging, including Linux -> MinGW cross builds.
set(CMAKE_GET_RUNTIME_DEPENDENCIES_PLATFORM windows+pe)
set(CMAKE_GET_RUNTIME_DEPENDENCIES_TOOL objdump)
set(CMAKE_GET_RUNTIME_DEPENDENCIES_COMMAND "${GENESIS_RUNTIME_OBJDUMP}")
get_filename_component(_stage "${GENESIS_RUNTIME_EXE}" DIRECTORY)
# Windows components are supplied by the target OS, not by the build host.
# Match case-insensitively: CMake canonicalizes imported DLL names to lower case.
set(_system "^(api-ms-win-|ext-ms-)")
list(APPEND _system "^(d2d1|dwrite|msvcp_win)\\.dll$")
list(APPEND _system "^(kernel32|kernelbase|ntdll|user32|gdi32|gdi32full|advapi32|shell32|ole32|oleaut32|comdlg32|comctl32|imm32|winmm|version|setupapi|cfgmgr32|ws2_32|iphlpapi|shlwapi|ucrtbase|msvcrt|bcrypt|bcryptprimitives|crypt32|secur32|dwmapi|dxgi|d3d9|d3d11|d3d12|dinput8|dsound|hid|powrprof|opengl32|glu32|winhttp|wtsapi32|userenv|uxtheme|winspool|avrt|d3dcompiler_47|mf|mfplat|mfreadwrite|mfuuid|propsys|normaliz|wintrust|netapi32|authz|psapi|dbghelp|rpcrt4|msimg32|usp10|wininet|dnsapi|mswsock|winusb|xinput[0-9_]*)\\.dll$")
if(GENESIS_RUNTIME_LIBRARY)
    set(_seed LIBRARIES "${GENESIS_RUNTIME_LIBRARY}")
else()
    set(_seed EXECUTABLES "${GENESIS_RUNTIME_EXE}")
endif()
file(GET_RUNTIME_DEPENDENCIES ${_seed}
    DIRECTORIES "${_stage}" ${GENESIS_RUNTIME_BIN} ${GENESIS_RUNTIME_SEARCH_DIRS}
    PRE_EXCLUDE_REGEXES ${_system}
    POST_EXCLUDE_REGEXES "/[Ss][Yy][Ss][Tt][Ee][Mm]32/" "/[Ss][Yy][Ss][Ww][Oo][Ww]64/"
    RESOLVED_DEPENDENCIES_VAR _resolved
    UNRESOLVED_DEPENDENCIES_VAR _unresolved)
if(_unresolved)
    message(FATAL_ERROR "Unresolved Windows runtime dependencies: ${_unresolved}")
endif()
foreach(_dll IN LISTS _resolved)
    get_filename_component(_parent "${_dll}" DIRECTORY)
    if(NOT _parent STREQUAL _stage)
        execute_process(COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_dll}" "${_stage}"
            RESULT_VARIABLE _copy)
        if(NOT _copy EQUAL 0)
            message(FATAL_ERROR "Cannot stage Windows runtime ${_dll}")
        endif()
    endif()
endforeach()
