"""Android backend of build_title.py; titles supply android/game.gradle data."""
import os
import re
from pathlib import Path
import shutil
import subprocess
from recomp_toolchain import android_sdk, gradle_distribution

GRADLE_VERSION = '8.11.1'
GRADLE_SHA256 = 'f397b287023acdba1e9f6fc5ea72d22dd63669d59ed4a289a29b1a76eee151c6'


def run(argv):
    print(subprocess.list2cmdline([str(a) for a in argv]), flush=True)
    subprocess.run([str(a) for a in argv], check=True)


def build_android(args, title, build, cache, roms):
    if len(roms) != 1 or len(args.target) != 1:
        raise ValueError('An Android app selects one original ROM, prefix and program')
    engine = (args.engine or title / 'segagenesisrecomp').resolve(strict=True)
    if not (title / 'android/game.gradle').is_file():
        raise ValueError('This title does not declare Android application data')
    sdk = android_sdk(args.android_sdk, '27.1.12297006')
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
    from build_host_tools import build_host_tools
    binaries = build_host_tools(engine, build, cmake, args.jobs, run)
    gradle = gradle_distribution(cache, GRADLE_VERSION, GRADLE_SHA256)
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
