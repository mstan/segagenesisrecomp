#!/usr/bin/env python3
"""Build a recursive title checkout with the player's original ROM.

build_title.py --title https://github.com/OWNER/TITLE --checkout-dir checkout \
    --rom original.bin --prefix game --target GameRecomp --build-dir build

--title also accepts an existing recursive checkout. Builds are incremental;
quick is the default. Distribution builds must explicitly select release.
"""
import argparse
import json
import os
from pathlib import Path
import re
import subprocess
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "external/shared-cores/recomp-platform-core"))
from recomp_build import build_command, configuration, configure_command
from recomp_toolchain import cmake_compilers, executable


def run(args):
    print(subprocess.list2cmdline([str(a) for a in args]), flush=True)
    subprocess.run([str(a) for a in args], check=True)


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--title', required=True)
    ap.add_argument('--checkout-dir', type=Path)
    ap.add_argument('--rom', required=True, type=Path, action='append',
                    help='Original ROM; repeat with matching --prefix for multi-program titles')
    ap.add_argument('--prefix', action='append', help='Legacy ROM prefix override; normally read from title.json')
    ap.add_argument('--target', action='append', help='Legacy target override; normally read from title.json')
    ap.add_argument('--program', action='append', help='Select target(s) from title.json; default all programs')
    ap.add_argument('--cmake-arg', action='append', default=[], help='Additional title data, as --cmake-arg=-DNAME=value')
    ap.add_argument('--build-dir', required=True, type=Path)
    ap.add_argument('--platform', choices=('desktop','android','switch'), default='desktop')
    ap.add_argument('--android-sdk', type=Path)
    ap.add_argument('--android-qa', action='store_true',
                    help='Install a locally signed Android candidate beside the player app')
    ap.add_argument('--android-mode', default='sonic3k')
    ap.add_argument('--android-abi', choices=('arm64-v8a','armeabi-v7a','x86_64'), default='arm64-v8a')
    ap.add_argument('--profile', choices=('quick', 'review', 'release'), default='quick')
    ap.add_argument('--execution', choices=('hle', 'lle', 'qa-stop'), default='hle')
    ap.add_argument('--jobs', type=int, default=os.getenv('CMAKE_BUILD_PARALLEL_LEVEL') or 3)
    ap.add_argument('--cache-dir', type=Path, help='Shared engine/compiler cache (default: sibling engine-cache)')
    ap.add_argument('--engine', type=Path, help='Development engine checkout override')
    ap.add_argument('--input', action='append', default=[], metavar='NAME=PATH',
                    help='engine-declared companion input, e.g. BIOS=/path/to/firmware')
    args = ap.parse_args()
    named_inputs = []
    for value in args.input:
        name, separator, path = value.partition('=')
        if not separator or not path or not re.fullmatch(r'[A-Za-z][A-Za-z0-9_]*', name):
            ap.error('--input requires NAME=PATH')
        try:
            resolved = Path(path).resolve(strict=True)
        except (OSError, RuntimeError) as error:
            ap.exit(2, f'{ap.prog}: input {name}: {error}\n')
        named_inputs.append((name.upper(), resolved))
    if args.platform != 'desktop' and named_inputs:
        ap.exit(2, f'{ap.prog}: --input is supported by desktop machine providers only\n')
    try:
        roms = [p.resolve(strict=True) for p in args.rom]
    except (OSError, RuntimeError) as error:
        ap.exit(2, f'{ap.prog}: ROM: {error}\n')
    build = args.build_dir.resolve()
    if not all(p.is_file() for p in roms) or args.jobs < 1:
        ap.error('Supply an original ROM file and a positive job count')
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
    os.environ['CMAKE_BUILD_PARALLEL_LEVEL'] = str(args.jobs)
    os.environ['CCACHE_DIR'] = str(cache / 'ccache')
    try:
        git = str(executable('git'))
        cmake = str(executable('cmake'))
    except ValueError as error:
        ap.error(str(error))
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
    manifest_path=title/'title.json'
    manifest_data=json.loads(manifest_path.read_text(encoding='utf-8')) if manifest_path.is_file() else {}
    if not args.prefix or not args.target:
        manifest = title / 'title.json'
        if not manifest.is_file():
            ap.error('This legacy title needs --prefix and --target')
        programs = json.loads(manifest.read_text(encoding='utf-8'))['programs']
        if args.program:
            unknown = set(args.program) - {p['target'] for p in programs}
            if unknown:
                ap.error('Unknown program(s): ' + ', '.join(sorted(unknown)))
            programs = [p for p in programs if p['target'] in args.program]
        args.prefix = args.prefix or [p['prefix'] for p in programs]
        args.target = args.target or [p['target'] for p in programs]
    if len(roms) != len(args.prefix) or len(set(args.prefix)) != len(args.prefix):
        ap.error('Supply one --rom per selected program, in title.json program order')
    if any(not p.replace('_', '').isalnum() for p in args.prefix):
        ap.error('ROM prefixes must contain only letters, digits and underscores')
    roots = [str(title)]
    if args.engine:
        roots.append(str(args.engine.resolve(strict=True)))
    try:
        os.environ['CCACHE_BASEDIR'] = os.path.commonpath(roots)
    except ValueError:  # separate drives cannot have a common relative root
        os.environ['CCACHE_BASEDIR'] = str(title)
    if args.platform == 'switch':
        from build_switch import build_switch
        build_switch(args, title, build, roms, cmake, run)
        return
    if args.platform == 'android':
        from build_android import build_android
        build_android(args, title, build, cache, roms)
        return
    configure = [
        '-DBUILD_TESTING=OFF',
        '-DGENESIS_BUILD_PROFILE=' + args.profile,
        '-DGENESIS_EXECUTION_PROFILE=' + args.execution,
        '-DGENESIS_BUILD_TARGETS=' + ';'.join(args.target)]
    configure += ['-DGENESIS_BUILD_ROM_' + prefix + '=' + str(rom)
                  for prefix, rom in zip(args.prefix, roms)]
    if len(roms) == 1:
        configure += ['-DGENESIS_BUILD_ROM=' + str(roms[0]),
                      '-DGENESIS_BUILD_ROM_PREFIX=' + args.prefix[0]]
    if os.name == 'nt':
        try:
            configure += cmake_compilers(build=build)
        except ValueError as exc:
            ap.error(str(exc))
    if args.engine:
        configure += ['-DGENESIS_RECOMP_ROOT=' + str(args.engine.resolve(strict=True))]
    configure += ['-DGENESIS_BUILD_INPUT_' + name + '=' + str(path)
                  for name, path in named_inputs]
    if manifest_data.get('input_preparer'):
        preparer=(title/manifest_data['input_preparer']).resolve(strict=True)
        request=build/'companion-input-request.json'
        result=build/'companion-input-result.json'
        request.write_text(json.dumps(dict(title=str(title),programs=args.target,
            roms=[str(p) for p in roms],inputs={name:str(path) for name,path in named_inputs},
            build_dir=str(build),cache_dir=str(cache),profile=args.profile,execution=args.execution,
            jobs=args.jobs,cmake=cmake),indent=2)+'\n',encoding='utf-8')
        run([sys.executable,preparer,'--request',request,'--result',result])
        prepared=json.loads(result.read_text(encoding='utf-8'))
        extra=prepared.get('cmake_args',[])
        if not isinstance(extra,list) or not all(isinstance(v,str) for v in extra):
            ap.error('The companion input preparer returned invalid CMake arguments')
        configure+=extra
    configure += args.cmake_arg
    run(configure_command(cmake, title, build, configure, config=configuration(args.profile)))
    run(build_command(cmake, build, args.target, jobs=args.jobs))


if __name__ == '__main__':
    main()
