"""Cross-build a single manifest program with devkitPro and the native translators."""
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile

from build_host_tools import build_host_tools


def build_switch(args, title, build, roms, cmake, run):
    if len(args.target) != 1 or len(roms) != 1:
        raise ValueError('Select one Switch program and its original ROM')
    engine = (args.engine or title / 'segagenesisrecomp').resolve(strict=True)
    platform = engine / 'external/shared-cores/recomp-platform-core'
    if not (platform / 'switch/stage.py').is_file():
        raise ValueError('Initialize the platform core submodule')
    sdk = Path(os.environ.get('DEVKITPRO', '/opt/devkitpro'))
    windows = os.name == 'nt'
    if windows and not sdk.is_absolute():
        sdk = Path('C:/devkitPro')
    if not (sdk / 'cmake/Switch.cmake').is_file():
        raise ValueError('Install devkitPro and set DEVKITPRO to its SDK directory')
    tools = build_host_tools(engine, build, cmake, args.jobs, run)
    native = build / 'switch-native'
    target = args.target[0]
    env = os.environ.copy()
    if windows:
        msys = sdk / 'msys2/usr/bin'
        cmake = msys / 'cmake.exe'
        env['PATH'] = os.pathsep.join(map(str, [msys, sdk / 'devkitA64/bin',
                                               sdk / 'tools/bin', env['PATH']]))
        env['DEVKITPRO'] = '/opt/devkitpro'

    def host_path(path):
        if windows:
            return subprocess.check_output([msys / 'cygpath.exe', '-u', str(path)],
                                           text=True, env=env).strip()
        return str(path)

    if windows:
        for key in ('TMP', 'TEMP', 'TMPDIR'):
            env[key] = host_path(build / 'tmp')
    command = [cmake, '-S', host_path(title), '-B', host_path(native), '-G', 'Ninja',
               '-DCMAKE_TOOLCHAIN_FILE=' + env.get('DEVKITPRO', str(sdk)) + '/cmake/Switch.cmake',
               '-DCMAKE_BUILD_TYPE=Release', '-DBUILD_TESTING=OFF',
               '-DGENESIS_RECOMP_ROOT=' + host_path(engine),
               '-DGENESIS_BUILD_PROFILE=' + args.profile,
               '-DGENESIS_EXECUTION_PROFILE=' + args.execution,
               '-DGENESIS_BUILD_TARGETS=' + target,
               '-DGENESIS_BUILD_ROM_' + args.prefix[0] + '=' + host_path(roms[0])]
    if windows:
        # The host decoder is a Windows DLL. MSYS Python expects an ELF-style .so.
        command.extend(['-DCMAKE_MAKE_PROGRAM=/usr/bin/ninja',
                        '-DPython3_EXECUTABLE=' + host_path(sys.executable)])
    for variable, name in [('RECOMPILER', 'GenesisRecomp'), ('Z80_RECOMPILER', 'GenesisZ80Recomp'),
                           ('M68K_STEP_RECOMPILER', 'M68kStepRecomp'),
                           ('M68K_SPAN_RECOMPILER', 'M68kSpanRecomp')]:
        binary = tools / (name + ('.exe' if windows else ''))
        command.append('-DGENESIS_' + variable + '_EXE=' + host_path(binary))
    subprocess.run(command + args.cmake_arg, env=env, check=True)
    subprocess.run([cmake, '--build', host_path(native), '--target', target + '_nro',
                    '--parallel', str(args.jobs)], env=env, check=True)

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
