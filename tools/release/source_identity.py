"""Release provenance for a title and its pinned, clean source dependencies."""
from __future__ import annotations

import json
from pathlib import Path
import re
import subprocess


def git(directory: Path, *args: str) -> str:
    result = subprocess.run(['git', '-c', 'core.fsmonitor=false', '-C', str(directory), *args],
                            capture_output=True, text=True, encoding='utf-8', errors='replace')
    if result.returncode:
        raise ValueError(f'Git source check failed in {directory.name}: {result.stderr.strip()}')
    return result.stdout.strip()


def assert_clean(directory: Path, expected: str) -> None:
    if git(directory, 'rev-parse', 'HEAD') != expected:
        raise ValueError(f'Stale build identity: {directory.name}; reconfigure and rebuild')
    changed = git(directory, 'status', '--porcelain', '--untracked-files=normal', '--ignore-submodules=all')
    if changed:
        raise ValueError(f'Uncommitted release inputs in {directory.name}:\n{changed}')


def repository(directory: Path) -> str:
    origin = git(directory, 'remote', 'get-url', 'origin')
    found = re.fullmatch(r'(?:https://github\.com/|git@github\.com:)([^/]+/[^/]+?)(?:\.git)?/?', origin)
    if not found or found[1].split('/')[0] not in ('mstan', 'RetroPortingToolKit'):
        raise ValueError(f'{directory.name}: release source must use its owned GitHub origin')
    return found[1]


def default_lineage(directory: Path, commit: str, *, title: bool = False) -> dict:
    repo = repository(directory)
    url = 'https://github.com/' + repo + '.git'
    output = subprocess.check_output(['git', 'ls-remote', '--symref', url, 'HEAD'], text=True)
    branch, current = None, None
    for line in output.splitlines():
        if line.startswith('ref: refs/heads/') and line.endswith('\tHEAD'):
            branch = line.removeprefix('ref: refs/heads/').split('\t')[0]
        elif line.endswith('\tHEAD'):
            current = line.split('\t')[0]
    if not branch or not re.fullmatch(r'[0-9a-f]{40}', current or ''):
        raise ValueError(f'Cannot resolve default branch for {repo}')
    ancestor = subprocess.run(['git', '-C', str(directory), 'merge-base', '--is-ancestor', commit, current],
                              capture_output=True, text=True)
    if ancestor.returncode:
        raise ValueError(f'{repo}: source is not proven on current {branch}; fetch its default and recheck')
    if title:
        symbolic = subprocess.run(['git', '-C', str(directory), 'symbolic-ref', '--short', '-q', 'HEAD'],
                                 capture_output=True, text=True)
        if symbolic.returncode == 0 and symbolic.stdout.strip() != branch:
            raise ValueError(f'{repo}: check out {branch}, or its exact detached commit, before packaging')
    return {'repository': repo, 'commit': commit, 'default_branch': branch, 'default_commit': current}


def verify_submodules(directory: Path, expected: str, seen: set[Path]) -> list[dict]:
    real = directory.resolve()
    if real in seen:
        return []
    seen.add(real)
    assert_clean(directory, expected)
    result = []
    entries = git(directory, 'ls-tree', '-r', '-z', 'HEAD').split('\0')
    for entry in entries:
        if not entry.startswith('160000 '):
            continue
        header, relative = entry.split('\t', 1)
        pinned = header.split()[2]
        child = directory / relative
        if not (child / '.git').exists():
            raise ValueError(f'Missing pinned source dependency {directory.name}/{relative}; clone recursively')
        assert_clean(child, pinned)
        result.append({'path': relative, 'commit': pinned})
        for nested in verify_submodules(child, pinned, seen):
            result.append({'path': relative + '/' + nested['path'], 'commit': nested['commit']})
    return result


def verify_sources(info: dict) -> dict:
    roots = {key: Path(info[key + '_root']).resolve() for key in ('source', 'engine', 'ui')}
    source = roots['source']
    manifest = Path(info['title_manifest']).resolve()
    if manifest.parent != source:
        raise ValueError('Title manifest is outside the recorded title source root')
    public = {}
    for key, directory in roots.items():
        commit = info[key + '_commit']
        if not re.fullmatch(r'[0-9a-f]{40}', commit):
            raise ValueError('Missing configured source identity; reconfigure and rebuild')
        assert_clean(directory, commit)
        public[key] = default_lineage(directory, commit, title=key == 'source')
        if key != 'source':
            relative = 'segagenesisrecomp' if key == 'engine' else 'recomp-ui'
            pinned = git(source, 'rev-parse', 'HEAD:' + relative)
            if pinned != commit:
                raise ValueError(f'{relative} differs from the title commit\'s pin; commit the default-branch pin first')
    public['dependencies'] = verify_submodules(source, info['source_commit'], set())
    return public



_RELEASE_QUALITY = (
    b'GENESIS_BUILD_QUALITY_V1|profile=release|execution=hle'
    b'|trace=0|dev_trace=0|reverse=0|cosim=0|qa_stop=0|lle=0|optimized=1|ndebug=1|END\0'
)
_QUALITY_RECORD = re.compile(rb'GENESIS_BUILD_QUALITY_V1\|[^\0\r\n]{1,256}?\|END\0')


def verify_binary_quality(executable: Path) -> None:
    """Reject stale/quick executables even when their cache was reconfigured.

    The runner retains this constant through its ordinary build-info path. Its
    tooling and optimization fields come from the actual C compiler macros.
    """
    image = executable.read_bytes()
    records = set(_QUALITY_RECORD.findall(image))
    if records != {_RELEASE_QUALITY}:
        raise ValueError(
            f'{executable.name}: requires a compiled optimized release/HLE binary '
            'with developer tooling disabled; rebuild before packaging')


def verify_binary_stamps(executable: Path, info: dict) -> None:
    # These are the existing genesis_build_info.h/runtime_evidence.c identities,
    # refreshed before the runner builds. No second build-stamp scheme.
    image = executable.read_bytes()
    for key in ('source_commit', 'engine_commit'):
        stamp = info[key][:10].encode('ascii') + b'\0'
        if stamp not in image:
            raise ValueError(f'{executable.name}: missing clean {key} stamp; rebuild this configured source')


def read_build_info(build: Path, configuration: str = 'Release') -> dict:
    path = build / 'genesis-title-build.json'
    if not path.is_file():
        path = build / f'genesis-title-build-{configuration}.json'
    if not path.is_file():
        raise ValueError('Missing genesis-title-build.json; configure with the shared title function')
    info = json.loads(path.read_text(encoding='utf-8'))
    if info.get('format') != 1 or not info.get('programs'):
        raise ValueError('Unsupported or empty shared title build metadata')
    return info
