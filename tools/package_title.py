#!/usr/bin/env python3
"""Package a release-profile title from title.json and its pinned source build.

Windows ZIPs and Linux tarballs/AppImages use the same explicit title resource
list, launcher assets and dependency closure. This command never publishes a
release. Run substantial packaging through the build host's normal job queue.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import struct
import subprocess
import sys
import tarfile
import time
import uuid
import zipfile

from title_resources import (GENESIS_FEEDBACK_ACCESSORIES, digest, feedback_accessories, safe_name,
                             is_link, resources, resource_path)
from freeze_title_tools import selected_tools
from release.source_identity import (assert_clean, default_lineage, git, read_build_info,
                                     verify_binary_quality, verify_binary_stamps, verify_sources, verify_review_sources)

ENGINE = Path(__file__).resolve().parents[1]












def cmake_cache(build: Path) -> dict[str, str]:
    values = {}
    for line in (build / 'CMakeCache.txt').read_text(encoding='utf-8', errors='replace').splitlines():
        found = re.match(r'([^/#][^:]*):[^=]*=(.*)', line)
        if found:
            values[found[1]] = found[2]
    return values


def program_image_pairs(record: dict) -> list[tuple[Path, Path]]:
    code_map = Path(record['code_map'])
    if code_map.suffix.lower() == '.json':
        manifest = json.loads(code_map.read_text(encoding='utf-8'))
        if manifest.get('kind') == 'segacd-release-inputs':
            if manifest.get('format') != 1 or not manifest.get('inputs'):
                raise ValueError('Missing Sega CD original inputs')
            pairs = [(Path(p['image']), Path(p['map'])) for p in manifest['inputs']]
            names = [json.loads(p.read_text(encoding='utf-8'))['name'] for _, p in pairs]
            expected = {'bios'} if manifest.get('bios_only') else {'bios', 'disc'}
            if len(names) != len(expected) or set(names) != expected or Path(record['rom']).resolve() not in {p.resolve() for p, _ in pairs}:
                raise ValueError('Incomplete or mismatched Sega CD original inputs')
            return pairs
    return [(Path(record['rom']), Path(record['code_map']))]


# Disc, cartridge and BIOS image file types. ".md" is left out: it is Markdown here.
ORIGINAL_IMAGE_SUFFIXES = {'.bin', '.iso', '.cue', '.sgcd', '.chd', '.img', '.ccd', '.sub', '.mdf', '.mds',
                           '.nrg', '.toc', '.gdi', '.cdi', '.gen', '.smd', '.32x', '.sms', '.gg', '.sg', '.rom'}


def original_inputs(images) -> list[dict]:
    """Identity (name, size, SHA-256) of every original image the build read."""
    result, seen = [], set()

    def add(name, path, size=None, sha256=None):
        path = Path(path).resolve()
        if path in seen:
            return
        seen.add(path)
        if sha256 is None:
            size, sha256 = path.stat().st_size, digest(path)
        result.append({'name': name, 'path': path, 'bytes': size, 'sha256': sha256})
    for image, code_map in images:
        spec = (json.loads(code_map.read_text(encoding='utf-8'))
                if code_map.suffix.lower() == '.json' and code_map.is_file() else {})
        if spec.get('kind') == 'segacd-original-instructions':
            add(spec['name'], image, spec['size'], spec['sha256'])
        elif spec.get('kind') == 'machine-instructions':
            for item in spec.get('inputs') or []:
                path = Path(item['path'])
                add(item['name'], path if path.is_absolute() else code_map.parent / path, item['size'], item['sha256'])
        else:
            add(image.name, image)
    return result


def path_hits(blob: bytes, paths) -> list[str]:
    lowered = blob.lower()
    hits = []
    for path in paths:
        for form in {str(path), str(path).replace('\\', '/'), str(path).replace('/', '\\')}:
            needle = form.lower()
            if len(needle) < 8:
                continue
            if needle.encode('utf-8', 'replace') in lowered or needle.encode('utf-16-le', 'replace') in lowered:
                hits.append(form)
    return sorted(set(hits))


def scan_staged(stage: Path, inputs: list[dict], private_paths) -> list[dict]:
    """Every staged file: no copy of an original image (by SHA-256 or image file type) and no private path."""
    sizes = {item['bytes'] for item in inputs}
    hashes = {item['sha256']: item['name'] for item in inputs}
    rows = []
    for path in sorted(p for p in stage.rglob('*') if p.is_file()):
        name = safe_name(path.relative_to(stage).as_posix())
        size = path.stat().st_size
        sha = digest(path)
        original = hashes.get(sha) if size in sizes else None
        rows.append({'file': name, 'bytes': size, 'sha256': sha, 'original_copy': original,
                     'image_file_type': path.suffix.lower() in ORIGINAL_IMAGE_SUFFIXES,
                     'build_paths': path_hits(path.read_bytes(), private_paths)})
    return rows


def staged_refusals(rows) -> list[str]:
    refused = []
    for row in rows:
        if row['original_copy']:
            refused.append(f'{row["file"]} is the original {row["original_copy"]} input')
        if row['image_file_type']:
            refused.append(f'{row["file"]} has a disc/cartridge image file type')
        if row['build_paths']:
            refused.append(f'{row["file"]} contains ' + ', '.join(row['build_paths']))
    return refused


def reject_source_overrides(info, cache):
    engine = Path(info['engine_root']).resolve()
    expected = {'GENESIS_RECOMP_ROOT': engine,
                'RECOMP_SHARED_CORE_ROOT': engine / 'external/shared-cores'}
    if info.get('companion_root'):
        expected['SEGACD_APP_SOURCE_ROOT'] = Path(info['companion_root']).resolve()
    for key, canonical in expected.items():
        if cache.get(key) and Path(cache[key]).resolve() != canonical:
            raise ValueError('Release packaging refuses development source override: ' + key)


def pe_machine(path: Path) -> int:
    with path.open('rb') as stream:
        header = stream.read(64)
        if header[:2] != b'MZ' or len(header) < 64:
            raise ValueError(f'Invalid PE runtime image: {path.name}')
        offset = struct.unpack_from('<I', header, 0x3C)[0]
        stream.seek(offset)
        pe = stream.read(6)
    if pe[:4] != b'PE\0\0':
        raise ValueError(f'Invalid PE runtime image: {path.name}')
    return struct.unpack_from('<H', pe, 4)[0]


def windows_closure(stage: Path, cache: dict, runtime_dirs: list[Path]) -> None:
    objdump = cache.get('CMAKE_OBJDUMP')
    if not objdump or objdump.endswith('-NOTFOUND'):
        objdump = shutil.which('x86_64-w64-mingw32-objdump') or shutil.which('objdump')
    if not objdump:
        raise ValueError('The Windows runtime closure requires MinGW objdump')
    compiler = cache.get('CMAKE_C_COMPILER')
    if compiler:
        runtime_dirs.append(Path(compiler).parent)
    queue = sorted(p for p in stage.rglob('*') if p.suffix.lower() in ('.exe', '.dll'))
    expected = pe_machine(next(p for p in queue if p.suffix.lower() == '.exe'))
    if expected not in (0x8664, 0xAA64):
        raise ValueError('Windows release target must be a supported 64-bit native image')
    visited = set()
    while queue:
        path = queue.pop(0)
        if path in visited:
            continue
        visited.add(path)
        if pe_machine(path) != expected:
            raise ValueError(f'Runtime architecture mismatch: {path.name}')
        command = ['cmake', '-DGENESIS_RUNTIME_EXE=' + str(path),
                   '-DGENESIS_RUNTIME_OBJDUMP=' + objdump,
                   '-DGENESIS_RUNTIME_SEARCH_DIRS=' + ';'.join(str(p) for p in runtime_dirs)]
        if path.suffix.lower() == '.dll':
            command.append('-DGENESIS_RUNTIME_LIBRARY=' + str(path))
        command += ['-P', str(ENGINE / 'cmake/GenesisStageRuntime.cmake')]
        subprocess.run(command, check=True)
        queue += [p for p in stage.rglob('*.dll') if p not in visited and p not in queue]
    for path in stage.rglob('*'):
        if path.suffix.lower() in ('.exe', '.dll') and pe_machine(path) != expected:
            raise ValueError(f'Runtime architecture mismatch: {path.name}')


def linux_closure(stage: Path, runtime_dirs: list[Path], owned_libraries: dict[str, str]) -> list[Path]:
    if sys.platform != 'linux':
        raise ValueError('Package Linux releases on the Linux build host')
    system = re.compile(r'^(?:linux-vdso|ld-linux|lib(?:c|m|dl|pthread|rt|resolv|util)\.so)')
    added = {}
    env = os.environ.copy()
    env['LD_LIBRARY_PATH'] = ':'.join(str(p) for p in [stage, stage / 'lib', *runtime_dirs])
    seeds = []
    for path in stage.rglob('*'):
        if path.is_file():
            with path.open('rb') as stream:
                if stream.read(4) == b'\x7fELF':
                    seeds.append(path)
    for seed in seeds:
        output = subprocess.run(['ldd', str(seed)], capture_output=True, text=True, env=env)
        if output.returncode:
            if 'not a dynamic executable' in output.stderr + output.stdout:
                continue
            raise ValueError(f'Cannot resolve Linux runtime dependencies of {seed.name}')
        for line in output.stdout.splitlines():
            if 'not found' in line:
                raise ValueError(f'Unresolved Linux dependency: {line.strip()}')
            found = re.match(r'\s*(\S+)\s+=>\s+(/\S+)\s+\(', line)
            if not found or system.match(found[1]):
                continue
            source = Path(found[2]).resolve()
            if found[1] in owned_libraries and digest(source) != owned_libraries[found[1]]:
                raise ValueError(f'Linked library differs from the verified source build: {found[1]}')
            target = stage / 'lib' / found[1]
            target.parent.mkdir(exist_ok=True)
            if target.exists() and digest(target) != digest(source):
                raise ValueError(f'Conflicting Linux dependency: {found[1]}')
            if source != target.resolve():
                shutil.copy2(source, target)
            added.setdefault(found[1], source)
    stage_linux_notices(stage, [source for name, source in added.items() if name not in owned_libraries])
    return list(added.values())


def custom_music_resources(programs: list[dict], built: dict, roots: dict,
                           cache: dict, platform: str) -> tuple[list[tuple[Path, str]], dict]:
    """Use only the pinned source and matching generated GME build products."""
    selected = [p for p in programs if p.get('custom_music')]
    if not selected:
        return [], {}
    config = (roots['engine'] / 'cmake/GenesisCustomMusic.cmake').read_text(encoding='utf-8')
    pin = re.search(r'set\(_GENESIS_GME_REVISION\s+"([0-9a-f]{40})"\)', config)
    if not pin or cache.get('GENESIS_GME_SOURCE_DIR'):
        raise ValueError('Custom music releases require the committed default-branch GME source pin')
    if not cache.get('libgme_SOURCE_DIR') or not cache.get('libgme_BINARY_DIR'):
        raise ValueError('Missing configured GME source/build identity; reconfigure and rebuild')
    source = Path(cache['libgme_SOURCE_DIR']).resolve(strict=True)
    binary = Path(cache['libgme_BINARY_DIR']).resolve(strict=True)
    if not binary.is_relative_to(roots['build']):
        raise ValueError('GME binary directory is outside this title build')
    assert_clean(source, pin[1])
    if git(source, 'status', '--porcelain', '--untracked-files=all', '--ignored'):
        raise ValueError('GME release source contains uncommitted or ignored build inputs')
    identity = default_lineage(source, pin[1])
    if identity['repository'] != 'mstan/game-music-emu':
        raise ValueError('GME release source must use the engine-owned dependency origin')
    declarations = [('gme', 'gme'), ('cmake', 'cmake')]
    declarations += [(name, name) for name in (
        'CMakeLists.txt', 'license.txt', 'license.gpl2.txt', 'readme.txt', 'gme.txt')]
    expected = [(path, name) for relative, destination in declarations
                for path, name in resources(source / relative, destination)]
    name = 'libgme.dll' if platform == 'windows' else 'libgme.so.0'
    original = (binary / 'gme' / name).resolve(strict=True)
    if not original.is_relative_to(binary):
        raise ValueError('GME library is outside its configured build directory')
    library_sha = digest(original)
    payload = []
    for program in selected:
        directory = Path(built[program['target']]['executable']).parent
        library = directory / name
        if not directory.resolve().is_relative_to(roots['build']) or is_link(library):
            raise ValueError('GME release library must be a regular file in this title build')
        if digest(library) != library_sha:
            raise ValueError('Staged GME library differs from its configured source build; rebuild')
        payload.append((library, name))
        generated = directory / 'docs/libgme-source'
        for path, relative in expected:
            copy = generated / relative
            if is_link(copy) or digest(copy) != digest(path):
                raise ValueError('Generated GME source does not match its pinned commit; rebuild')
            payload.append((copy, 'docs/libgme-source/' + relative))
    identity['library'] = name
    identity['sha256'] = library_sha
    return payload, identity


def stage_linux_notices(stage: Path, libraries: list[Path]) -> None:
    if not libraries:
        return
    dest = stage / 'licenses/linux'
    dest.mkdir(parents=True)
    packages = set()
    if shutil.which('dpkg-query'):
        for library in libraries:
            lines = subprocess.check_output(['dpkg-query', '-S', '*/' + library.name], text=True).splitlines()
            packages.add(lines[0].rsplit(': ', 1)[0])
        versions = []
        for package in sorted(packages):
            name = package.split(':')[0]
            shutil.copy2(Path('/usr/share/doc') / name / 'copyright', dest / (name + '.copyright'))
            versions.append(subprocess.check_output(['dpkg-query', '-W',
                '-f=${binary:Package}\t${Version}\t${source:Package}\t${source:Version}\n', package], text=True).strip())
        shutil.copytree('/usr/share/common-licenses', dest / 'common-licenses')
        (dest / 'packages.tsv').write_text('binary\tversion\tsource\tsource_version\n' + '\n'.join(versions) + '\n')
        (dest / 'README.txt').write_text('Unmodified distribution libraries. Obtain corresponding sources with '
            'apt-get source SOURCE=SOURCE_VERSION using packages.tsv and the build distribution source repositories.\n')
    elif shutil.which('pacman'):
        for library in libraries:
            packages.add(subprocess.check_output(['pacman', '-Qqo', str(library)], text=True).strip())
        for package in sorted(packages):
            notice = Path('/usr/share/licenses') / package
            if notice.is_dir():
                shutil.copytree(notice, dest / package)
            info = subprocess.check_output(['pacman', '-Qi', package], text=True)
            (dest / (package + '.txt')).write_text(info)
        shutil.copytree('/usr/share/licenses/common', dest / 'common-licenses')
    else:
        raise ValueError('Cannot attribute bundled Linux libraries; use a supported distribution build host')


MSYS2_DATABASE = Path('var/lib/pacman/local')
# Every MinGW-w64 executable and DLL links this startup code and runtime support
# statically; its licence requires the notices in binary distributions.
MINGW_STATIC_RUNTIME = ('crt2.o', 'libmingw32.a', 'libmingwex.a')


def msys2_roots(paths: list) -> list[Path]:
    """MSYS2 installations (roots holding a pacman database) owning the given toolchain paths."""
    roots = []
    for value in paths:
        if not value or str(value).endswith('-NOTFOUND'):
            continue
        path = Path(value).resolve()
        for candidate in (path, *path.parents):
            if (candidate / MSYS2_DATABASE).is_dir():
                if candidate not in roots:
                    roots.append(candidate)
                break
    return roots


def _pacman_fields(path: Path) -> dict[str, list[str]]:
    fields, key = {}, None
    for line in path.read_text(encoding='utf-8').splitlines():
        if re.fullmatch(r'%[A-Z0-9]+%', line):
            key = line.strip('%')
            fields[key] = []
        elif not line:
            key = None
        elif key:
            fields[key].append(line)
    return fields


class MsysPackages:
    """Read-only view of the installed packages of one or more MSYS2 roots."""

    def __init__(self, roots: list[Path]):
        self.roots = list(roots)
        self.by_name: dict[str, list[tuple[dict, str]]] = {}
        self.by_path: dict[tuple[Path, str], dict] = {}
        for root in roots:
            for entry in sorted((root / MSYS2_DATABASE).iterdir()):
                if not (entry / 'desc').is_file() or not (entry / 'files').is_file():
                    continue
                desc = _pacman_fields(entry / 'desc')
                files = [f for f in _pacman_fields(entry / 'files').get('FILES', []) if not f.endswith('/')]
                package = {'root': root, 'name': desc['NAME'][0], 'version': desc['VERSION'][0],
                           'base': (desc.get('BASE') or desc['NAME'])[0], 'url': (desc.get('URL') or [''])[0],
                           'license': ' '.join(desc.get('LICENSE', [])), 'files': files}
                for relative in files:
                    self.by_name.setdefault(relative.rsplit('/', 1)[-1].casefold(), []).append((package, relative))
                    self.by_path[(root, relative.casefold())] = package

    def owner_of_copy(self, path: Path) -> dict | None:
        """The package containing a byte-identical file with this name."""
        wanted = digest(path)
        for package, relative in self.by_name.get(path.name.casefold(), []):
            original = package['root'] / relative
            if original.is_file() and digest(original) == wanted:
                return package
        return None

    def owner_of(self, path: Path) -> dict | None:
        path = path.resolve()
        for root in self.roots:
            if path.is_relative_to(root):
                return self.by_path.get((root, path.relative_to(root).as_posix().casefold()))
        return None


def package_licences(package: dict) -> list[tuple[Path, str]]:
    """(installed licence file, licenses/windows/ relative name) for one package."""
    found = []
    for relative in package['files']:
        parts = relative.split('/')
        if len(parts) >= 5 and parts[1:3] == ['share', 'licenses']:
            # Stable .txt names open on Windows and avoid release-forbidden
            # suffixes such as gcc-libs' COPYING.LIB.
            name = '/'.join(parts[3:])
            found.append((package['root'] / relative, name if name.lower().endswith('.txt') else name + '.txt'))
    if not found:
        raise ValueError(f'MSYS2 package {package["name"]} ships no licence files under share/licenses; '
                         'cannot attribute its bundled runtime')
    for path, _ in found:
        if not path.is_file() or is_link(path):
            raise ValueError(f'Licence file of MSYS2 package {package["name"]} is missing: {path.name}')
    return found


def stage_windows_notices(stage: Path, cache: dict, runtime_dirs: list[Path],
                          owned_libraries: dict[str, str]) -> list[dict]:
    """Stage the owning packages' licence texts for every bundled DLL and the static CRT.

    Fails closed: a DLL that is neither an engine-owned build product with its
    own notices nor an unmodified file of an installed MSYS2 package stops packaging.
    Run before stripping, while staged DLLs are still byte-identical to their packages.
    """
    toolchain = [cache.get(key) for key in ('CMAKE_C_COMPILER', 'CMAKE_CXX_COMPILER', 'GENESIS_MINGW_ROOT',
                                             'CMAKE_OBJDUMP', 'CMAKE_STRIP')]
    packages = MsysPackages(msys2_roots(toolchain + list(runtime_dirs)))
    components = []
    for library in sorted(stage.rglob('*'), key=lambda p: p.relative_to(stage).as_posix().casefold()):
        if library.suffix.lower() != '.dll' or not library.is_file():
            continue
        name = library.relative_to(stage).as_posix()
        if name in owned_libraries:
            if digest(library) != owned_libraries[name]:
                raise ValueError(f'Engine-owned library differs from its verified build: {name}')
            continue
        package = packages.owner_of_copy(library)
        if package is None:
            raise ValueError(f'No licence notice mapping for bundled Windows runtime {name}: it is not an '
                             'unmodified file of an installed MSYS2 toolchain package')
        components.append({'component': name, 'package': package})
    compiler = cache.get('CMAKE_C_COMPILER')
    if not compiler:
        raise ValueError('Cannot attribute the static MinGW-w64 runtime: the build records no C compiler')
    prefix = Path(compiler).resolve().parent.parent
    static = []
    for name in MINGW_STATIC_RUNTIME:
        package = packages.owner_of(prefix / 'lib' / name)
        if package is None or not (prefix / 'lib' / name).is_file():
            raise ValueError(f'Cannot attribute the static MinGW-w64 runtime ({name}): the compiler is not part '
                             'of an MSYS2 installation with a package database; package Windows releases '
                             'with the MSYS2 MinGW toolchain')
        if package not in static:
            static.append(package)
    for package in static:
        components.append({'component': 'MinGW-w64 runtime (static: ' + ', '.join(MINGW_STATIC_RUNTIME) + ')',
                           'package': package})
    dest = stage / 'licenses/windows'
    staged = {}
    rows = []
    for item in components:
        package = item['package']
        for source, relative in package_licences(package):
            name = safe_name('licenses/windows/' + relative)
            if name in staged and digest(staged[name]) != digest(source):
                raise ValueError(f'Conflicting Windows runtime licence files: {name}')
            staged[name] = source
        rows.append('\t'.join((item['component'], package['name'], package['version'], package['base'],
                               package['license'], package['url'])))
    dest.mkdir(parents=True, exist_ok=True)
    for name, source in staged.items():
        target = stage / name
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(source, target)
    (dest / 'packages.tsv').write_text('component\tpackage\tversion\tsource_package\tlicense\turl\n' +
                                       '\n'.join(rows) + '\n', encoding='utf-8')
    (dest / 'README.txt').write_text(
        'Windows runtime libraries and the statically linked MinGW-w64 runtime come from the MSYS2 MinGW\n'
        'toolchain packages listed in packages.tsv. Bundled DLLs are those packages\' files with symbols\n'
        'stripped. Each folder here holds that package\'s own licence files. Corresponding sources: the\n'
        'MSYS2 source package named in source_package at the listed version, from\n'
        'https://github.com/msys2/MINGW-packages and https://repo.msys2.org/mingw/sources/.\n', encoding='utf-8')
    return [{'component': item['component'], 'package': item['package']['name'],
             'version': item['package']['version']} for item in components]


def check_feedback_accessories(payload: dict[str, Path], accessories: tuple[str, ...], engine: Path) -> None:
    """A title whose report format the Genesis diagnostic does not handle never ships its files."""
    if accessories:
        return
    genesis_only = {digest(engine / relative) for relative in GENESIS_FEEDBACK_ACCESSORIES
                    if (engine / relative).is_file()}
    shipped = sorted(name for name, path in payload.items() if digest(path) in genesis_only)
    if shipped:
        raise ValueError('Genesis-format feedback accessories do not fit this title\'s report format: ' +
                         ', '.join(shipped))


def write_archive(stage: Path, output: Path, kind: str) -> None:
    files = sorted(p for p in stage.rglob('*') if p.is_file())
    if any(is_link(p) for p in stage.rglob('*')):
        raise ValueError('Package stage contains a link or reparse point')
    expected = {safe_name(p.relative_to(stage).as_posix()): digest(p) for p in files}
    if kind == 'zip':
        with zipfile.ZipFile(output, 'w', zipfile.ZIP_DEFLATED, compresslevel=9) as archive:
            for path in files:
                archive.write(path, path.relative_to(stage).as_posix())
        with zipfile.ZipFile(output) as archive:
            actual = {entry.filename: hashlib.sha256(archive.read(entry)).hexdigest() for entry in archive.infolist()}
    else:
        with tarfile.open(output, 'w:gz', compresslevel=9) as archive:
            for path in files:
                info = archive.gettarinfo(str(path), path.relative_to(stage).as_posix())
                info.uid = info.gid = 0
                info.uname = info.gname = ''
                with path.open('rb') as stream:
                    archive.addfile(info, stream)
        with tarfile.open(output, 'r:gz') as archive:
            actual = {entry.name: hashlib.sha256(archive.extractfile(entry).read()).hexdigest() for entry in archive if entry.isfile()}
    if actual != expected:
        raise ValueError('Archive content does not match the checked release stage')


def appimage(stage: Path, work: Path, output: Path, program: dict, roots: dict) -> None:
    appdir = work / 'AppDir'
    bindir = appdir / 'usr/bin'
    bindir.mkdir(parents=True)
    for path in stage.iterdir():
        dest = appdir / 'usr/lib' if path.name == 'lib' else bindir / path.name
        if path.is_dir():
            shutil.copytree(path, dest)
        else:
            shutil.copy2(path, dest)
    target = program['target']
    slug = re.sub(r'[^a-z0-9-]', '-', target.lower())
    icon = resource_path(program.get('icon', program['cover']), roots, '')
    from PIL import Image
    with Image.open(icon) as source:
        source.convert('RGBA').save(appdir / (slug + '.png'))
    (appdir / (slug + '.desktop')).write_text('[Desktop Entry]\nType=Application\nName=' + program['name'] +
        '\nExec=AppRun\nIcon=' + slug + '\nCategories=Game;\nTerminal=false\n', encoding='utf-8')
    (appdir / 'AppRun').write_text('#!/bin/sh\nset -eu\nHERE="$(dirname "$(readlink -f "$0")")"\n'
        'export RECOMP_HOST_LD_LIBRARY_PATH="${LD_LIBRARY_PATH:-}"\n'
        'export LD_LIBRARY_PATH="$HERE/usr/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"\n'
        'export SDL_JOYSTICK_HIDAPI_STEAM=1\nexport SDL_GAMECONTROLLER_ALLOW_STEAM_VIRTUAL_GAMEPAD=1\n'
        'cd "$(dirname "${APPIMAGE:-$0}")"\nexec "$HERE/usr/bin/' + target + '" "$@"\n', encoding='utf-8')
    (appdir / 'AppRun').chmod(0o755)
    packer = ENGINE / 'external/shared-cores/recomp-platform-core/linux/appimage.py'
    subprocess.run([sys.executable, packer, '--cache', roots['build'] / 'appimage-tools',
                    'pack', appdir, output], check=True)
    verify = work / 'appimage-verify'
    verify.mkdir()
    subprocess.run([str(output.resolve()), '--appimage-extract'], cwd=verify,
                   stdout=subprocess.DEVNULL, check=True)
    for original in bindir.rglob('*'):
        if original.is_file():
            restored = verify / 'squashfs-root' / original.relative_to(appdir)
            if not restored.is_file() or digest(restored) != digest(original):
                raise ValueError(f'AppImage content mismatch: {original.name}')


def cleanup_owned(work: Path) -> None:
    # Delete known, freshly created leaves and then empty directories; no
    # recursive deletion, reparse traversal, attribute clearing or shell fallback.
    if not re.fullmatch(r'[0-9a-f]{32}', work.name) or work.parent.name != 'package-work':
        raise ValueError('Refusing cleanup outside the owned package work directory')
    for directory, folders, files in os.walk(work, followlinks=False):
        for name in folders + files:
            path = Path(directory) / name
            if name == '.git' or (os.name == 'nt' and is_link(path)):
                raise ValueError('Unexpected repository or reparse point in owned package work; retained ' + str(work))
    for directory, folders, files in os.walk(work, topdown=False, followlinks=False):
        for name in files:
            (Path(directory) / name).unlink()
        for name in folders:
            path = Path(directory) / name
            if path.is_symlink():
                path.unlink()
            else:
                path.rmdir()
    work.rmdir()


def common_notices(stage: Path, roots: dict) -> None:
    dest = stage / 'licenses'
    dest.mkdir(exist_ok=True)
    engine = roots['engine']
    for name, relative in {
        'GCC-GPL-3.0': 'tools/release/licenses/GCC-GPL-3.0.txt',
        'GCC-Runtime-Exception-3.1': 'tools/release/licenses/GCC-Runtime-Exception-3.1.txt',
        'ymfm': 'runner/external/ymfm/LICENSE',
        'superzazu-z80': 'runner/external/superzazu/LICENSE',
        'clowncommon': 'runner/external/clowncommon/LICENCE.txt',
        'minicoro': 'runner/external/minicoro/LICENSE',
        'SDL2': 'external/SDL2/LICENSE.txt',
        'recomp-net': 'external/recomp-net/LICENSE',
        'rbengine': 'external/rbengine/LICENSE',
        'm68k-recomp-core': 'external/m68k-recomp-core/LICENSE',
        'z80-recomp-core': 'external/z80-recomp-core/LICENSE',
        'zlib': 'external/shared-cores/recomp-persistence-core/third_party/zlib/LICENSE',
        'SIL-Open-Font-License-1.1': 'tools/release/licenses/OFL-1.1.txt',
        'CC-BY-SA-4.0': 'tools/release/licenses/CC-BY-SA-4.0.txt',
    }.items():
        shutil.copy2(engine / relative, dest / (name + '.txt'))
    compression = engine / 'external/shared-cores/recomp-compression-core/LICENSE'
    if compression.is_file():
        shutil.copy2(compression, dest / 'recomp-compression-core.txt')
    # The manifest host and its TOML dependency were added together. Newer
    # packaging tools must also support clean builds pinned before that module.
    if (engine / 'runner/preloaded_mods.cpp').is_file():
        shutil.copy2(engine / 'tools/release/licenses/tomlc99.txt', dest / 'tomlc99.txt')
    ui = roots['ui']
    for name in ('stb_image', 'stb_image_write', 'stb_truetype'):
        text = (ui / f'src/third_party/{name}.h').read_text(encoding='utf-8')
        start = text.rindex('/*', 0, text.rindex('ALTERNATIVE A - MIT License'))
        (dest / (name + '.txt')).write_text(text[start:], encoding='utf-8')
    text = (ui / 'src/third_party/tinyfiledialogs.c').read_text(encoding='utf-8')
    (dest / 'tinyfiledialogs.txt').write_text(text[:text.index('*/') + 2], encoding='utf-8')
    text = (engine / 'runner/external/minicoro/minicoro.h').read_text(encoding='utf-8')
    start = text.index('Copyright (C) 2004-2016 Mike Pall')
    (dest / 'LuaCoco.txt').write_text(text[start:text.index('*/', start)], encoding='utf-8')


def documentation_update(source: Path, built_commit: str, requested: str,
                         declared: set[Path], payload: dict[str, Path], *, unmerged=None) -> tuple[dict[Path, bytes], dict]:
    """Read only existing shipped Markdown changes from verified default history."""
    commit = git(source, 'rev-parse', '--verify', '--end-of-options', requested + '^{commit}')
    if subprocess.run(['git', '-C', str(source), 'merge-base', '--is-ancestor', built_commit, commit],
                      stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode:
        raise ValueError('Documentation ref must descend from the compiled title commit')
    identity = default_lineage(source, commit, unmerged=unmerged)
    allowed = {path.resolve().relative_to(source).as_posix(): path.resolve()
               for path in payload.values() if path.resolve() in declared}
    changes = subprocess.check_output(['git', '-C', str(source), 'diff', '--raw', '-z',
        '--no-abbrev', '--no-renames', '--no-ext-diff', '--no-textconv', built_commit, commit, '--'])
    entries = changes.split(b'\0')
    if entries[-1] != b'':
        raise ValueError('Invalid documentation diff')
    entries.pop()
    if len(entries) % 2:
        raise ValueError('Invalid documentation diff')
    overrides = {}
    paths = []
    for header, name in zip(entries[::2], entries[1::2]):
        fields = header[1:].split() if header.startswith(b':') else []
        relative = name.decode('utf-8')
        if (len(fields) != 5 or fields[4] != b'M' or
                fields[0] not in (b'100644', b'100755') or fields[0] != fields[1] or
                relative not in allowed):
            raise ValueError('Documentation ref may only modify existing declared shipped title Markdown: ' + relative)
        overrides[allowed[relative]] = subprocess.check_output(
            ['git', '-C', str(source), 'show', '--no-ext-diff', '--no-textconv', commit + ':' + relative])
        paths.append(relative)
    identity['paths'] = sorted(paths)
    return overrides, identity


def reject_developer_runtime(executables: list[Path], cache: dict) -> None:
    """Inspect the unstripped staged programs before the existing strip step."""
    for flag in ('GENESIS_DEBUG_RINGS', 'GENESIS_REVIEW_INTERFACE',
                 'GEN_ENABLE_TRACE', 'GEN_DEV_TRACE', 'SONIC_REVERSE_DEBUG'):
        if str(cache.get(flag, '')).upper() in ('1', 'ON', 'TRUE', 'YES'):
            raise ValueError('Player build contains a development option: ' + flag)
    nm = cache.get('CMAKE_NM')
    if not nm or not Path(nm).is_file():
        raise ValueError('Release inspection requires the build toolchain nm executable')
    forbidden_symbols = ('s_bus_ring', 'bus_ring_push', 'review_listen',
                         'review_client', 'review_recv', 'review_dispatch')
    forbidden_text = (b'Bus ring (last ', b'[owner_review] Listening on ',
                      b'owner review requires GENESIS_OWNER_REVIEW=1')
    for executable in executables:
        data = executable.read_bytes()
        if any(marker in data for marker in forbidden_text):
            raise ValueError(executable.name + ': development bus history or listener remains')
        del data
        found = set()
        with subprocess.Popen([nm, '--defined-only', str(executable)], stdout=subprocess.PIPE,
                              stderr=subprocess.DEVNULL, text=True, errors='replace') as symbols:
            for line in symbols.stdout:
                fields = line.split()
                if not fields:
                    continue
                symbol = fields[-1].lstrip('_')
                for forbidden in forbidden_symbols:
                    if symbol == forbidden or symbol.startswith(forbidden + '.'):
                        found.add(forbidden)
            if symbols.wait():
                raise ValueError('Cannot inspect native symbols: ' + executable.name)
        if found:
            raise ValueError(executable.name + ': development symbols remain: ' + ', '.join(sorted(found)))


def pe_appended_bytes(path: Path) -> int:
    """Bytes of a PE file that lie past its sections and its COFF symbol/string table.

    strip rewrites a PE from its sections and keeps nothing else, so anything
    appended to the file (a PyInstaller one-file archive, an installer or
    self-extractor payload, an Authenticode signature) is silently dropped.
    """
    with path.open('rb') as stream:
        data = stream.read(65536)
        size = stream.seek(0, os.SEEK_END)

        def fail(why):
            raise ValueError(f'{path.name}: not a readable PE image ({why})')
        if len(data) < 64 or data[:2] != b'MZ':
            fail('no MZ header')
        header = struct.unpack_from('<I', data, 0x3C)[0]
        if header + 24 > len(data) or data[header:header + 4] != b'PE\0\0':
            fail('no PE header')
        sections, symbols_at, symbols, optional = struct.unpack_from('<2xHxxxxIIH', data, header + 4)
        table = header + 24 + optional
        if table + 40 * sections > len(data):
            fail('section table out of range')
        end = 0
        for index in range(sections):
            raw_size, raw_at = struct.unpack_from('<II', data, table + 40 * index + 16)
            if raw_size:
                end = max(end, raw_at + raw_size)
        if symbols_at:
            strings_at = symbols_at + 18 * symbols
            if strings_at + 4 > size:
                fail('symbol table out of range')
            stream.seek(strings_at)
            end = max(end, strings_at + struct.unpack('<I', stream.read(4))[0])
    if end > size:
        fail('sections extend past the end of the file')
    return size - end


# PyInstaller's CArchive cookie: magic, package length, TOC offset, TOC length,
# Python version, Python library name. TOC rows: row length, offset, stored
# length, unpacked length, compression flag, type code, then the name.
PYINSTALLER_COOKIE = struct.Struct('!8sIIii64s')
PYINSTALLER_MAGIC = b'MEI\014\013\012\013\016'
PYINSTALLER_ROW = struct.Struct('!IIIIBc')


def verify_pyinstaller_archive(path: Path) -> int:
    """Walk a frozen program's embedded archive; return its member count."""
    data = path.read_bytes()
    cookie = data.rfind(PYINSTALLER_MAGIC)
    if cookie < 0 or cookie + PYINSTALLER_COOKIE.size > len(data):
        raise ValueError(path.name + ': its embedded Python archive is missing')
    _, length, toc_at, toc_length, _, library = PYINSTALLER_COOKIE.unpack_from(data, cookie)
    start = cookie + PYINSTALLER_COOKIE.size - length
    if start < 0 or toc_at + toc_length > length:
        raise ValueError(path.name + ': its embedded Python archive is truncated')
    library = library.split(b'\0', 1)[0].decode('utf-8', 'replace')
    names, at = set(), start + toc_at
    while at < start + toc_at + toc_length:
        row, offset, stored, _, _, _ = PYINSTALLER_ROW.unpack_from(data, at)
        if row < PYINSTALLER_ROW.size or offset + stored > length:
            raise ValueError(path.name + ': its embedded Python archive has an invalid member')
        names.add(data[at + PYINSTALLER_ROW.size:at + row].split(b'\0', 1)[0].decode('utf-8', 'replace'))
        at += row
    if library and not any(Path(name).name.casefold() == library.casefold() for name in names):
        raise ValueError(path.name + ': its embedded Python archive lacks ' + library)
    return len(names)


def snapshot_natives(stage: Path, platform: str) -> dict:
    """Record every staged program that carries appended data, before anything rewrites it."""
    if platform != 'windows':
        return {}
    return {native.relative_to(stage).as_posix(): digest(native) for native in sorted(stage.rglob('*'))
            if native.suffix.lower() in ('.exe', '.dll') and pe_appended_bytes(native)}


def strip_natives(stage: Path, cache: dict) -> list[str]:
    """Strip symbols from staged programs, leaving any program with appended data untouched."""
    strip = cache.get('CMAKE_STRIP')
    if not strip or not Path(strip).is_file(): raise ValueError('Release packaging requires the build toolchain strip executable')
    kept = []
    for native in sorted(stage.rglob('*')):
        if native.suffix.lower() in ('.exe', '.dll'):
            if pe_appended_bytes(native):
                kept.append(native.relative_to(stage).as_posix())
                continue
            subprocess.run([strip, '--strip-unneeded', str(native)], check=True)
    return kept


def verify_helpers(stage: Path, appended: dict, frozen: list[dict], title: dict, platform: str,
                   scratch: Path) -> str:
    """Fail unless every bundled helper program is still byte-identical to what was built."""
    for name, expected in appended.items():
        if not (stage / name).is_file() or digest(stage / name) != expected:
            raise ValueError(name + ': its appended data changed while staging')
    specs = {spec['name']: spec for spec in title.get('distribution', {}).get('python_tools', [])}
    suffix = '.exe' if platform == 'windows' else ''
    checked = []
    for artifact in frozen:
        staged = stage / (artifact['name'] + suffix)
        if not staged.is_file() or digest(staged) != artifact['sha256']:
            raise ValueError(staged.name + ': differs from the frozen build output')
        members = verify_pyinstaller_archive(staged)
        detail = f'{staged.name} {members} archive members'
        command = specs.get(artifact['name'], {}).get('self_check')
        if command:
            if (platform == 'windows') != (sys.platform == 'win32'):
                raise ValueError(staged.name + ': its declared self-check needs a ' + platform + ' host')
            temp = scratch / 'helper-self-check' / artifact['name']
            temp.mkdir(parents=True, exist_ok=True)
            env = dict(os.environ, TEMP=str(temp), TMP=str(temp), TMPDIR=str(temp))
            result = subprocess.run([str(staged), *command], cwd=temp, env=env, stdin=subprocess.DEVNULL,
                                    capture_output=True)
            if result.returncode or not (result.stdout.strip() or result.stderr.strip()):
                raise ValueError(f'{staged.name}: self-check {" ".join(command)} exited {result.returncode}')
            detail += ', self-check ' + ' '.join(command) + ' passed'
        checked.append(detail)
    return '; '.join(checked + [name + ' appended data unchanged' for name in appended]) or 'no bundled helper programs'


# Exit status of a check-only run that found anything other than commits
# waiting for their merge. A check-only run that cannot finish exits 1.
CHECK_FAILED = 2

def describe(error: BaseException) -> str:
    if isinstance(error, subprocess.CalledProcessError):
        command = error.cmd if isinstance(error.cmd, str) else ' '.join(str(c) for c in error.cmd)
        return f'command exited {error.returncode}: {command}'
    if isinstance(error, KeyError):
        return f'missing field {error}'
    if isinstance(error, (ValueError, OSError)):
        return str(error)
    return f'{type(error).__name__}: {error}'


class Checks:
    """Ordered release checks shared by packaging and the check-only report.

    Packaging (collect=False) calls each action directly, so the first failure
    stops it exactly as before and nothing is relaxed. A check-only run
    (collect=True) records every outcome instead, marks checks that cannot run
    because one they need did not pass, and lists commits that are refused only
    until they are on their default branch. It never reaches the archive code.
    """

    def __init__(self, collect: bool):
        self.collect = collect
        self.results: list[dict] = []
        self.unmerged: list[dict] = []
        self.not_passed: dict[str, str] = {}

    def record_unmerged(self, identity: dict) -> None:
        if identity not in self.unmerged:
            self.unmerged.append(identity)

    def run(self, key: str, item: str, action, *, needs=()):
        if not self.collect:
            return action()
        missing = [name for name in needs if name in self.not_passed]
        if missing:
            self.fail(key, item, 'not run: ' + '; '.join(f'{name} {self.not_passed[name]}' for name in missing),
                      status='blocked')
            return None
        started = time.monotonic()
        try:
            value = action()
        except Exception as error:  # noqa: BLE001 - each failure is reported; none hides a later check
            self.fail(key, item, describe(error))
            self.results[-1]['seconds'] = round(time.monotonic() - started, 1)
            return None
        self.results.append({'check': key, 'item': item, 'status': 'passed',
                             'seconds': round(time.monotonic() - started, 1)})
        return value

    def fail(self, key: str, item: str, detail: str, *, status: str = 'failed') -> None:
        self.results.append({'check': key, 'item': item, 'status': status, 'detail': detail})
        self.not_passed.setdefault(key, 'did not pass (' + item + ')' if status == 'failed' else 'was blocked')

    def note(self, key: str, item: str, detail: str) -> None:
        self.results.append({'check': key, 'item': item, 'status': 'passed', 'detail': detail})

    def failures(self) -> list[dict]:
        return [row for row in self.results if row['status'] != 'passed']


FIELD_KINDS = {str: 'non-empty text', list: 'list', dict: 'object', bool: 'true or false'}


def title_field_errors(title, manifest: Path, platform: str, chosen: list[str]) -> list[str]:
    """Every title.json field the packager and converter freezer read, checked up front."""
    errors = []

    def field(container, name, kind, where, *, required=True):
        if not isinstance(container, dict):
            return None
        if name not in container:
            if required:
                errors.append(f'{where}: missing required field "{name}" ({FIELD_KINDS[kind]})')
            return None
        value = container[name]
        if not isinstance(value, kind) or (kind is str and not value) or (kind is not bool and isinstance(value, bool)):
            errors.append(f'{where}: field "{name}" must be {FIELD_KINDS[kind]}')
            return None
        return value

    def resource_specs(specs, where):
        for index, spec in enumerate(specs or []):
            at = f'{where}[{index}]'
            if not isinstance(spec, dict):
                errors.append(f'{at}: must be an object')
                continue
            field(spec, 'source', str, at)
            field(spec, 'destination', str, at)
            field(spec, 'programs', list, at, required=False)
            field(spec, 'extensions', list, at, required=False)
            field(spec, 'substitute_version', bool, at, required=False)

    if not isinstance(title, dict):
        return [f'{manifest}: must hold a JSON object']
    programs = field(title, 'programs', list, 'title')
    if programs is not None and not programs:
        errors.append('title: field "programs" must list at least one program')
    targets = []
    for index, program in enumerate(programs or []):
        where = f'programs[{index}]'
        if not isinstance(program, dict):
            errors.append(f'{where}: must be an object')
            continue
        target = field(program, 'target', str, where)
        targets.append(target)
        if target:
            where += f' ({target})'
        if target is None or not chosen or target in chosen:
            field(program, 'name', str, where)
            field(program, 'cover', str, where)
            for optional in ('brand', 'cover_name', 'icon', 'machine'):
                field(program, optional, str, where, required=False)
            resource_specs(field(program, 'resources', list, where, required=False), where + '.resources')
    distribution = field(title, 'distribution', dict, 'title', required=False) or {}
    resource_specs(field(distribution, 'resources', list, 'distribution', required=False), 'distribution.resources')
    host = field(distribution, platform, dict, 'distribution', required=False) or {}
    resource_specs(field(host, 'resources', list, f'distribution.{platform}', required=False),
                   f'distribution.{platform}.resources')
    for index, tool in enumerate(field(distribution, 'python_tools', list, 'distribution', required=False) or []):
        where = f'distribution.python_tools[{index}]'
        if not isinstance(tool, dict):
            errors.append(f'{where}: must be an object')
            continue
        field(tool, 'name', str, where)
        field(tool, 'entrypoint', str, where)
        field(tool, 'programs', list, where, required=False)
        check = field(tool, 'self_check', list, where, required=False)
        if check is not None and (not check or not all(isinstance(a, str) and a for a in check)):
            errors.append(f'{where}: field "self_check" must list the non-empty arguments of a quick command')
        resource_specs(field(tool, 'resources', list, where, required=False), where + '.resources')
    return [f'{manifest}: {error}' for error in errors]


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--title', type=Path, required=True)
    parser.add_argument('--build-dir', type=Path, required=True)
    parser.add_argument('--output', type=Path, help='Package to write (required unless --check-only)')
    parser.add_argument('--platform', choices=('windows', 'linux'), required=True)
    parser.add_argument('--format', choices=('zip', 'tar', 'appimage'))
    parser.add_argument('--program', action='append', default=[])
    parser.add_argument('--runtime-dir', action='append', type=Path, default=[])
    parser.add_argument('--configuration', default='Release')
    parser.add_argument('--purpose', choices=('release', 'review'), default='release',
                        help='review: optimized nonpublishable private archive with review controls')
    parser.add_argument('--tools-python', help='Build-host Python containing the engine release requirements')
    parser.add_argument('--documentation-ref', help='Merged title ref containing only shipped Markdown updates')
    parser.add_argument('--replace', action='store_true')
    parser.add_argument('--check-only', action='store_true',
                        help='Run every packaging check, report all failures and write no package')
    parser.add_argument('--report', type=Path, help='--check-only: JSON report path; a text summary goes beside it')
    parser.add_argument('--scratch', type=Path,
                        help='--check-only: put the check scratch (stage and converters) under this '
                             'directory instead of the build directory')
    args = parser.parse_args()
    if args.purpose == 'review':
        if args.format not in (None, 'zip'):
            parser.error('Review packages use the explicit .review.zip format')
        args.format = 'zip'
        if args.output and not args.output.name.endswith('.review.zip'):
            parser.error('Review output must end in .review.zip')
    if args.check_only:
        if not args.report:
            parser.error('--check-only requires --report')
        if args.replace:
            parser.error('--check-only never writes a package; --replace does not apply')
        return check_only(args)
    for name in ('report', 'scratch'):
        if getattr(args, name):
            parser.error('--' + name.replace('_', '-') + ' belongs to --check-only')
    if not args.output:
        parser.error('the following arguments are required: --output')
    return package(args, Checks(collect=False))


def check_only(args) -> int:
    checks = Checks(collect=True)
    report = {'format': 1, 'kind': 'genesis-package-check', 'title': str(args.title.resolve()),
              'build': str(args.build_dir.resolve()), 'platform': args.platform,
              'purpose': args.purpose, 'publishable': args.purpose == 'release'}
    try:
        package(args, checks, report)
        internal = None
    except Exception as error:  # noqa: BLE001 - reported, then exit 1
        internal = describe(error)
        checks.fail('internal', 'Package check could not finish', internal)
    failures = checks.failures()
    status = 1 if internal else (CHECK_FAILED if failures else 0)
    report.update({'result': 'pass' if status == 0 else 'fail', 'exit_code': status,
                   'refused_until_merged': checks.unmerged, 'failures': failures, 'checks': checks.results})
    lines = [f'Package check: {report["result"].upper()} (exit {status}) for {report["title"]}',
             f'Build: {report["build"]}', '']
    lines += [f'{row["status"].upper()} {row["check"]}: {row["item"]}: {row["detail"]}' for row in failures]
    if checks.unmerged:
        lines += ['', 'Refused until merged (a package run stops here until these are on the default branch):']
        lines += [f'  {u["repository"]} {u["commit"]}: {u["reason"]} ({u["default_branch"]} is {u["default_commit"]})'
                  for u in checks.unmerged]
    passed = sum(1 for row in checks.results if row['status'] == 'passed')
    lines += ['', f'{passed} checks passed, {len(failures)} did not.']
    path = args.report.resolve()
    path.parent.mkdir(parents=True, exist_ok=True)
    try:
        write_json(path, report)
    except (MemoryError, OSError, TypeError, ValueError) as error:
        # Keep the failure list even when the full report cannot be written.
        status = 1
        brief = {key: report.get(key) for key in ('format', 'kind', 'title', 'build', 'platform',
                                                   'refused_until_merged', 'failures')}
        brief.update({'result': 'fail', 'exit_code': status, 'report_error': describe(error)})
        write_json(path, brief)
        lines.insert(0, 'Full report could not be written (' + describe(error) + '); failures only.')
    path.with_suffix('.txt').write_text('\n'.join(lines) + '\n', encoding='utf-8')
    print('\n'.join(lines))
    return status


def package(args, checks: Checks, report: dict | None = None) -> int:
    """Packaging, or with checks.collect the check-only report; one sequence for both."""
    collect = checks.collect
    build, manifest = args.build_dir.resolve(), args.title.resolve()
    output = args.output.resolve() if args.output else build / 'check-only.package'
    if not collect and output.exists() and not args.replace:
        raise ValueError('Output already exists; use --replace to replace it after successful verification')
    # A check-only run owns one scratch directory from the start; packaging
    # creates its own just before staging, exactly as before.
    scratch = args.scratch.resolve() if collect and args.scratch else build
    work = scratch / 'package-work' / uuid.uuid4().hex if collect and build.is_dir() else None
    if work is not None:
        work.mkdir(parents=True)
    try:
        return _package(args, checks, report, build, manifest, output, work)
    finally:
        if work is not None and work.exists():
            try:
                cleanup_owned(work)
            except (OSError, ValueError) as error:
                checks.fail('cleanup', 'Delete the check scratch', 'retained ' + str(work) + ': ' + str(error))


def _package(args, checks, report, build, manifest, output, work) -> int:
    collect = checks.collect
    unmerged = checks.record_unmerged if collect else None
    run = checks.run
    if collect and work is None:
        checks.fail('build-record', 'Build directory', f'{build} is not a directory')
    run('release-profile', 'Release, HLE, no debug rings (GenesisRequireRelease)',
        lambda: subprocess.run(['cmake', '-DGENESIS_RELEASE_BUILD_DIR=' + str(build),
                                '-DGENESIS_PACKAGE_PURPOSE=' + args.purpose, '-P',
                                str(ENGINE / 'cmake/GenesisRequireRelease.cmake')], check=True))

    def build_record():
        info = read_build_info(build, args.configuration)
        if Path(info['title_manifest']).resolve() != manifest:
            raise ValueError('The build belongs to a different title manifest')
        if info['system'] != ('Windows' if args.platform == 'windows' else 'Linux'):
            raise ValueError('Package platform does not match the configured build')
        profiles = ('release', 'review') if args.purpose == 'review' else ('release',)
        if info['configuration'] != 'Release' or info['profile'] not in profiles:
            raise ValueError('Only an optimized Release configuration may be packaged')
        return info
    info = run('build-record', 'Shared title build record: this title, platform, optimized Release', build_record)
    cache = run('build-record', 'CMake cache readable', lambda: cmake_cache(build)) or {}
    run('source-overrides', 'No development source overrides', lambda: reject_source_overrides(info, cache),
        needs=('build-record',))

    def load_title():
        title = json.loads(manifest.read_text(encoding='utf-8'))
        if not isinstance(title, dict) or title.get('format') != 1:
            raise ValueError('Unsupported title manifest format')
        return title
    title = run('title-manifest', 'title.json readable, format 1', load_title)

    def fields():
        errors = title_field_errors(title, manifest, args.platform, args.program)
        if errors:
            raise ValueError('Invalid title manifest fields: ' + '; '.join(errors))
    run('title-fields', 'Every title.json field the packager reads', fields, needs=('title-manifest',))

    def selection():
        available = {p['target']: p for p in title['programs']}
        selected = args.program or list(available)
        if len(set(selected)) != len(selected) or any(p not in available for p in selected):
            raise ValueError('Unknown or repeated program selection')
        programs = [available[p] for p in selected]
        kind = args.format or ('zip' if args.platform == 'windows' else 'appimage')
        if args.platform == 'windows' and kind != 'zip' or kind == 'appimage' and len(programs) != 1:
            raise ValueError('Windows uses ZIP; an AppImage contains exactly one selected program')
        return selected, programs, kind
    selected, programs, kind = run('program-selection', 'Program selection and package format', selection,
                                   needs=('title-manifest',)) or ([], [], None)
    public = run('sources', 'Title, engine, UI and companion sources clean, pinned and on default history',
                 lambda: verify_review_sources(info) if args.purpose == 'review' else verify_sources(info, unmerged=unmerged),
                 needs=('build-record',))

    # Packaging tools may advance without recompiling unchanged game code.
    # Keep their clean default-branch identity separate from the build's pins.
    def tool_identity():
        tooling_commit = git(ENGINE, 'rev-parse', 'HEAD')
        assert_clean(ENGINE, tooling_commit)
        return default_lineage(ENGINE, tooling_commit, title=True, unmerged=unmerged, purpose=args.purpose)
    tooling = run('packaging-tool', 'Packaging tool checkout clean and on default history', tool_identity)
    if public is not None:
        public['packaging_tool'] = tooling
    roots = {key: Path(info[key + '_root']).resolve() for key in ('source', 'engine', 'ui')} if info else {}
    roots['build'] = build

    suffix = '.exe' if args.platform == 'windows' else ''
    built = {p['target']: p for p in info['programs']} if info else {}
    for program in programs:
        run('binary-quality', program['target'] + ': optimized release/HLE quality record',
            lambda program=program: verify_binary_quality(Path(built[program['target']]['executable']), purpose=args.purpose, profile=info['profile']),
            needs=('build-record',))

    def freeze():
        if not selected_tools(title, selected):
            return []
        command = [args.tools_python or sys.executable, '-B', str(ENGINE / 'tools/freeze_title_tools.py'),
                   '--title', str(manifest), '--build-dir', str(build), '--engine-root', str(roots['engine'])]
        for program in selected:
            command += ['--program', program]
        if collect:
            command += ['--scratch', str(work / 'converters')]
        subprocess.run(command, check=True)
        listing = (work / 'converters' if collect else build) / 'frozen-title-tools.json'
        return json.loads(listing.read_text(encoding='utf-8'))
    frozen_artifacts = run('converter-freeze', 'Converters frozen from committed sources, with runtime notices',
                           freeze, needs=('build-record', 'program-selection')) or []
    images = []
    executable_paths = []
    payload = {}
    version_templates = set()
    declared_documentation = set()

    def add(source: Path, destination: str, extensions=None, *, substitute_version=False, exclude=(), documentation=False):
        if substitute_version and not source.is_file():
            raise ValueError('Version substitution requires a declared text file')
        # Build outputs, and a check-only run's own scratch wherever --scratch puts it, are not committed files.
        generated = source.resolve().is_relative_to(build) or (
            collect and work is not None and source.resolve().is_relative_to(work.resolve()))
        for path, name in resources(source, destination, tracked=not generated, extensions=extensions):
            if path.name.casefold() in exclude:
                continue
            old = next((n for n in payload if n.casefold() == name.casefold()), None)
            if old is not None and (digest(payload[old]) != digest(path)
                                    or (old in version_templates) != substitute_version):
                raise ValueError(f'Conflicting release resource: {name}')
            payload[name] = path
            if substitute_version:
                version_templates.add(name)
            if (documentation and path.suffix.lower() == '.md' and
                    path.resolve().is_relative_to(roots['source']) and
                    not path.resolve().is_relative_to(build)):
                declared_documentation.add(path.resolve())

    def declare(item, action):
        return run('payload', item, action, needs=('build-record', 'program-selection'))

    for program in programs:
        target = program['target']
        record = built.get(target) if collect else built[target]
        if record is None:
            checks.fail('payload', target + ': build record', 'the build records no program ' + target)
            continue
        executable = Path(record['executable'])
        run('binary-stamps', target + ': source/engine (and UI/companion) commit stamps',
            lambda executable=executable: verify_binary_stamps(executable, info), needs=('build-record',))
        declare(target + ': executable', lambda executable=executable: add(executable, executable.name))
        executable_paths.append(executable)
        images.extend(run('original-inputs', target + ': original input records',
                          lambda record=record: program_image_pairs(record)) or [])

        def cover(program=program):
            path = resource_path(program['cover'], roots, suffix)
            add(path, 'assets/img/' + program.get('cover_name', path.name))
        declare(target + ': cover', cover)
        if program.get('brand'):
            declare(target + ': brand', lambda program=program:
                    add(resource_path(program['brand'], roots, suffix), 'assets/img/brand_game.tga'))
    for artifact in frozen_artifacts:
        def converter(artifact=artifact):
            executable = Path(artifact['executable'])
            if digest(executable) != artifact['sha256']:
                raise ValueError('Frozen converter changed after its source build')
            add(executable, executable.name)
            for notice in artifact['licenses']:
                add(Path(notice['source']), notice['destination'])
        declare('converter ' + artifact['name'] + ': executable and runtime notices', converter)
    # Common source assets are an engine-owned explicit list, independent of any
    # leftovers in a reused build/bin. Title resources extend this list.
    # Each program's declared cover was added above. The shared UI's sample
    # cover is not a title resource; a title may supply its own with that name.
    excluded_covers = ('boxart_sonic1.tga',)
    for relative, destination in [('assets/common/fonts', 'assets/fonts'), ('assets/common/img', 'assets/img'),
        ('assets/consoles/genesis/img', 'assets/img'),
        ('LICENSE', 'licenses/recomp-ui.txt'), ('src/third_party/imgui/LICENSE.txt', 'licenses/Dear-ImGui.txt')]:
        declare('UI ' + relative, lambda relative=relative, destination=destination:
                add(roots['ui'] / relative, destination, exclude=excluded_covers))
    accessories = feedback_accessories(programs)
    for relative in accessories:
        declare('feedback accessory ' + relative, lambda relative=relative: add(roots['engine'] / relative, relative))

    def native_license():
        license = roots['source'] / 'LICENSE.md'
        if not license.is_file():
            license = roots['engine'] / 'LICENSE.md'
        license_text = license.read_text(encoding='utf-8').upper()
        if 'POLYFORM NONCOMMERCIAL' not in license_text or 'AFFERO GENERAL PUBLIC LICENSE' in license_text:
            raise ValueError('Game package license must be the native release license')
        add(license, 'LICENSE')
    declare('LICENSE: the native release licence', native_license)
    declare('THIRD-PARTY-LICENSES.md', lambda: add(roots['engine'] / 'THIRD-PARTY-LICENSES.md', 'THIRD-PARTY-LICENSES.md'))

    def permissions():
        path = roots['source'] / 'PERMISSIONS.md'
        if not path.is_file():
            path = roots['engine'] / 'PERMISSIONS.md'
        if path.is_file():
            add(path, 'PERMISSIONS.md')
    declare('PERMISSIONS.md', permissions)

    def declarations():
        distribution = title.get('distribution', {})
        specs = list(distribution.get('resources', []))
        specs += distribution.get(args.platform, {}).get('resources', [])
        for program in programs:
            specs += program.get('resources', [])
        return specs
    for spec in run('payload', 'title resource declarations', declarations, needs=('title-manifest',)) or []:
        if spec.get('programs') and not set(spec['programs']).intersection(selected):
            continue
        declare('title resource ' + str(spec.get('destination')), lambda spec=spec: add(
            resource_path(spec['source'], roots, suffix), spec['destination'].replace('@exe@', suffix),
            spec.get('extensions'), substitute_version=spec.get('substitute_version', False),
            documentation=bool(args.documentation_ref)))
    music_payload, music_identity = declare('custom music', lambda: custom_music_resources(
        programs, built, roots, cache, args.platform)) or ([], {})
    for source, destination in music_payload:
        declare('custom music ' + destination, lambda source=source, destination=destination: add(source, destination))
    if music_identity and public is not None:
        public['custom_music'] = music_identity
    declare('feedback accessories fit the report format',
            lambda: check_feedback_accessories(payload, accessories, roots['engine']))

    def no_source_record():
        if any(name.casefold() == 'source.json' for name in payload):
            raise ValueError('SOURCE.json is generated from the checked build, not a title resource')
    declare('SOURCE.json is generated, not a resource', no_source_record)
    documentation = {}
    if args.documentation_ref:
        def documentation_ref():
            overrides, identity = documentation_update(roots['source'], info['source_commit'],
                                                       args.documentation_ref, declared_documentation, payload,
                                                       unmerged=unmerged)
            if public is not None:
                public['documentation'] = identity
            return overrides
        documentation = run('documentation', 'Documentation ref: shipped Markdown only, on default history',
                            documentation_ref, needs=('build-record',)) or {}
    if not collect:
        work = build / 'package-work' / uuid.uuid4().hex
    stage = work / 'stage' if work is not None else build / 'package-work' / 'unavailable'
    if not collect:
        stage.mkdir(parents=True)
    pending = None
    try:
        def copy_payload():
            if collect:
                stage.mkdir(parents=True)
            for name, source in payload.items():
                destination = stage / name
                destination.parent.mkdir(parents=True, exist_ok=True)
                if source.resolve() in documentation:
                    data = documentation[source.resolve()]
                    if name in version_templates:
                        data = data.replace(b'@VERSION@', info['version'].encode('utf-8'))
                    destination.write_bytes(data)
                elif name in version_templates:
                    text = source.read_text(encoding='utf-8').replace('@VERSION@', info['version'])
                    destination.write_text(text, encoding='utf-8')
                else:
                    shutil.copy2(source, destination)
        run('stage', 'Copy the payload into the package stage', copy_payload,
            needs=('build-record', 'program-selection'))
        run('common-notices', 'Engine and UI third-party notices', lambda: common_notices(stage, roots),
            needs=('stage',))

        def readme():
            if 'README.txt' not in payload:
                names = ', '.join(p['name'] for p in programs)
                launch = executable_paths[0].name if args.platform == 'windows' else (
                    output.name if kind == 'appimage' else './run.sh')
                readme = names + '\n\nOpen ' + launch
                readme += ' and select your original game image. Use the launcher Mods page for optional features.\n'
                (stage / 'README.txt').write_text(readme, encoding='utf-8')
        run('readme', 'README.txt', readme, needs=('stage', 'title-fields'))
        if args.purpose == 'release':
            run('developer-boundary', 'No developer bus history or owner-review listener',
                lambda: reject_developer_runtime([stage / path.name for path in executable_paths], cache),
                needs=('stage', 'build-record'))
        else:
            def review_boundary():
                for flag in ('GENESIS_DEBUG_RINGS', 'GEN_ENABLE_TRACE', 'GEN_DEV_TRACE', 'SONIC_REVERSE_DEBUG'):
                    if str(cache.get(flag, '')).upper() in ('1', 'ON', 'TRUE', 'YES'):
                        raise ValueError('Review packages also require diagnostic rings disabled: ' + flag)
                if str(cache.get('GENESIS_NATIVE_PGO', '')).upper() == 'GENERATE':
                    raise ValueError('PGO training binaries are not review candidates')
                (stage / 'REVIEW-NOTICE.txt').write_text(
                    'Private optimized review build. Not publishable as a player release.\n', encoding='utf-8')
            run('review-boundary', 'Nonpublishable optimized review; no diagnostic rings or PGO training',
                review_boundary, needs=('stage', 'build-record'))
        runtime_dirs = args.runtime_dir + [p.parent for p in executable_paths]
        owned_libraries = {music_identity['library']: music_identity['sha256']} if music_identity else {}
        if args.platform == 'windows':
            run('runtime-closure', 'Windows runtime DLL closure and architecture',
                lambda: windows_closure(stage, cache, runtime_dirs), needs=('stage',))
            run('runtime-notices', 'Licence notices for every bundled runtime DLL and the static CRT',
                lambda: stage_windows_notices(stage, cache, runtime_dirs, owned_libraries),
                needs=('stage', 'runtime-closure'))
            appended = run('appended-data', 'Programs carrying appended data (archives, payloads, signatures)',
                           lambda: snapshot_natives(stage, args.platform), needs=('stage',))
            kept = run('strip', 'Strip native images; never a program carrying appended data',
                       lambda: strip_natives(stage, cache), needs=('stage', 'appended-data'))
            if collect and kept:
                checks.note('strip', 'Left unstripped: appended data', ', '.join(kept))
        else:
            run('runtime-closure', 'Linux runtime closure and notices',
                lambda: linux_closure(stage, runtime_dirs, owned_libraries), needs=('stage',))
            if kind != 'appimage':
                def wrappers():
                    for index, program in enumerate(programs):
                        name = 'run.sh' if index == 0 else 'run-' + program['target'] + '.sh'
                        wrapper = stage / name
                        wrapper.write_text('#!/bin/sh\nset -eu\nHERE="$(dirname "$(readlink -f "$0")")"\n'
                            'export LD_LIBRARY_PATH="$HERE/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"\n'
                            'exec "$HERE/' + program['target'] + '" "$@"\n', encoding='utf-8')
                        wrapper.chmod(0o755)
                run('launch-scripts', 'Linux launch scripts', wrappers, needs=('stage',))
        if args.platform != 'windows':
            appended = {}
        helpers = run('helper-integrity', 'Bundled helper programs intact: byte-identical to the build, archive whole, '
                      'declared self-check passes', lambda: verify_helpers(
                          stage, appended or {}, frozen_artifacts, title, args.platform, work),
                      needs=('stage', 'strip', 'converter-freeze') if args.platform == 'windows' else
                      ('stage', 'converter-freeze'))
        if collect and helpers:
            checks.note('helper-integrity', 'Bundled helper programs checked', helpers)
        private_paths = [build, build.parent, *(roots[key] for key in ('source', 'engine', 'ui') if key in roots),
                         Path.home()]
        private_paths += [image.resolve() for image, _ in images]
        private_paths += [image.parent for image, _ in images]
        inputs = run('original-inputs', 'Identity of every original image the build read',
                     lambda: original_inputs(images), needs=('build-record',))
        report_rows = run('package-scan', 'No original image file and no machine path in any staged file',
                          lambda: scan_staged(stage, inputs, private_paths), needs=('stage', 'original-inputs'))
        if not collect:
            reports = build / 'package-reports'
            reports.mkdir(exist_ok=True)
            write_json(reports / (output.name + '.audit.json'), report_rows)
            refused = staged_refusals(report_rows)
            if refused:
                raise ValueError('Release contains an original image or private build paths: ' + '; '.join(refused))
        else:
            report['audit'] = report_rows
            for line in staged_refusals(report_rows or []):
                checks.fail('package-scan', line.split(' ', 1)[0], line)
            files = sorted((p for p in stage.rglob('*') if p.is_file()), key=lambda p: -p.stat().st_size) if stage.is_dir() else []
            report['sizes'] = {'stage_bytes': sum(p.stat().st_size for p in files),
                               'files': [{'name': p.relative_to(stage).as_posix(), 'bytes': p.stat().st_size} for p in files]}
            checks.note('sizes', 'Staged payload size (packaging sets no size limit)',
                        f'{len(files)} files, {report["sizes"]["stage_bytes"]} bytes')

        def source_record():
            record = dict(public)
            record['format'] = 1
            record['programs'] = [{'target': p['target'], 'name': p['name'], 'sha256': digest(stage / Path(built[p['target']]['executable']).name), 'build_sha256': digest(Path(built[p['target']]['executable']))} for p in programs]
            record['version'] = info['version']
            record['profile'] = info['profile']
            record['purpose'] = args.purpose
            record['publishable'] = args.purpose == 'release'
            record['inputs'] = [{'name': item['name'], 'sha256': item['sha256']} for item in inputs]
            record['converters'] = [{'name': item['name'], 'sha256': item['sha256']} for item in frozen_artifacts]
            return record
        record = run('source-record', 'SOURCE.json provenance record', source_record,
                     needs=('sources', 'packaging-tool', 'title-fields', 'stage', 'original-inputs'))
        if collect:
            report['source_record'] = record
            # A check-only run ends here: no SOURCE.json is staged and no archive is written.
            return 0
        (stage / 'SOURCE.json').write_text(json.dumps(record, indent=2) + '\n', encoding='utf-8')
        output.parent.mkdir(parents=True, exist_ok=True)
        pending = output.with_name(output.name + '.pending-' + uuid.uuid4().hex)
        if kind == 'appimage':
            appimage(stage, work, pending, programs[0], roots)
        else:
            write_archive(stage, pending, kind)
        archive_sha = digest(pending)
        os.replace(pending, output)
        (reports / (output.name + '.sha256')).write_text(archive_sha + '  ' + output.name + '\n', encoding='ascii')
        print('Built ' + str(output) + '\nSHA256 ' + archive_sha)
    finally:
        if pending and pending.exists():
            pending.unlink()
        if not collect:
            try:
                cleanup_owned(work)
            except (OSError, ValueError) as error:
                print('Package scratch retained: ' + str(work) + ': ' + str(error), file=sys.stderr)
    return 0


def write_json(path: Path, value) -> None:
    # Streams the same text json.dumps(value, indent=2) + newline would build in memory.
    with path.open('w', encoding='utf-8') as stream:
        json.dump(value, stream, indent=2)
        stream.write('\n')


if __name__ == '__main__':
    try:
        sys.exit(main())
    except (ValueError, OSError, subprocess.CalledProcessError) as error:
        print('ERROR: ' + str(error), file=sys.stderr)
        sys.exit(1)
