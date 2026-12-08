cmake_minimum_required(VERSION 3.16)
project(GenesisRecomp VERSION 0.1.3 LANGUAGES C)
include("${CMAKE_CURRENT_LIST_DIR}/../cmake/GenesisBuildProfile.cmake")

set(CMAKE_C_STANDARD 11)

set(M68K_RECOMP_CORE_DIR
    "${CMAKE_CURRENT_SOURCE_DIR}/../external/m68k-recomp-core")
include("${M68K_RECOMP_CORE_DIR}/cmake/M68kRecompCore.cmake")
m68k_recomp_core_sources(M68K_RECOMP_CORE_SOURCES genesis)
m68k_recomp_core_include_dirs(M68K_RECOMP_CORE_INCLUDE_DIRS genesis)

# The recompiler links no emulator core at all. Cycle stamps come from the
# clean-room MC68000 timing model in the m68k-recomp-core genesis profile
# (estimate_cycles_prm), so codegen is reproducible from the ROM and config
# alone. Set GENESIS_CYCLE_DIAG=<path> at run time for a per-instruction
# census of the emitted costs.
add_executable(GenesisRecomp
    src/main_genesis.c
    src/rom_parser.c
    ${M68K_RECOMP_CORE_SOURCES}
    src/game_config.c
    src/toml.c
)

target_include_directories(GenesisRecomp PRIVATE
    src
    ${M68K_RECOMP_CORE_INCLUDE_DIRS}
)
target_compile_definitions(GenesisRecomp PRIVATE
    GENESIS_RECOMP_VERSION="${PROJECT_VERSION}")

# Original programs and RAM overlays use an explicit-PC, context-bound ABI.
# Keep this distinct from cartridge function discovery and its call-stack ABI.
add_executable(M68kStepRecomp src/main_step.c src/rom_parser.c
    ${M68K_RECOMP_CORE_SOURCES} src/game_config.c src/toml.c)
target_include_directories(M68kStepRecomp PRIVATE src ${M68K_RECOMP_CORE_INCLUDE_DIRS})
set_target_properties(M68kStepRecomp PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
# Function-level recompilation of one program image loaded at a fixed address
# (disc and RAM-resident programs), with the cartridge discovery and emitter.
add_executable(M68kModuleRecomp src/main_module.c src/rom_parser.c
    ${M68K_RECOMP_CORE_SOURCES} src/game_config.c src/toml.c)
target_include_directories(M68kModuleRecomp PRIVATE src ${M68K_RECOMP_CORE_INCLUDE_DIRS})
set_target_properties(M68kModuleRecomp PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
add_executable(M68kSpanRecomp src/main_spans.c src/rom_parser.c
    ${M68K_RECOMP_CORE_SOURCES} src/game_config.c src/toml.c)
target_include_directories(M68kSpanRecomp PRIVATE src ${M68K_RECOMP_CORE_INCLUDE_DIRS})
set_target_properties(M68kSpanRecomp PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")

# Output directly to build/recompiler/
set_target_properties(GenesisRecomp PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
)

if(MSVC)
    target_compile_options(GenesisRecomp PRIVATE /W3 /WX-)
    # tomlc99 is vendored unchanged from upstream. Its parser intentionally
    # narrows buffer lengths and pointer differences to its int-sized API.
    # Keep those reviewed warnings scoped to the vendor translation unit so
    # first-party recompiler warnings remain visible.
    set_property(SOURCE src/toml.c APPEND PROPERTY COMPILE_OPTIONS
        /wd4244 /wd4267)
endif()

if(BUILD_TESTING)
    enable_testing()
    add_executable(M68kCodegenBufferTest
        "${M68K_RECOMP_CORE_DIR}/tests/genesis/codegen_buffer_test.c"
        src/rom_parser.c ${M68K_RECOMP_CORE_SOURCES}
        src/game_config.c src/toml.c)
    target_include_directories(M68kCodegenBufferTest PRIVATE
        src ${M68K_RECOMP_CORE_INCLUDE_DIRS})
    add_test(NAME m68k_codegen_buffer COMMAND M68kCodegenBufferTest)
endif()
