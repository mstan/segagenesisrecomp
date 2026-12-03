"""Fetch immutable, declared mod resources into the build tree and stage them.

The manifest contains identities and a recipe, never a translated game image.
Players receive the prepared resources and need no downloader or archive tool.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import shutil
import stat
import subprocess
import tempfile
import urllib.parse
import urllib.request
import zipfile

from title_resources import digest, is_link, safe_name


def sha256(value: str) -> str:
    if len(value) != 64 or any(c not in '0123456789abcdef' for c in value):
        raise ValueError('External resources require lowercase SHA256 identities')
    return value


def seven_zip() -> str:
    for name in ('7zz', '7z', '7za'):
        found = shutil.which(name)
        if found:
            return found
    if os.name == 'nt':
        path = Path(os.environ.get('ProgramFiles', 'C:/Program Files')) / '7-Zip/7z.exe'
        if path.is_file():
            return str(path)
    raise ValueError('This title resource requires 7-Zip on the build host')


def member_name(value: str) -> str:
    result = safe_name(value)
    if any(c in result for c in '*?\r\n\x00'):
        raise ValueError('Archive members must have explicit, single-file names')
    return result


def archive_members(path: Path, kind: str) -> tuple[set[str], str | None]:
    if kind == 'zip':
        with zipfile.ZipFile(path) as archive:
            entries = archive.infolist()
            names = set()
            for entry in entries:
                if stat.S_ISLNK(entry.external_attr >> 16):
                    raise ValueError('External resource archive contains a symbolic link')
                name = member_name(entry.filename.rstrip('/'))
                if not entry.is_dir():
                    if name in names:
                        raise ValueError('External resource archive repeats a member')
                    names.add(name)
            return names, None
    if kind != '7z':
        raise ValueError('External resource archive must be zip or 7z')
    tool = seven_zip()
    listing = subprocess.check_output([tool, 'l', '-slt', '-sccUTF-8', str(path)]).decode('utf-8')
    if '\n----------\n' not in listing.replace('\r\n', '\n'):
        raise ValueError('Cannot read external resource archive directory')
    listing = listing.replace('\r\n', '\n').split('\n----------\n', 1)[1]
    names = set()
    for block in listing.strip().split('\n\n'):
        fields = dict(line.split(' = ', 1) for line in block.splitlines() if ' = ' in line)
        if 'Path' not in fields:
            continue
        name = member_name(fields['Path'].replace('\\', '/').rstrip('/'))
        if any(key in fields for key in ('Symbolic Link', 'Hard Link')):
            raise ValueError('External resource archive contains a link')
        if fields.get('Encrypted') == '+':
            raise ValueError('External resource archive is encrypted')
        if fields.get('Folder') == '+' or fields.get('Attributes', '').startswith('D'):
            continue
        if name in names:
            raise ValueError('External resource archive repeats a member')
        names.add(name)
    if not names:
        raise ValueError('External resource archive contains no files')
    return names, tool


def prepare(title_path: Path, build: Path, programs: list[str], platform: str,
            stage: Path | None = None) -> tuple[list[tuple[Path, str]], list[dict]]:
    title = json.loads(title_path.read_text(encoding='utf-8'))
    if not programs or not set(programs).issubset({p['target'] for p in title['programs']}):
        raise ValueError('Unknown title program selection')
    specs = list(title.get('distribution', {}).get('external_resources', []))
    for program in title['programs']:
        if program['target'] in programs:
            specs += program.get('external_resources', [])
    payload: list[tuple[Path, str]] = []
    identities = []
    cache = build.resolve() / 'title-resources'
    for spec in specs:
        if spec.get('platform', 'all') not in ('all', platform):
            continue
        if spec.get('programs') and not set(spec['programs']).intersection(programs):
            continue
        url = spec['url']
        if urllib.parse.urlsplit(url).scheme != 'https':
            raise ValueError('External resources require an HTTPS source')
        expected = sha256(spec['sha256'])
        length = spec['bytes']
        if type(length) is not int or length <= 0:
            raise ValueError('External resources require an exact positive archive size')
        kind = spec['format']
        if kind not in ('zip', '7z'):
            raise ValueError('External resource archive must be zip or 7z')
        archive = cache / expected / ('upstream.' + kind)
        archive.parent.mkdir(parents=True, exist_ok=True)
        if is_link(archive.parent):
            raise ValueError('External resource cache is a link')
        if not archive.exists():
            handle, temporary = tempfile.mkstemp(prefix='download-', dir=archive.parent)
            pending = Path(temporary)
            try:
                with os.fdopen(handle, 'wb') as output:
                    request = urllib.request.Request(url, headers={'User-Agent': 'GenesisTitleResources/1'})
                    with urllib.request.urlopen(request) as response:
                        if urllib.parse.urlsplit(response.url).scheme != 'https':
                            raise ValueError('External resource redirected outside HTTPS')
                        received = 0
                        while chunk := response.read(65536):
                            received += len(chunk)
                            if received > length:
                                raise ValueError('External resource exceeds its declared size')
                            output.write(chunk)
                if pending.stat().st_size != length or digest(pending) != expected:
                    raise ValueError('External resource archive identity does not match its recipe')
                os.replace(pending, archive)
            finally:
                pending.unlink(missing_ok=True)
        if is_link(archive) or archive.stat().st_size != length or digest(archive) != expected:
            raise ValueError('Cached external resource archive does not match its recipe')
        names, tool = archive_members(archive, kind)
        identity = {'url': url, 'sha256': expected, 'bytes': length, 'members': []}
        # Preserve the author's complete, unmodified distribution, including
        # notices not otherwise needed by the runtime.
        payload.append((archive, safe_name(spec['archive_destination'])))
        for member in spec['members']:
            name = member_name(member['source'])
            if name not in names:
                raise ValueError('A declared external resource member is absent: ' + name)
            member_hash = sha256(member['sha256'])
            destination = safe_name(member['destination'])
            source = archive.parent / 'members' / name
            if source.exists() and (is_link(source) or digest(source) != member_hash):
                raise ValueError('Cached external resource member does not match its recipe')
            if not source.exists():
                if kind == 'zip':
                    with zipfile.ZipFile(archive) as bundle:
                        data = bundle.read(name)
                else:
                    data = subprocess.check_output([tool, 'x', '-so', str(archive), name])
                if hashlib.sha256(data).hexdigest() != member_hash:
                    raise ValueError('External resource member identity does not match its recipe')
                source.parent.mkdir(parents=True, exist_ok=True)
                source.write_bytes(data)
            payload.append((source, destination))
            identity['members'].append({'source': name, 'destination': destination, 'sha256': member_hash})
        identities.append(identity)
    if stage is not None:
        stage = stage.resolve()
        for source, destination in payload:
            output = stage / destination
            if not output.resolve().is_relative_to(stage):
                raise ValueError('Staged external resource escapes the output directory')
            output.parent.mkdir(parents=True, exist_ok=True)
            if not output.exists() or digest(output) != digest(source):
                shutil.copyfile(source, output)
    return payload, identities


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--title', type=Path, required=True)
    parser.add_argument('--build-dir', type=Path, required=True)
    parser.add_argument('--stage', type=Path, required=True)
    parser.add_argument('--program', action='append', required=True)
    parser.add_argument('--platform', choices=('windows', 'linux', 'android', 'macos'), required=True)
    args = parser.parse_args()
    prepare(args.title, args.build_dir, args.program, args.platform, args.stage)


if __name__ == '__main__':
    main()
