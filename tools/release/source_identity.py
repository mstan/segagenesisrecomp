"""Release provenance for a title and its pinned, clean source dependencies."""
from __future__ import annotations

import json
import os
from pathlib import Path
import re
import stat
import subprocess


def _git_bytes(directory: Path, *args: str) -> bytes:
    result = subprocess.run(['git', '-c', 'core.fsmonitor=false', '-C', str(directory), *args],
                            capture_output=True)
    if result.returncode:
        message = result.stderr.decode('utf-8', errors='replace').strip()
        raise ValueError(f'Git source check failed in {directory.name}: {message}')
    return result.stdout


def git(directory: Path, *args: str) -> str:
    return _git_bytes(directory, *args).decode('utf-8', errors='replace').strip()


def _raw_blob_proof(directory: Path, filename: bytes) -> dict | None:
    """Prove an unchanged file when an upstream text attribute disagrees with its blob."""
    relative = filename.decode('utf-8', errors='surrogateescape')
    parts = relative.split('/')
    if (not relative or Path(relative).drive or Path(relative).is_absolute() or
            any(part in ('', '.', '..') for part in parts) or '\\' in relative):
        return None
    path = directory
    try:
        # Reject links and Windows junctions/reparse points in every component.
        # An exact content match must not conceal a changed file type or location.
        for component in ('', *parts):
            if component:
                path = path / component
            metadata = path.lstat()
            if (stat.S_ISLNK(metadata.st_mode) or
                    getattr(metadata, 'st_file_attributes', 0) &
                    getattr(stat, 'FILE_ATTRIBUTE_REPARSE_POINT', 0x400)):
                return None
        if not stat.S_ISREG(metadata.st_mode):
            return None
    except OSError:
        return None
    entry = _git_bytes(directory, '--literal-pathspecs', 'ls-tree', '-z', 'HEAD', '--', relative)
    if not entry.endswith(b'\0') or entry.count(b'\0') != 1:
        return None
    header, found = entry[:-1].split(b'\t', 1)
    mode, kind, blob = header.split()
    if found != filename or mode not in (b'100644', b'100755') or kind != b'blob':
        return None
    # Windows has no Git executable-bit representation in the working file's
    # mode; the separate index check still requires the committed Git mode.
    if os.name != 'nt' and bool(metadata.st_mode & stat.S_IXUSR) != (mode == b'100755'):
        return None
    actual = _git_bytes(directory, 'hash-object', '--no-filters', '--', relative).strip()
    if actual != blob:
        return None
    return {'path': relative, 'blob': blob.decode('ascii')}


def assert_clean(directory: Path, expected: str) -> list[dict]:
    if git(directory, 'rev-parse', 'HEAD') != expected:
        raise ValueError(f'Stale build identity: {directory.name}; reconfigure and rebuild')
    indexed = _git_bytes(directory, 'diff', '--cached', '--raw', '-z',
                         '--ignore-submodules=none', 'HEAD', '--')
    if indexed:
        raise ValueError(f'Uncommitted release index in {directory.name}: {indexed!r}')
    changed = _git_bytes(directory, 'status', '--porcelain=v1', '-z',
                         '--untracked-files=normal', '--ignore-submodules=all')
    proofs = []
    for entry in changed.split(b'\0'):
        if not entry:
            continue
        # Only a tracked, unstaged, ordinary content modification can be an
        # attribute mismatch. Renames, deletes, new files and index changes fail.
        proof = _raw_blob_proof(directory, entry[3:]) if entry[:3] == b' M ' else None
        if proof is None:
            raise ValueError(f'Uncommitted release inputs in {directory.name}: {changed!r}')
        proofs.append(proof)
    return proofs


def repository(directory: Path) -> str:
    origin = git(directory, 'remote', 'get-url', 'origin')
    found = re.fullmatch(r'(?:https://github\.com/|git@github\.com:)([^/]+/[^/]+?)(?:\.git)?/?', origin)
    if not found or found[1].split('/')[0] not in ('mstan', 'RetroPortingToolKit'):
        raise ValueError(f'{directory.name}: release source must use its owned GitHub origin')
    return found[1]


def remote_default(url: str) -> tuple[str | None, str | None]:
    """(default branch, its current commit) of a remote repository."""
    output = subprocess.check_output(['git', 'ls-remote', '--symref', url, 'HEAD'], text=True)
    branch, current = None, None
    for line in output.splitlines():
        if line.startswith('ref: refs/heads/') and line.endswith('\tHEAD'):
            branch = line.removeprefix('ref: refs/heads/').split('\t')[0]
        elif line.endswith('\tHEAD'):
            current = line.split('\t')[0]
    return branch, current


def default_lineage(directory: Path, commit: str, *, title: bool = False, unmerged=None) -> dict:
    """Prove a commit is on its repository's current default branch.

    A packaging run passes no `unmerged` and is refused here. Only the package
    check-only report passes a recorder, which lists the commit as waiting for
    its merge and continues; that mode never writes a package.
    """
    repo = repository(directory)
    url = 'https://github.com/' + repo + '.git'
    branch, current = remote_default(url)
    if not branch or not re.fullmatch(r'[0-9a-f]{40}', current or ''):
        raise ValueError(f'Cannot resolve default branch for {repo}')
    ancestor = subprocess.run(['git', '-C', str(directory), 'merge-base', '--is-ancestor', commit, current],
                              capture_output=True, text=True)
    if ancestor.returncode:
        if unmerged is None:
            raise ValueError(f'{repo}: source is not proven on current {branch}; fetch its default and recheck')
        unmerged({'repository': repo, 'commit': commit, 'default_branch': branch, 'default_commit': current,
                  'checkout': str(directory), 'reason': f'not yet in {branch}'})
    if title:
        symbolic = subprocess.run(['git', '-C', str(directory), 'symbolic-ref', '--short', '-q', 'HEAD'],
                                 capture_output=True, text=True)
        if symbolic.returncode == 0 and symbolic.stdout.strip() != branch:
            if unmerged is None:
                raise ValueError(f'{repo}: check out {branch}, or its exact detached commit, before packaging')
            unmerged({'repository': repo, 'commit': commit, 'default_branch': branch, 'default_commit': current,
                      'checkout': str(directory),
                      'reason': f'checked out on branch {symbolic.stdout.strip()}; package from {branch} '
                                'or its exact detached commit'})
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
        proofs = assert_clean(child, pinned)
        record = {'path': relative, 'commit': pinned}
        if proofs:
            record['raw_blob_proofs'] = proofs
        result.append(record)
        for nested in verify_submodules(child, pinned, seen):
            result.append({**nested, 'path': relative + '/' + nested['path']})
    return result


def gitlink_chain(source: Path, destination: Path) -> list[dict]:
    """Resolve every committed gitlink between recorded checkout roots."""
    source, destination = source.resolve(), destination.resolve()
    chain = []
    while source != destination:
        if not destination.is_relative_to(source):
            raise ValueError('Recorded dependency is outside the title source')
        matches = []
        for entry in git(source, 'ls-tree', '-r', '-z', 'HEAD').split('\0'):
            if not entry.startswith('160000 '):
                continue
            header, relative = entry.split('\t', 1)
            child = source / relative
            if child.resolve() != child.absolute():
                raise ValueError('Source dependency traverses a link: ' + relative)
            if destination == child or destination.is_relative_to(child):
                matches.append((child, relative, header.split()[2]))
        if len(matches) != 1:
            raise ValueError('Recorded source root is not reached through a committed gitlink: ' + str(destination))
        child, relative, commit = matches[0]
        chain.append({'root': child, 'path': relative, 'commit': commit})
        source = child
    return chain


def verify_sources(info: dict, *, unmerged=None) -> dict:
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
        proofs = assert_clean(directory, commit)
        public[key] = default_lineage(directory, commit, title=key == 'source', unmerged=unmerged)
        if proofs:
            public[key]['raw_blob_proofs'] = proofs
        if key != 'source':
            chain = gitlink_chain(source, directory)
            if not chain or chain[-1]['commit'] != commit:
                raise ValueError(f'{key} differs from the title commit\'s pin')
            public[key]['gitlink_chain'] = []
            for link in chain:
                assert_clean(link['root'], link['commit'])
                identity = default_lineage(link['root'], link['commit'], unmerged=unmerged)
                public[key]['gitlink_chain'].append({**identity, 'path': link['root'].relative_to(source).as_posix()})
    if info.get('companion_root'):
        companion = Path(info['companion_root']).resolve()
        chain = gitlink_chain(source, companion)
        if not chain or chain[-1]['commit'] != info['companion_commit']:
            raise ValueError('Companion engine differs from the recorded source pin')
        assert_clean(companion, info['companion_commit'])
        public['companion'] = default_lineage(companion, info['companion_commit'], unmerged=unmerged)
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
    # Preserve the existing plain-runner contract when packaging an older pin.
    # Companions declare their extra identities and require all four stamps.
    image = executable.read_bytes()
    keys = ['source_commit', 'engine_commit']
    if info.get('companion_root'):
        keys += ['ui_commit', 'companion_commit']
    for key in keys:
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
