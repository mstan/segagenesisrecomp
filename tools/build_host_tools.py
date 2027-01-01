"""Build the native translators once for cross-compilation."""
import os
import shutil
from recomp_toolchain import cmake_compilers


def build_host_tools(engine, build, cmake, jobs, run):
    host = build / 'host-tools'
    common = ['-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release', '-DBUILD_TESTING=OFF']
    def native_flags(name):
        return common + (cmake_compilers(build=host / name) if os.name == 'nt' else [])

    run([cmake, '-S', engine / 'recompiler', '-B', host / 'm68k', *native_flags('m68k')])
    run([cmake, '--build', host / 'm68k', '--target', 'GenesisRecomp', 'M68kStepRecomp',
         'M68kSpanRecomp', '--parallel', jobs])
    run([cmake, '-S', engine / 'tools/z80', '-B', host / 'z80', *native_flags('z80')])
    run([cmake, '--build', host / 'z80', '--target', 'GenesisZ80Recomp', '--parallel', jobs])
    suffix = '.exe' if os.name == 'nt' else ''
    binaries = host / 'bin'
    binaries.mkdir(exist_ok=True)
    for target in ('GenesisRecomp', 'M68kStepRecomp', 'M68kSpanRecomp', 'GenesisZ80Recomp'):
        source = host / ('z80' if target == 'GenesisZ80Recomp' else 'm68k') / (target + suffix)
        if not source.is_file():
            raise RuntimeError('Host translator was not built: ' + target)
        shutil.copy2(source, binaries / source.name)
    return binaries
