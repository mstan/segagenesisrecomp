#!/usr/bin/env python3
"""Build a recursive title checkout with the player's original ROM.

build_title.py --title https://github.com/OWNER/TITLE --checkout-dir checkout \
    --rom original.bin --prefix game --target GameRecomp --build-dir build

--title also accepts an existing recursive checkout. Builds are incremental;
quick is the default. Distribution builds must explicitly select release.
"""
import argparse
import os
from pathlib import Path
import shutil
import subprocess


def run(args):
    print(subprocess.list2cmdline([str(a) for a in args]), flush=True)
    subprocess.run([str(a) for a in args], check=True)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--title', required=True)
    ap.add_argument('--checkout-dir', type=Path)
    ap.add_argument('--rom', required=True, type=Path, action='append',
                    help='Original ROM; repeat with matching --prefix for multi-program titles')
    ap.add_argument('--prefix', required=True, action='append')
    ap.add_argument('--target', required=True, action='append')
    ap.add_argument('--cmake-arg', action='append', default=[], help='Additional title data, as --cmake-arg=-DNAME=value')
    ap.add_argument('--build-dir', required=True, type=Path)
    ap.add_argument('--platform', choices=('desktop','android'), default='desktop')
    ap.add_argument('--android-sdk', type=Path)
    ap.add_argument('--android-mode', default='sonic3k')
    ap.add_argument('--android-abi', choices=('arm64-v8a','armeabi-v7a','x86_64'), default='arm64-v8a')
    ap.add_argument('--profile', choices=('quick', 'release'), default='quick')
    ap.add_argument('--execution', choices=('hle', 'lle', 'qa-stop'), default='hle')
    ap.add_argument('--jobs', type=int, default=3)
    ap.add_argument('--cache-dir', type=Path, help='Shared engine/compiler cache (default: sibling engine-cache)')
    ap.add_argument('--engine', type=Path, help='Development engine checkout override')
    args = ap.parse_args()
    roms = [p.resolve(strict=True) for p in args.rom]
    build = args.build_dir.resolve()
    if (not all(p.is_file() for p in roms) or args.jobs < 1
            or len(roms) != len(args.prefix) or len(set(args.prefix)) != len(args.prefix)):
        ap.error('Supply an original ROM file and a positive job count')
    if any(not p.replace('_', '').isalnum() for p in args.prefix):
        ap.error('ROM prefixes must contain only letters, digits and underscores')
    if os.name == 'nt' and build.drive.upper() == 'C:':
        ap.error('Choose a build directory on a non-system drive')
    build.mkdir(parents=True, exist_ok=True)
    cache = (args.cache_dir or (build.parent / 'engine-cache')).resolve()
    if os.name == 'nt' and cache.drive.upper() == 'C:':
        ap.error('Choose a cache directory on a non-system drive')
    cache.mkdir(parents=True, exist_ok=True)
    scratch = build / 'tmp'
    scratch.mkdir(exist_ok=True)
    for key in ('TEMP', 'TMP', 'TMPDIR'):
        os.environ[key] = str(scratch)
    os.environ['PYTHONDONTWRITEBYTECODE'] = '1'
    os.environ['XDG_CACHE_HOME'] = str(cache)
    os.environ['CCACHE_DIR'] = str(cache / 'ccache')
    git = shutil.which('git')
    cmake = shutil.which('cmake')
    if not git or not cmake:
        ap.error('Git and CMake must be installed')
    if args.title.startswith(('https://', 'git@')):
        if not args.checkout_dir:
            ap.error('--checkout-dir is required when cloning a title')
        title = args.checkout_dir.resolve()
        if os.name == 'nt' and title.drive.upper() == 'C:':
            ap.error('Choose a checkout directory on a non-system drive')
        if title.exists():
            ap.error('The clone destination must not already exist; use --title PATH to reuse it')
        run([git, 'clone', '--recursive', '--filter=blob:none', args.title, title])
    else:
        title = Path(args.title).resolve(strict=True)
    roots = [str(title)]
    if args.engine:
        roots.append(str(args.engine.resolve(strict=True)))
    try:
        os.environ['CCACHE_BASEDIR'] = os.path.commonpath(roots)
    except ValueError:  # separate drives cannot have a common relative root
        os.environ['CCACHE_BASEDIR'] = str(title)
    if args.platform == 'android':
        from build_android import build_android
        build_android(args, title, build, cache, roms)
        return
    configure = [cmake, '-S', title, '-B', build, '-G', 'Ninja',
        '-DCMAKE_BUILD_TYPE=Release', '-DBUILD_TESTING=OFF',
        '-DGENESIS_BUILD_PROFILE=' + args.profile,
        '-DGENESIS_EXECUTION_PROFILE=' + args.execution]
    configure += ['-DGENESIS_BUILD_ROM_' + prefix + '=' + str(rom)
                  for prefix, rom in zip(args.prefix, roms)]
    if len(roms) == 1:
        configure += ['-DGENESIS_BUILD_ROM=' + str(roms[0]),
                      '-DGENESIS_BUILD_ROM_PREFIX=' + args.prefix[0]]
    if os.name == 'nt':
        cc, cxx = shutil.which('gcc'), shutil.which('g++')
        if not cc or not cxx:
            ap.error('MinGW GCC and G++ must be installed and on PATH')
        configure += ['-DCMAKE_C_COMPILER=' + cc, '-DCMAKE_CXX_COMPILER=' + cxx]
    if args.engine:
        configure += ['-DGENESIS_RECOMP_ROOT=' + str(args.engine.resolve(strict=True))]
    configure += args.cmake_arg
    run(configure)
    run([cmake, '--build', build, '--target', *args.target, '--parallel', str(args.jobs)])


if __name__ == '__main__':
    main()
