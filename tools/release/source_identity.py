"""Release provenance for a title and its pinned, clean source dependencies."""
from __future__ import annotations

import configparser
import io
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


def default_lineage(directory: Path, commit: str, *, title: bool = False, unmerged=None, purpose='release') -> dict:
    """Prove a commit is on its repository's current default branch.

    Production packaging refuses unmerged inputs. Check-only may record them;
    explicit nonpublishable review records ancestry without requiring a merge.
    """
    if purpose not in ('release', 'review'):
        raise ValueError('Unknown package purpose')
    repo = repository(directory)
    url = 'https://github.com/' + repo + '.git'
    branch, current = remote_default(url)
    if not branch or not re.fullmatch(r'[0-9a-f]{40}', current or ''):
        raise ValueError(f'Cannot resolve default branch for {repo}')
    ancestor = subprocess.run(['git', '-C', str(directory), 'merge-base', '--is-ancestor', commit, current],
                              capture_output=True, text=True)
    if ancestor.returncode:
        if unmerged is None and purpose != 'review':
            raise ValueError(f'{repo}: source is not proven on current {branch}; fetch its default and recheck')
        if unmerged is not None and purpose != 'review':
            unmerged({'repository': repo, 'commit': commit, 'default_branch': branch, 'default_commit': current,
                      'checkout': str(directory), 'reason': f'not yet in {branch}'})
    if title:
        symbolic = subprocess.run(['git', '-C', str(directory), 'symbolic-ref', '--short', '-q', 'HEAD'],
                                 capture_output=True, text=True)
        if symbolic.returncode == 0 and symbolic.stdout.strip() != branch:
            if unmerged is None and purpose != 'review':
                raise ValueError(f'{repo}: check out {branch}, or its exact detached commit, before packaging')
            if unmerged is not None and purpose != 'review':
                unmerged({'repository': repo, 'commit': commit, 'default_branch': branch, 'default_commit': current,
                          'checkout': str(directory),
                          'reason': f'checked out on branch {symbolic.stdout.strip()}; package from {branch} '
                                    'or its exact detached commit'})
    return {'repository': repo, 'commit': commit, 'default_branch': branch, 'default_commit': current,
            'on_default_history': ancestor.returncode == 0}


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



# The only non-packaging engine change admitted without recompiling is this
# reviewed selected-program filter. Full Git blob pairs, never path-only trust.
_REVIEW_BUILD_ONLY_BLOBS = {
    'cmake/GenesisTitle.cmake': ('71595983ab7a8d2740685a2a7ba589859cd04837',
                               '21364666b3fda8c3eaa428dad0acb4f0b3bf2a66'),
    'tools/build_title.py': ('c841c4b775c5d5e7fa2e461303fb3f9260f640a1',
                             '8727a7068ea7262d1a4e34cc693f7562d7fd20e5'),
}
_REVIEW_PACKAGING_ONLY = frozenset(('tools/package_title.py',
    'tools/release/source_identity.py', 'cmake/GenesisRequireRelease.cmake'))


def _review_changes(directory: Path, built: str, current: str, *, engine=False,
                    pins=None) -> list[dict]:
    if not re.fullmatch(r'[0-9a-f]{40}', built):
        raise ValueError('Missing exact compiled source identity')
    # A historical compiled commit must exist in this exact owned repository.
    if git(directory, 'rev-parse', built + '^{commit}') != built:
        raise ValueError('Missing compiled source commit')
    raw = _git_bytes(directory, 'diff', '--raw', '-z', '--no-abbrev', '--no-renames',
                     '--no-ext-diff', '--no-textconv', built, current, '--').split(b'\0')
    if raw.pop() != b'' or len(raw) % 2:
        raise ValueError('Invalid historical source diff')
    changes = []
    for header, name in zip(raw[::2], raw[1::2]):
        fields = header[1:].split() if header.startswith(b':') else []
        path = name.decode('utf-8')
        if len(fields) != 5 or fields[4] != b'M' or fields[0] != fields[1]:
            raise ValueError('Historical review build changed file type or added/deleted input: ' + path)
        old, new = fields[2].decode('ascii'), fields[3].decode('ascii')
        if fields[0] == b'160000' and (pins or {}).get(path) == (old, new):
            reason = 'dependency independently proven below'
        elif engine and fields[0] in (b'100644', b'100755') and path in _REVIEW_PACKAGING_ONLY:
            reason = 'packaging-only source; not a compiled runtime input'
        elif engine and _REVIEW_BUILD_ONLY_BLOBS.get(path) == (old, new):
            reason = 'exact reviewed selected-program build filter; selected runtime unchanged'
        else:
            raise ValueError('Historical review build has changed runtime input: ' + path)
        changes.append({'path': path, 'built_blob': old, 'packaging_blob': new, 'proof': reason})
    return changes


def _review_pin(source: Path, revision: str, dependency: Path) -> tuple[str, str]:
    data = git(source, 'show', revision + ':.gitmodules')
    modules = configparser.ConfigParser(interpolation=None)
    modules.read_file(io.StringIO(data))
    expected = repository(dependency)
    found = []
    for section in modules.sections():
        url = modules.get(section, 'url', fallback='')
        match = re.fullmatch(r'(?:https://github\.com/|git@github\.com:)([^/]+/[^/]+?)(?:\.git)?/?', url)
        if not match or match[1] != expected:
            continue
        path = modules.get(section, 'path', fallback='')
        if not path or Path(path).is_absolute() or '\\' in path or ':' in path or '..' in Path(path).parts:
            raise ValueError('Unsafe historical dependency path')
        entry = git(source, '--literal-pathspecs', 'ls-tree', revision, '--', path)
        header, actual = entry.split('\t', 1)
        mode, kind, commit = header.split()
        if mode != '160000' or kind != 'commit' or actual != path:
            raise ValueError('Declared dependency is not an exact gitlink')
        found.append((path, commit))
    if len(found) != 1:
        raise ValueError('Review requires one direct committed dependency for ' + expected)
    return found[0]


def verify_review_sources(info: dict) -> dict:
    """Nonpublishable review only; retain exact compiled and packaging identities.

    Production verify_sources remains unchanged. A separate shared checkout may
    satisfy a title gitlink only by the same owned origin and exact commit, not
    merely a directory name. All other recursive dependencies remain pinned.
    """
    if info.get('companion_root'):
        raise ValueError('Companion review packaging is not qualified')
    roots = {key: Path(info[key + '_root']).resolve() for key in ('source', 'engine', 'ui')}
    if Path(info['title_manifest']).resolve().parent != roots['source']:
        raise ValueError('Title manifest is outside its compiled source root')
    current = {key: git(path, 'rev-parse', 'HEAD') for key, path in roots.items()}
    public = {}
    for key, path in roots.items():
        proofs = assert_clean(path, current[key])
        built = info[key + '_commit']
        identity = default_lineage(path, built, purpose='review')
        identity['packaging_checkout'] = default_lineage(path, current[key], title=key == 'source', purpose='review')
        if proofs:
            identity['raw_blob_proofs'] = proofs
        public[key] = identity
    pins = {}
    handled = set()
    for key in ('engine', 'ui'):
        old_path, old = _review_pin(roots['source'], info['source_commit'], roots[key])
        new_path, new = _review_pin(roots['source'], current['source'], roots[key])
        if old_path != new_path or old != info[key + '_commit']:
            raise ValueError('Compiled/current dependency differs from its committed title pin: ' + key)
        pins[old_path] = (old, new)
        handled.add(old_path)
        public[key]['gitlink_chain'] = [{'path': old_path, 'compiled_commit': old,
                                         'packaging_commit': new, 'repository': repository(roots[key])}]
        # The current packaging tool may itself be newer than the title's pin.
        # Prove both committed intervals; never relabel the compiled revision.
        public[key]['historical_build_proof'] = _review_changes(roots[key], old, new, engine=key == 'engine')
        public[key]['packaging_only_followup'] = _review_changes(roots[key], new, current[key], engine=key == 'engine')
        public[key]['dependencies'] = verify_submodules(roots[key], current[key], set())
    public['source']['historical_build_proof'] = _review_changes(roots['source'],
        info['source_commit'], current['source'], pins=pins)
    dependencies = []
    for entry in git(roots['source'], 'ls-tree', '-r', '-z', info['source_commit']).split('\0'):
        if not entry.startswith('160000 '):
            continue
        header, relative = entry.split('\t', 1)
        if relative in handled:
            continue
        commit = header.split()[2]
        child = roots['source'] / relative
        assert_clean(child, commit)
        dependencies.append({'path': relative, 'commit': commit})
        for nested in verify_submodules(child, commit, set()):
            dependencies.append({**nested, 'path': relative + '/' + nested['path']})
    public['dependencies'] = dependencies
    return public


_RELEASE_QUALITY = (
    b'GENESIS_BUILD_QUALITY_V1|profile=release|execution=hle'
    b'|trace=0|dev_trace=0|reverse=0|cosim=0|qa_stop=0|lle=0|optimized=1|ndebug=1|END\0'
)
_QUALITY_RECORD = re.compile(rb'GENESIS_BUILD_QUALITY_V1\|[^\0\r\n]{1,256}?\|END\0')


def verify_binary_quality(executable: Path, *, purpose='release', profile=None) -> None:
    """Reject stale/quick executables even when their cache was reconfigured.

    The runner retains this constant through its ordinary build-info path. Its
    tooling and optimization fields come from the actual C compiler macros.
    """
    image = executable.read_bytes()
    records = set(_QUALITY_RECORD.findall(image))
    allowed = {_RELEASE_QUALITY}
    if purpose == 'review':
        review = _RELEASE_QUALITY.replace(b'profile=release', b'profile=review').replace(b'|END', b'|review=1|END')
        if profile == 'review':
            allowed = {review}
        elif profile == 'release':
            allowed = {_RELEASE_QUALITY}
        elif profile is None:
            allowed.add(review)
        else:
            raise ValueError('Unknown compiled review profile')
    elif purpose != 'release':
        raise ValueError('Unknown package purpose')
    if len(records) != 1 or not records <= allowed:
        raise ValueError(
            f'{executable.name}: requires the purpose-qualified optimized HLE binary '
            'with diagnostic tooling disabled; cache settings cannot qualify a stale binary')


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
