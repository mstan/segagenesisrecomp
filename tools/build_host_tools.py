"""Build the native translators once for cross-compilation."""
import os
import shutil
from recomp_build import build_command, configure_command
from recomp_toolchain import cmake_compilers


def build_host_tools(engine, build, cmake, jobs, run):
    host = build / 'host-tools'
    projects = [
        ('m68k', engine / 'recompiler', ['GenesisRecomp', 'M68kStepRecomp', 'M68kSpanRecomp']),
        ('z80', engine / 'tools/z80', ['GenesisZ80Recomp']),
    ]
    for name, source, targets in projects:
        directory = host / name
        flags = ['-DBUILD_TESTING=OFF']
        if os.name == 'nt':
            flags += cmake_compilers(build=directory)
        run(configure_command(cmake, source, directory, flags, config='Release'))
        run(build_command(cmake, directory, targets, jobs=jobs))
    suffix = '.exe' if os.name == 'nt' else ''
    binaries = host / 'bin'
    binaries.mkdir(exist_ok=True)
    for target in ('GenesisRecomp', 'M68kStepRecomp', 'M68kSpanRecomp', 'GenesisZ80Recomp'):
        source = host / ('z80' if target == 'GenesisZ80Recomp' else 'm68k') / (target + suffix)
        if not source.is_file():
            raise RuntimeError('Host translator was not built: ' + target)
        shutil.copy2(source, binaries / source.name)
    return binaries
