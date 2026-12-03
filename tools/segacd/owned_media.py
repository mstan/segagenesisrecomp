"""Shared, bounded reads and private ZIP staging for owned CD media.

Uses the same CUE timeline and SGCD integrity checks as the native Sega CD
runner. Reads do not create an intermediate disc copy. Pregaps are excluded
from program-area reads; explicit postgaps retain their normalized sectors.
"""
from contextlib import contextmanager
from dataclasses import dataclass
from pathlib import Path, PurePosixPath
import os
import re
import stat
import struct
import tempfile
import zipfile

try:
    from .disc_image import RAW, encode_zero_mode1_sector, read_cue
    from .sgcd_owned_extract import ISO9660, SGCD
except ImportError:
    from disc_image import RAW, encode_zero_mode1_sector, read_cue
    from sgcd_owned_extract import ISO9660, SGCD

MAX_READ = 16 * 1024 * 1024
USER = 2048
MAX_DISC_READ = 128 * 1024 * 1024
MAX_ARCHIVE = 1024 * 1024 * 1024
MAX_EXPANDED = 1536 * 1024 * 1024
MAX_ENTRIES = 512
MEDIA = {'.cue', '.bin', '.iso', '.img', '.sgcd', '.wav'}
FILE = re.compile(r'^(\s*FILE\s+)"([^"]+)"(\s+\S+\s*)$', re.I)


class OwnedMedia:
    def __init__(self, path):
        self.path = Path(path).resolve(strict=True)
        self.image = None
        self.sources = None
        self.data_image = None
        if self.path.suffix.lower() == '.sgcd':
            self.image = SGCD(self.path)
            self.tracks = self.image.tracks
            self.input_paths = {self.path}
        elif self.path.suffix.lower() == '.cue':
            self.sources = read_cue(self.path, allow_user_data=True)
            self.tracks = [dict(number=t.number, data=t.data,
                                index00=t.index00, start=t.start, end=t.end)
                           for t in self.sources]
            self.input_paths = {self.path} | {t.path for t in self.sources}
            for row, source in zip(self.tracks, self.sources):
                if source.sector_size != RAW:
                    row['sector_size'] = source.sector_size
        elif self.path.suffix.lower() in ('.iso', '.bin', '.img'):
            size = self.path.stat().st_size
            with self.path.open('rb') as stream:
                header = stream.read(16)
            raw = header[:12] == b'\0' + b'\xff' * 10 + b'\0' and header[15:16] == b'\1'
            sector_size = RAW if raw else USER
            if size % sector_size or not 17 <= size // sector_size <= 450000:
                raise ValueError('truncated or oversized MODE1 data image')
            self.data_image = self.path
            self.tracks = [dict(number=1, data=True, index00=0, start=0,
                                end=size // sector_size, sector_size=sector_size)]
            self.input_paths = {self.path}
        else:
            raise ValueError('select a CUE/BIN disc, MODE1 ISO/BIN/IMG or verified .sgcd image')

    def read_user_sectors(self, lba, count=1, track=None):
        """Bounded MODE1 payload reads; 2048-byte ISOs have no fabricated parity."""
        if track is None:
            track = next((t for t in self.tracks if t['data'] and t['start'] <= lba <= t['end']), None)
        if (track is None or not any(track is t for t in self.tracks) or not track['data']
                or not isinstance(lba, int) or not isinstance(count, int) or count < 0
                or count > MAX_READ // RAW or not track['start'] <= lba <= track['end']
                or count > track['end'] - lba):
            raise ValueError('user-sector range outside selected data track or allocation limit')
        if track.get('sector_size', RAW) == USER:
            relative = lba - track['start']
            source = self.sources[track['number'] - 1] if self.sources else None
            stored_count = source.stored_end - source.indexes[1] if source else track['end']
            stored = max(0, min(count, stored_count - relative))
            path = source.path if source else self.data_image
            with path.open('rb') as stream:
                stream.seek(((source.indexes[1] if source else 0) + relative) * USER)
                data = stream.read(stored * USER)
            if len(data) != stored * USER:
                raise ValueError('data image changed/truncated while reading')
            return data + bytes((count - stored) * USER)
        raw = self.read_raw_sectors(lba, count, track)
        result = bytearray()
        for offset in range(0, len(raw), RAW):
            sector = raw[offset:offset + RAW]
            if sector[:12] != b'\0' + b'\xff' * 10 + b'\0' or sector[15] != 1:
                raise ValueError('invalid MODE1/2352 data sector')
            result.extend(sector[16:16 + USER])
        return bytes(result)

    def read_raw_sectors(self, lba, count=1, track=None):
        if (not isinstance(lba, int) or not isinstance(count, int) or count < 0
                or count > MAX_READ // RAW):
            raise ValueError('invalid sector range or allocation limit')
        if track is None:
            track = next((t for t in self.tracks if t['start'] <= lba < t['end']), None)
        if (track is None or not any(track is t for t in self.tracks)
                or not track['start'] <= lba <= track['end']
                or count > track['end'] - lba):
            raise ValueError('sector range outside selected track program area')
        if not count:
            return b''
        if track.get('sector_size', RAW) == USER:
            raise ValueError('2048-byte ISO data has no raw sector/parity representation')
        if self.data_image:
            with self.data_image.open('rb') as stream:
                stream.seek(lba * RAW)
                blob = stream.read(count * RAW)
        elif self.image:
            offset = self.image.payload_offset + (lba - self.image.first_lba) * RAW
            with self.path.open('rb') as stream:
                stream.seek(offset)
                blob = stream.read(count * RAW)
        else:
            source = self.sources[track['number'] - 1]
            stored_count = source.stored_end - source.indexes[1]
            relative = lba - source.start
            stored = max(0, min(count, stored_count - relative))
            blob = b''
            if stored:
                with source.path.open('rb') as stream:
                    stream.seek((source.indexes[1] + relative) * RAW)
                    blob = stream.read(stored * RAW)
                if len(blob) != stored * RAW:
                    raise ValueError('source changed or truncated while reading track')
            gap_count = count - stored
            if gap_count:
                blob += (b''.join(encode_zero_mode1_sector(n)
                                  for n in range(lba + stored, lba + count))
                         if source.data else bytes(gap_count * RAW))
        if len(blob) != count * RAW:
            raise ValueError('source changed or truncated while reading track')
        return blob

    def read_raw_sector(self, lba, track=None):
        return self.read_raw_sectors(lba, 1, track)


@dataclass(frozen=True)
class Track:
    number: int
    kind: str
    path: Path
    start: int
    end: int
    pregap: int = 0

    @property
    def size(self):
        return self.end - self.start


class Disc:
    """ISO files and program/audio reads over the shared media parsers."""

    def __init__(self, source):
        self.cue = Path(source)
        self.media = OwnedMedia(source)
        rows = self.media.tracks
        if not rows[0]['data'] or any(t['data'] for t in rows[1:]):
            raise ValueError('expected one MODE1/2352 data track followed by AUDIO tracks')
        self.iso = ISO9660(self.media)
        self.input_paths = self.media.input_paths
        self.track_info = [Track(t['number'], f'MODE1/{t.get("sector_size", RAW)}' if t['data'] else 'AUDIO',
                                 self.media.sources[t['number'] - 1].path if self.media.sources else self.media.path,
                                 t['start'] * t.get('sector_size', RAW),
                                 t['end'] * t.get('sector_size', RAW),
                                 (t['start'] - t['index00']) * t.get('sector_size', RAW)) for t in rows]
        self.tracks = [(t.number, t.kind, t.path, t.start) for t in self.track_info]
        self._sectors = self.iso.volume_sectors
        self.volume_id = self.iso.volume_id
        self.files = self.iso.files

    def sector(self, lba, count=1):
        if (not isinstance(lba, int) or not isinstance(count, int) or lba < 0 or count < 0
                or lba > self._sectors or count > self._sectors - lba or count > MAX_DISC_READ // USER):
            raise ValueError('sector read outside data track/volume or allocation limit')
        return self.iso.read_sectors(lba, count)

    def read(self, name):
        return self.iso.read_file(name)

    def system_area(self):
        return self.sector(0, 16)

    def audio(self, number):
        track = next((t for t in self.media.tracks if t['number'] == number and not t['data']), None)
        if track is None:
            raise KeyError(number)
        count = track['end'] - track['start']
        if count * RAW > MAX_DISC_READ:
            raise ValueError('audio track exceeds allocation limit')
        return b''.join(self.media.read_raw_sectors(n, min(256, track['end'] - n), track)
                        for n in range(track['start'], track['end'], 256))


def member_path(name):
    name = name.replace('\\', '/')
    path = PurePosixPath(name)
    if (not name or name.startswith('/') or any(ord(c) < 32 for c in name)
            or any(p in ('', '.', '..') or any(c in p for c in '<>:"|?*')
                   or p.rstrip(' .') != p or p.split('.')[0].upper() in
                   {'CON', 'PRN', 'AUX', 'NUL', *(f'COM{i}' for i in range(1, 10)),
                    *(f'LPT{i}' for i in range(1, 10))} for p in name.rstrip('/').split('/'))):
        raise ValueError('CD ZIP contains an unsafe or nonportable member path')
    return path


def cue_files(path):
    if path.stat().st_size > 256 * 1024:
        raise ValueError('CUE sheet exceeds the metadata limit')
    lines = path.read_text(encoding='utf-8-sig').splitlines()
    return lines, [(i, FILE.fullmatch(line)) for i, line in enumerate(lines)
                   if line.lstrip().upper().startswith('FILE ')]


def matching_cue(path):
    matches = []
    cues = [p for p in path.parent.glob('*.[cC][uU][eE]') if p.is_file()]
    if len(cues) > 32:
        raise ValueError('Too many adjacent CUE sheets; select the disc CUE directly')
    for cue in cues:
        _, files = cue_files(cue)
        if any(m and (cue.parent / m[2].replace('\\', '/')).resolve() == path.resolve() for _, m in files):
            matches.append(cue)
    if len(matches) > 1:
        raise ValueError('Multiple CUE sheets reference this image; select its CUE directly')
    return matches[0] if matches else path


def data_image(path):
    with path.open('rb') as stream:
        header = stream.read(16)
        if header[:12] == b'\0' + b'\xff' * 10 + b'\0' and header[15:16] == b'\1':
            return True
        stream.seek(16 * USER + 1)
        return stream.read(5) == b'CD001'


def extract_disc(archive_path, root):
    size = archive_path.stat().st_size
    if size > MAX_ARCHIVE:
        raise ValueError('CD ZIP exceeds the archive-size limit')
    # Bound central-directory parsing before ZipFile allocates its member list.
    # A supported disc fits below 2 GiB, so ZIP64/multipart containers are not
    # necessary. Ordinary ZIP entries may still use ZIP64 local headers.
    with archive_path.open('rb') as stream:
        stream.seek(max(0, size - 65557))
        tail = stream.read(65557)
    offset = tail.rfind(b'PK\5\6')
    if offset < 0 or len(tail) - offset < 22:
        raise ValueError('CD ZIP has no valid end-of-directory record')
    _, disk, directory_disk, local_count, count, directory_size, directory_offset, comment = struct.unpack_from('<4s4H2IH', tail, offset)
    if (disk or directory_disk or local_count != count or count > MAX_ENTRIES
            or directory_size > 8 * 1024 * 1024 or directory_offset + directory_size > size
            or len(tail) - offset != 22 + comment):
        raise ValueError('CD ZIP is multipart, ZIP64 or exceeds its directory limits')
    with zipfile.ZipFile(archive_path) as archive:
        entries = archive.infolist()
        if archive_path.stat().st_size > MAX_ARCHIVE or len(entries) > MAX_ENTRIES:
            raise ValueError('CD ZIP exceeds the archive size/member limit')
        names, selected, expanded = {}, [], 0
        for entry in entries:
            relative = member_path(entry.filename)
            key = str(relative).casefold()
            mode = entry.external_attr >> 16
            if (key in names or entry.flag_bits & 1 or stat.S_ISLNK(mode)
                    or stat.S_IFMT(mode) not in (0, stat.S_IFREG, stat.S_IFDIR)):
                raise ValueError('CD ZIP has duplicate, encrypted or non-regular members')
            names[key] = relative
            if entry.is_dir():
                continue
            expanded += entry.file_size
            if entry.file_size < 0 or expanded > MAX_EXPANDED:
                raise ValueError('CD ZIP exceeds the expanded-size limit')
            if relative.suffix.lower() in MEDIA:
                selected.append((entry, relative))
        paths = {}
        for entry, relative in selected:
            target = root / relative
            target.parent.mkdir(parents=True, exist_ok=True)
            remaining = entry.file_size
            with archive.open(entry) as source, target.open('xb') as output:
                while remaining:
                    chunk = source.read(min(1024 * 1024, remaining))
                    if not chunk:
                        raise ValueError('Truncated CD ZIP member')
                    output.write(chunk)
                    remaining -= len(chunk)
                if source.read(1):
                    raise ValueError('CD ZIP member exceeds its declared size')
            paths[str(relative).casefold()] = target
    cues = [p for p in paths.values() if p.suffix.lower() == '.cue']
    if len(cues) > 1:
        raise ValueError('CD ZIP contains multiple CUE sheets; use a single-disc archive')
    if cues:
        cue = cues[0]
        lines, files = cue_files(cue)
        for i, match in files:
            if not match:
                raise ValueError('Unsupported CUE FILE declaration')
            referenced = match[2].replace('\\', '/')
            if referenced.startswith('/') or ':' in referenced:
                raise ValueError('Archive CUE references media outside the archive')
            target = (cue.parent / referenced).resolve()
            if not target.is_relative_to(root):
                raise ValueError('Archive CUE references media outside the archive')
            key = target.relative_to(root).as_posix().casefold()
            if key not in paths:
                raise ValueError('CD ZIP is missing a CUE-referenced track: ' + referenced)
            relative = os.path.relpath(paths[key], cue.parent).replace('\\', '/')
            lines[i] = f'{match[1]}"{relative}"{match[3]}'
        # Normalize only this private copy, so the same archive works on
        # Windows and Linux without changing the player's input image.
        cue.write_text('\n'.join(lines) + '\n', encoding='utf-8')
        return cue
    for suffixes in ({'.sgcd'}, {'.iso'}, {'.bin', '.img'}):
        candidates = [p for p in paths.values() if p.suffix.lower() in suffixes
                      and (p.suffix.lower() == '.sgcd' or data_image(p))]
        if len(candidates) > 1:
            raise ValueError('CD ZIP contains multiple data images; use a single-disc archive')
        if candidates:
            return candidates[0]
    raise ValueError('CD ZIP contains no supported CUE, SGCD, ISO or MODE1 data image')


@contextmanager
def open_disc(path, scratch=None):
    """Yield a disc; ZIP inputs require an explicit private scratch directory."""
    original = Path(path).resolve(strict=True)
    if original.suffix.lower() == '.zip':
        if scratch is None:
            raise ValueError('CD ZIP input requires an explicit scratch directory')
        with tempfile.TemporaryDirectory(prefix='.media-', dir=scratch) as temporary:
            root = Path(temporary).resolve()
            image = extract_disc(original, root)
            disc = Disc(image)
            if not all(p.is_relative_to(root) for p in disc.input_paths):
                raise ValueError('Archive CUE references media outside private staging')
            disc.source_path = original
            disc.input_paths.add(original)
            yield disc
    else:
        image = matching_cue(original) if original.suffix.lower() in ('.iso', '.bin', '.img') else original
        disc = Disc(image)
        disc.source_path = original
        disc.input_paths.add(original)
        yield disc
