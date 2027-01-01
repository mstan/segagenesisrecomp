"""Cross-build a single manifest program with devkitPro and the native translators."""
import os
from pathlib import Path
import shutil
import sys
import tempfile

from build_host_tools import build_host_tools
from recomp_toolchain import switch_toolchain
from switch.build import build_nro


def build_switch(args, title, build, roms, cmake, run):
    if len(args.target) != 1 or len(roms) != 1:
        raise ValueError('Select one Switch program and its original ROM')
    engine = (args.engine or title / 'segagenesisrecomp').resolve(strict=True)
    platform = engine / 'external/shared-cores/recomp-platform-core'
    if not (platform / 'switch/stage.py').is_file():
        raise ValueError('Initialize the platform core submodule')
    windows = os.name == 'nt'
    cross_cmake, toolchain, env, host_path = switch_toolchain(cmake, build)
    tools = build_host_tools(engine, build, cmake, args.jobs, run)
    native = build / 'switch-native'
    target = args.target[0]
    definitions = [
               '-DGENESIS_RECOMP_ROOT=' + host_path(engine),
               '-DGENESIS_BUILD_PROFILE=' + args.profile,
               '-DGENESIS_EXECUTION_PROFILE=' + args.execution,
               '-DGENESIS_BUILD_TARGETS=' + target,
               '-DGENESIS_BUILD_ROM_' + args.prefix[0] + '=' + host_path(roms[0])]
    for variable, name in [('RECOMPILER', 'GenesisRecomp'), ('Z80_RECOMPILER', 'GenesisZ80Recomp'),
                           ('M68K_STEP_RECOMPILER', 'M68kStepRecomp'),
                           ('M68K_SPAN_RECOMPILER', 'M68kSpanRecomp')]:
        binary = tools / (name + ('.exe' if windows else ''))
        definitions.append('-DGENESIS_' + variable + '_EXE=' + host_path(binary))
    build_nro(cross_cmake, toolchain, env, host_path, title, native, target, args.jobs,
              definitions, args.cmake_arg)

    from package_title import common_notices
    with tempfile.TemporaryDirectory(dir=build / 'tmp') as temp:
        stage = Path(temp)
        common_notices(stage, {'engine': engine, 'ui': title / 'recomp-ui'})
        for name, source in [('engine', engine / 'LICENSE.md'), ('game', title / 'LICENSE'),
                             ('recomp-ui', title / 'recomp-ui/LICENSE')]:
            if not source.is_file():
                source = source.with_name('LICENSE.md')
            shutil.copyfile(source, stage / 'licenses' / (name + '.txt'))
        output = Path(tempfile.mkdtemp(prefix='sd-', dir=build))
        run([sys.executable, platform / 'switch/stage.py', '--nro', native / (target + '.nro'),
             '--output', output, '--assets', native / 'bin/assets', '--licenses', stage / 'licenses',
             '--docs', native / 'bin/docs'])
