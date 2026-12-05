"""Explicit, committed title resources shared by packaging and converter freezing."""
from __future__ import annotations
import fnmatch
import hashlib
import os
from pathlib import Path, PurePosixPath
import re
import stat
import subprocess

FORBIDDEN = ('*.bin', '*.gen', '*.smd', '*.rom', '*.iso', '*.chd', '*.cue', '*.bios',
             '*.sav', '*.srm', '*.ram', '*.vram', '*.replay*', '*.log', '*.map', '*.pdb',
             '*.obj', '*.o', '*.lib', '*.a', '*.pyc', '*.pyo', '*.dmp', '*.tmp',
             '*savestate*', '*ramdump*', '*dispatch_misses*', '*floor_coverage*',
             '*interior_label_misses*', '*floor_unsafe*', 'settings.ini', 'mods.ini',
             'rka-video.ini', 'rom*.cfg', 'cmakecache.txt', 'genesis-title-build*.json')


# The engine's player-feedback guide and replay helper handle only the Genesis
# runner's report format (GENESISREPLAY with .sav/.config.ini/.mods.txt
# sidecars). Companion machines (title.json "machine" other than "genesis")
# record their own format, so these files ship only with Genesis programs.
GENESIS_FEEDBACK_ACCESSORIES = ('docs/PLAYER_FEEDBACK.md', 'tools/replay_diagnostic.py')


def feedback_accessories(programs: list[dict]) -> tuple[str, ...]:
    """Engine feedback accessories that fit the selected programs' report format."""
    if any(program.get('machine', 'genesis') == 'genesis' for program in programs):
        return GENESIS_FEEDBACK_ACCESSORIES
    return ()


def digest(path: Path) -> str:
    with path.open('rb') as stream:
        return hashlib.file_digest(stream, 'sha256').hexdigest()


def safe_name(name: str) -> str:
    value = PurePosixPath(name.replace('\\', '/'))
    if not name or not value.parts or value.is_absolute() or any(p in ('..', '') or ':' in p for p in value.parts):
        raise ValueError(f'Unsafe package path: {name}')
    if any(part.lower() in ('.git', '__pycache__') for part in value.parts):
        raise ValueError(f'Forbidden package path: {name}')
    base = value.name.lower()
    if any(fnmatch.fnmatch(base, pattern) for pattern in FORBIDDEN):
        raise ValueError(f'Forbidden release file: {name}')
    if re.search(r'(?:^|/)(?:cd-speed|fast-loading)(?:/|\.)', str(value), re.I):
        raise ValueError(f'Forbidden loading package: {name}')
    return str(value)


def is_link(path: Path) -> bool:
    info = path.lstat()
    return stat.S_ISLNK(info.st_mode) or bool(getattr(info, 'st_file_attributes', 0) & 0x400)


def resources(source: Path, destination: str, *, tracked: bool = True, extensions=None):
    if is_link(source):
        raise ValueError(f'Release resource is a link or reparse point: {source}')
    if source.is_file():
        if tracked:
            subprocess.run(['git', '-C', str(source.parent), 'ls-files', '--error-unmatch', '--', source.name],
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=True)
        yield source, safe_name(destination)
        return
    if not source.is_dir():
        raise ValueError(f'Missing declared release resource: {source}')
    if tracked:
        listed = subprocess.check_output(['git', '-C', str(source), 'ls-files', '-z', '--', '.'])
        names = [name for name in listed.decode('utf-8').split('\0') if name]
        if not names:
            raise ValueError(f'No committed files under declared resource directory: {source}')
        for name in sorted(names):
            path = source / name
            if extensions is not None and path.suffix.lower() not in extensions:
                continue
            if not path.is_file() or is_link(path):
                raise ValueError(f'Resource contains an uninitialized dependency or link: {path}')
            yield path, safe_name(destination.rstrip('/') + '/' + Path(name).as_posix())
        return
    for directory, folders, files in os.walk(source, followlinks=False):
        for entry in folders + files:
            path = Path(directory) / entry
            if is_link(path):
                raise ValueError(f'Release resource contains a link or reparse point: {path}')
        for entry in sorted(files):
            path = Path(directory) / entry
            if extensions is not None and path.suffix.lower() not in extensions:
                continue
            relative = path.relative_to(source).as_posix()
            yield path, safe_name(destination.rstrip('/') + '/' + relative)


def resource_path(value: str, roots: dict[str, Path], suffix: str) -> Path:
    value = value.replace('@exe@', suffix)
    for key, root in roots.items():
        for token in ('@' + key + '@/', '@' + key + '/'):
            if value.startswith(token):
                relative = value[len(token):]
                break
        else:
            continue
        break
    else:
        root, relative = roots['source'], value
    if Path(relative).is_absolute() or '..' in PurePosixPath(relative.replace('\\', '/')).parts:
        raise ValueError(f'Resource must stay inside its declared source root: {value}')
    path = (root / relative).resolve()
    if not path.is_relative_to(root.resolve()):
        raise ValueError(f'Resource escapes its declared source root: {value}')
    return path
