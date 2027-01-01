"""Android backend of build_title.py; titles supply android/game.gradle data."""
import hashlib
import os
import re
from pathlib import Path
import shutil
import subprocess
import urllib.request
import zipfile

GRADLE_VERSION = '8.11.1'
GRADLE_SHA256 = 'f397b287023acdba1e9f6fc5ea72d22dd63669d59ed4a289a29b1a76eee151c6'


def run(argv):
    print(subprocess.list2cmdline([str(a) for a in argv]), flush=True)
    subprocess.run([str(a) for a in argv], check=True)


def gradle_distribution(cache):
    directory = cache / ('gradle-' + GRADLE_VERSION)
    if directory.is_dir():
        return directory
    archive = cache / ('gradle-' + GRADLE_VERSION + '-bin.zip')
    if not archive.is_file():
        temporary = archive.with_suffix('.download')
        with urllib.request.urlopen('https://services.gradle.org/distributions/' + archive.name) as source:
            with temporary.open('wb') as target:
                shutil.copyfileobj(source, target, 1024 * 1024)
        temporary.replace(archive)
    with archive.open('rb') as source:
        digest = hashlib.file_digest(source, 'sha256').hexdigest()
    if digest != GRADLE_SHA256:
        raise RuntimeError('Gradle archive checksum mismatch: ' + str(archive))
    with zipfile.ZipFile(archive) as bundle:
        for item in bundle.infolist():
            if not (cache / item.filename).resolve().is_relative_to(cache):
                raise RuntimeError('Invalid Gradle archive path')
        bundle.extractall(cache)
    archive.unlink()
    return directory


def build_android(args, title, build, cache, roms):
    if len(roms) != 1 or len(args.target) != 1:
        raise ValueError('An Android app selects one original ROM, prefix and program')
    engine = (args.engine or title / 'segagenesisrecomp').resolve(strict=True)
    if not (title / 'android/game.gradle').is_file():
        raise ValueError('This title does not declare Android application data')
    sdk = (args.android_sdk or Path(os.environ.get('ANDROID_HOME', ''))).resolve(strict=True)
    if not (sdk / 'ndk/27.1.12297006').is_dir():
        raise ValueError('Install Android NDK 27.1.12297006 in the selected SDK')
    for variable, value in {
        'ANDROID_HOME': sdk, 'ANDROID_SDK_ROOT': sdk,
        'GRADLE_USER_HOME': cache / 'gradle-user', 'ANDROID_USER_HOME': cache / 'android-user',
        'CLANG_CRASH_DIAGNOSTICS_DIR': build / 'crash', 'PIP_CACHE_DIR': cache / 'pip',
    }.items():
        Path(value).mkdir(parents=True, exist_ok=True)
        os.environ[variable] = str(value)
    java = shutil.which('java')
    cmake = shutil.which('cmake')
    if not java or not cmake:
        raise ValueError('Java 17+, CMake, Ninja and a host C/C++ compiler are required')
    cmake_version = re.search(r'cmake version ([0-9.]+)',
        subprocess.check_output([cmake, '--version'], text=True)).group(1)
    if tuple(map(int, cmake_version.split('.'))) < (3, 24):
        raise ValueError('The shared runtime needs host CMake 3.24 or later')
    host = build / 'host-tools'
    common = ['-G', 'Ninja', '-DCMAKE_BUILD_TYPE=Release', '-DBUILD_TESTING=OFF']
    if os.name == 'nt':
        common += ['-DCMAKE_C_COMPILER=' + shutil.which('gcc'),
                   '-DCMAKE_CXX_COMPILER=' + shutil.which('g++')]
    run([cmake, '-S', engine / 'recompiler', '-B', host / 'm68k', *common])
    run([cmake, '--build', host / 'm68k', '--target', 'GenesisRecomp', 'M68kStepRecomp',
         'M68kSpanRecomp', '--parallel', args.jobs])
    run([cmake, '-S', engine / 'tools/z80', '-B', host / 'z80', *common])
    run([cmake, '--build', host / 'z80', '--target', 'GenesisZ80Recomp', '--parallel', args.jobs])
    suffix = '.exe' if os.name == 'nt' else ''
    binaries = host / 'bin'
    binaries.mkdir(exist_ok=True)
    for target in ('GenesisRecomp', 'M68kStepRecomp', 'M68kSpanRecomp', 'GenesisZ80Recomp'):
        source = host / ('z80' if target == 'GenesisZ80Recomp' else 'm68k') / (target + suffix)
        if not source.is_file():
            raise RuntimeError('Host translator was not built: ' + target)
        shutil.copy2(source, binaries / source.name)
    gradle = gradle_distribution(cache)
    home = cache / 'java-home'
    home.mkdir(exist_ok=True)
    tmp = build / 'tmp'
    # Gradle does not forward user.home as an immutable daemon option.
    # Apply it to every Java child as well as the client process.
    inherited_java = os.environ.get('JAVA_TOOL_OPTIONS', '')
    os.environ['JAVA_TOOL_OPTIONS'] = (inherited_java +
        f' -Duser.home="{home.as_posix()}" -Djava.io.tmpdir="{tmp.as_posix()}"'
        f' -XX:HeapDumpPath="{(build / "crash").as_posix()}"'
        f' -XX:ErrorFile="{(build / "crash/hs_err_pid%p.log").as_posix()}"').strip()
    jvm = '-Xmx2g -Dfile.encoding=UTF-8'
    run([java, '-Duser.home=' + str(home), '-Djava.io.tmpdir=' + str(tmp),
         '-cp', str(gradle / 'lib/*'), 'org.gradle.launcher.GradleMain',
         '--no-daemon', '--max-workers=' + str(args.jobs),
         '-Dorg.gradle.jvmargs=' + jvm, '-p', engine / 'platform/android',
         '--project-cache-dir', build / 'gradle-project-cache',
         '-PgenesisTitle=' + str(title), '-PgenesisRom=' + str(roms[0]),
         '-PgenesisBuildRoot=' + str(build / 'gradle'),
         '-PgenesisNativeBuildRoot=' + str(build / ('native-' + args.profile)),
         '-PgenesisHostTools=' + str(binaries), '-PgenesisPython=' + __import__('sys').executable,
         '-PgenesisCmake=' + cmake, '-PgenesisCmakeVersion=' + cmake_version,
         '-PgenesisExecution=' + args.execution,
         '-PgenesisAbis=' + args.android_abi, '-PgenesisMode=' + args.android_mode,
         '-PgenesisQa=' + ('false' if args.profile == 'release' and not args.android_qa else 'true'),
         'assembleRelease' if args.profile == 'release' else 'assembleDebug'])
