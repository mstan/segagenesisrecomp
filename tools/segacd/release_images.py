"""Sega CD inputs for the common release classifier.

The native index limits memory to payload window hashes. It visits every byte
window of both complete originals in all three byte orders. Exact comparisons,
instruction exemptions and software-constant proofs stay in the common checker.
"""
from array import array
from bisect import bisect_right
import hashlib
import json
from pathlib import Path
import shutil
import struct
import subprocess

from check_embedded_data import (BYTE_ORDERS, ReleaseImageCheck, SoftwareConstants, WINDOW,
                                 classify, path_hits, trivial, view_positions, wanted_windows)
from title_resources import digest
try:
    from .sgcd_owned_extract import ENTRY, HEADER, MAGIC, SGCD
except ImportError:
    from sgcd_owned_extract import ENTRY, HEADER, MAGIC, SGCD

HEADER_FIELDS = ('magic', 'version', 'table_end', 'sector_bytes', 'track_count', 'first_lba', 'leadout',
                 'payload_offset', 'payload_bytes', 'payload_sha256', 'reserved')


def swap(data, group):
    if group == 1:
        return data
    n = len(data) - len(data) % group
    words = array('H' if group == 2 else 'I')
    words.frombytes(data[:n])
    words.byteswap()
    return words.tobytes() + data[n:][::-1]


def identity_record(image):
    """The SGCD container header and track table: the converter writes them and the
    runtime validates them and compares payload_sha256 against the title's qualified
    disc. Field extents come from the container's own struct layout. None for a raw input."""
    with Path(image).open('rb') as stream:
        if stream.read(len(MAGIC)) != MAGIC:
            return None
    disc = SGCD(image)
    fields, at = [], 0
    for name, code in zip(HEADER_FIELDS, ('8s', 'I', 'I', 'I', 'I', 'i', 'i', 'Q', 'Q', '32s', '16s')):
        size = struct.calcsize('<' + code)
        fields.append((name, at, at + size))
        at += size
    if at != HEADER.size:
        raise ValueError('SGCD header layout changed; update the release identity record')
    fields += [(f'track {n} entry', at + (n - 1) * ENTRY.size, at + n * ENTRY.size)
               for n in range(1, (disc.payload_offset - at) // ENTRY.size + 1)]
    return {'end': disc.payload_offset, 'fields': fields}


def merged(ranges):
    result = []
    for start, end in sorted(ranges):
        if result and start <= result[-1][1]:
            result[-1] = result[-1][0], max(end, result[-1][1])
        else:
            result.append((start, end))
    return result


class SegaCDReleaseImageCheck:
    def __init__(self, images, paths, compiler, build, payloads, work=None, copies=None):
        # copies: optional directory; the originals are copied there once, verified
        # against their recorded identity, and every byte read below uses the copy.
        self.paths = list(paths)
        self.originals, self.parts = [], {1: [], 2: [], 4: []}
        self.code = {1: set(), 2: set(), 4: set()}
        self.payloads = {p.resolve(): digest(p) for p in payloads if p.is_file()}
        for image, manifest in images:
            spec = json.loads(manifest.read_text(encoding='utf-8'))
            if spec.get('format') != 1 or spec.get('kind') != 'segacd-original-instructions':
                raise ValueError('Invalid Sega CD original-input map')
            if spec['size'] < WINDOW or not spec.get('maps'):
                raise ValueError('Missing Sega CD instruction evidence or original too short')
            if Path(spec['image']).resolve() != image.resolve():
                raise ValueError('Sega CD input differs from its map')
            if image.stat().st_size != spec['size'] or digest(image) != spec['sha256']:
                raise ValueError('Sega CD original input identity changed')
            self.originals.append(spec)
            self.paths += [image.resolve(), image.resolve().parent]
            spec['read_from'] = image
            if copies is not None:
                copy = Path(copies) / (str(len(self.originals)) + '-' + spec['sha256'][:16] + '.bin')
                copy.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(image, copy)
                if digest(copy) != spec['sha256']:
                    raise ValueError('Copied Sega CD original differs from its recorded identity')
                spec['read_from'] = copy
            spec['identity_record'] = identity_record(spec['read_from'])
            ranges, evidence = [], []
            with spec['read_from'].open('rb') as original:
                for record in spec['maps']:
                    source, code_map = Path(record['image']), Path(record['map'])
                    data = source.read_bytes()
                    if hashlib.sha256(data).hexdigest() != record['sha256']:
                        raise ValueError('Sega CD catalog input identity changed')
                    part = {'data': data, 'code': bytearray(len(data)), 'maps': []}
                    ReleaseImageCheck._map(self, part, code_map, 'rom', legacy=True)
                    ReleaseImageCheck._decode(self, source, code_map, 'rom', record['decoder'], 'step')
                    evidence.extend(part['maps'])
                    for segment in record['segments']:
                        at, offset, count = (segment[k] for k in ('input_offset', 'image_offset', 'bytes'))
                        if min(at, offset) < 0 or count <= 0 or at + count > spec['size'] or offset + count > len(data):
                            raise ValueError('Sega CD map segment outside its original')
                        original.seek(at)
                        if original.read(count) != data[offset:offset+count]:
                            raise ValueError('Sega CD map segment differs from original bytes')
                        mask = part['code'][offset:offset+count]
                        start = mask.find(b'\x01')
                        while start >= 0:
                            end = mask.find(b'\x00', start)
                            if end < 0:
                                end = count
                            ranges.append((at+start, at+end))
                            start = mask.find(b'\x01', end)
                intervals = merged(ranges)
                spec['code_intervals'] = intervals
                spec['code_positions'] = sum(end-start for start, end in intervals)
                spec['instruction_evidence'] = evidence
                for start, end in intervals:
                    lo, hi = start//4*4, min(spec['size'], (end+3)//4*4)
                    original.seek(lo)
                    data = original.read(hi-lo)
                    mask = bytearray(len(data))
                    mask[start-lo:end-lo] = b'\x01'*(end-start)
                    for group in self.code:
                        view, flags = swap(data, group), swap(mask, group)
                        for at in range(len(view)-WINDOW+1):
                            if flags[at:at+WINDOW] == b'\x01'*WINDOW:
                                self.code[group].add(view[at:at+WINDOW])
            print('Sega CD release input:', spec['name'], 'bytes='+str(spec['size']),
                  'maps='+str(len(spec['maps'])), 'mapped_code_bytes='+str(spec['code_positions']), flush=True)
        # A check-only run passes its own scratch directory and leaves no tool behind.
        work = Path(work) if work is not None else Path(build) / 'package-tools/segacd-input-check'
        work.mkdir(parents=True, exist_ok=True)
        source = Path(__file__).with_name('release_windows.cpp')
        tool = work / ('release-windows-' + digest(source)[:16] + ('.exe' if __import__('os').name == 'nt' else ''))
        if not tool.is_file():
            if not compiler or not Path(compiler).is_file():
                raise ValueError('Sega CD packaging requires the configured host C++ compiler')
            subprocess.run([str(compiler), '-std=c++17', '-O2', str(source), '-o', str(tool)], check=True)
        payload_list, input_list, matches = (work / n for n in ('payloads.txt', 'inputs.txt', 'matches.txt'))
        def write_list(path, rows):
            values = [str(p.resolve()) for p in rows]
            if any('\n' in p or '\r' in p for p in values):
                raise ValueError('Invalid newline in release input path')
            path.write_text(''.join(p+'\n' for p in values), encoding='utf-8')
        write_list(payload_list, self.payloads)
        write_list(input_list, [spec['read_from'] for spec in self.originals])
        subprocess.run([str(tool), str(payload_list), str(input_list), str(matches)], check=True)
        for spec in self.originals:
            if digest(spec['read_from']) != spec['sha256']:
                raise ValueError('Original image changed during the release audit')
        seen = set()
        with matches.open(encoding='ascii') as stream:
            for line in stream:
                number, order, offset, value = line.split()
                index, group, at = int(number), int(order), int(offset)
                word = bytes.fromhex(value)
                if len(word) != WINDOW or trivial(word):
                    continue
                # Equivalent occurrences have identical classification. Keep
                # the first physical witness; the full input was still visited.
                key = index, group, word
                if key in seen:
                    continue
                seen.add(key)
                spec = self.originals[index]
                self.parts[group].append({'name': spec['name'], 'data': word,
                    'code': bytes([int(word in self.code[group])])*WINDOW, 'maps': spec['instruction_evidence'],
                    'original_offset': at, 'original_size': spec['size']})
        self.wanted = {g: wanted_windows(parts, WINDOW) for g, parts in self.parts.items()}

    def identities(self):
        return [{'name': p['name'], 'sha256': p['sha256']} for p in self.originals]

    def describe_range(self, name, order, start, end):
        """Facts for view bytes [start, end) of one original: the bytes, whether every byte
        is an instruction position in the build's code maps, and the identity-record fields
        that hold all of them (None when any byte lies outside the record)."""
        spec = next((s for s in self.originals if s['name'] == name), None)
        if spec is None:
            return None
        positions = view_positions(start, end, BYTE_ORDERS[order], spec['size'])
        low, high = min(positions), max(positions) + 1
        with spec['read_from'].open('rb') as original:
            original.seek(low)
            data = original.read(high - low)
        intervals = spec['code_intervals']
        starts = [a for a, _ in intervals]
        def code(at):
            index = bisect_right(starts, at) - 1
            return index >= 0 and at < intervals[index][1]
        record, identity = spec['identity_record'], None
        if record and high <= record['end']:
            identity = [field for field, a, b in record['fields'] if a < high and low < b]
        return {'bytes': bytes(data[at - low] for at in positions),
                'code': all(code(at) for at in positions), 'identity': identity}

    def scan(self, file, *, compiled):
        blob = file.read_bytes()
        if self.payloads.get(file.resolve()) != hashlib.sha256(blob).hexdigest():
            raise ValueError('Staged release file changed after its input scan')
        software, report = SoftwareConstants(blob), []
        for group, order in ((1, 'native'), (2, 'swap16'), (4, 'swap32')):
            parts = self.parts[group]
            rows = classify(blob, parts, self.code[group] if compiled else [], WINDOW,
                            self.wanted[group], software, compiled=compiled)
            for row, part in zip(rows, parts):
                row['byte_order'] = order
                row['source_window_offset'] = part['original_offset']
                row['first_data_offsets'] = [part['original_offset']+n for n in row['first_data_offsets']]
                for case in row['cases']:
                    case['offset'] += part['original_offset']
                row['original_bytes'] = part['original_size']
            report += rows
        found = path_hits(blob, self.paths)
        return {'file': file.name, 'compiled_instruction_exemption': compiled, 'inputs': report,
                'independent_software_constants': software.proofs, 'build_paths': found,
                'passed': not found and not any(r['data_bytes_found'] for r in report)}
