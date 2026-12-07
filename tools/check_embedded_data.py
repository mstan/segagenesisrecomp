#!/usr/bin/env python3
"""Check release payloads against the original cartridge and decoded code map.

Instruction ranges come from the actual emitted instruction markers, decoded
again by GenesisRecomp with the same decoder. Only those exact bytes qualify
as compiled code. Assets, tables, sound data and image paths do not. An asset
file never receives the instruction-code exemption. Complete, source-attributed
software constants are reported separately from cartridge instructions. The window classification
and validated PE-relocation handling follow nesrecomp's release checker; these
unchanged mechanisms are candidates for future shared tooling.
"""
from __future__ import annotations
import argparse
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys

WINDOW = 16

# Complete, independently sourced software objects, never cartridge offsets or
# arbitrary matching fragments. Hashes were checked against the full upstream
# table and the full compiled object. This does not exempt a driver image or
# assets. Partial matches outside a recognized complete object still fail;
# another complete copy of one of these numeric objects is recognized again.
# Keep only code-library / numeric algorithm constants here; game-content
# tables must still be read from the player's loaded cartridge.
SOFTWARE_CONSTANTS = (
    ('gcc-bit-length-table', 256,
     '14a5d850c255623f9472e3c650abce0c78d32f0276b315b3a276a0462d97a1ac',
     'GCC __clz_tab complete integer bit-length table; GPL-3.0 with GCC Runtime Library Exception',
     'https://github.com/gcc-mirror/gcc/blob/releases/gcc-15.2.0/libgcc/libgcc2.c#L653'),
    ('ymfm-sine-attenuation', 512,
     'a099b16dd3aa2f56cabc1fee590db31ee412ee361da4f0c67497092cf57c4776',
     'YMFM abs_sin_attenuation::s_sin_table; BSD-3-Clause',
     'runner/external/ymfm/src/ymfm_fm.ipp'),
    ('deflate-length-extra-bits', 29,
     '73aa5a9f081c8049aa00ae8cef554e85a334986d1e0af7af996f0f17f7aa0bad',
     'DEFLATE length extra-bit counts; stb / recomp-mod-core',
     'recomp-ui/src/third_party/stb_image_write.h:lengtheb; '
     'external/shared-cores/recomp-mod-core/src/runtime.cpp:length_extra'),
    ('ryu-min-block-2', 69,
     '2ec90fef7ef2931c1b214e4a91cb4f505a84ee9039d5167b36c7324e44e92f4a',
     'Ryu MIN_BLOCK_2 numeric-formatting table; Apache-2.0 OR BSL-1.0',
     'https://github.com/gcc-mirror/gcc/blob/releases/gcc-15.2.0/'
     'libstdc++-v3/src/c++17/ryu/d2fixed_full_table.h'),
    # All 16 complete unsigned-PCM volume ramps, independently reproduced by
    # int(128 + (sample - 128) * (level / 15)), levels 15..0, samples 0..255.
    ('megapcm-volume-ramps', 4096,
     'bed01db07933b666f54a2f9f8dc86d438588e51f2e420d698c8e9d6629d3267a',
     'MegaPCM unsigned-PCM volume scaling tables; MIT',
     'https://github.com/vladikcomper/MegaPCM/blob/'
     'b9403eda88be763e2781113b0dc30bfce4404cee/toolchain/mkvolume.py; '
     'src/z80/volume-tables.asm'),
    ('megapcm-dpcm-deltas', 48,
     '96d1b648f3a93cdd4af262ff491f3752eb2d3ef0f066574e104eb4ea707f8a1c',
     'MegaPCM complete DPCM_DeltaTable_0/1/2 numeric decoder tables; MIT',
     'https://github.com/vladikcomper/MegaPCM/blob/'
     'b9403eda88be763e2781113b0dc30bfce4404cee/src/z80/load-dpcm-table.asm'),
)


class SoftwareConstants:
    """Recognize full proved objects around a possible cartridge coincidence."""

    def __init__(self, blob: bytes):
        self.blob = blob
        self.native = blob.startswith((b'MZ', b'\x7fELF'))
        self.proofs: list[dict] = []
        # One complete glyph in the independently distributed launcher font
        # coincides with a swapped cartridge window. Verify the entire upstream
        # font AND the complete glyf object; never exempt the rest of the font,
        # an arbitrary matching fragment, or another file carrying the glyph.
        if (blob.startswith(b'\x00\x01\x00\x00') and len(blob) == 1434276 and
                hashlib.sha256(blob).hexdigest() ==
                '1c64be3236fd7a400fb701af4c47210b736b69057ab6fb71182dd6892bde13f7'):
            start, end = 1060083, 1060413  # loca[10940:10942] + glyf offset
            expected = '0bfc37c6b8b97a2bc61f069cec1306da4f72cb08ba58381925d792550a1f33b4'
            if hashlib.sha256(blob[start:end]).hexdigest() == expected:
                self.proofs.append({
                    'name': 'openmoji-glyf-10940', 'start': start,
                    'object_start': start, 'end': end, 'bytes': end - start,
                    'sha256': expected, 'leading_zero_padding': 0,
                    'container_sha256': hashlib.sha256(blob).hexdigest(),
                    'description': 'OpenMoji complete glyph 10940; CC BY-SA 4.0',
                    'source': 'https://github.com/hfg-gmuend/openmoji/blob/'
                              '1222c2469c70dac3560f80c57a00e8f62d65337a/'
                              'font/OpenMoji-black-glyf/OpenMoji-black-glyf.ttf',
                })

    def contains(self, offset: int, size: int) -> bool:
        for proof in self.proofs:
            if proof['start'] <= offset and offset + size <= proof['end']:
                return True
        if not self.native:
            return False
        for name, length, expected, description, source in SOFTWARE_CONSTANTS:
            # A linker may precede an aligned object with zero padding. Only
            # zero bytes immediately next to the fully verified object count.
            first = max(0, offset + size - length)
            last = min(offset + 15, len(self.blob) - length)
            for start in range(first, last + 1):
                if hashlib.sha256(self.blob[start:start + length]).hexdigest() != expected:
                    continue
                begin = start
                while begin > max(0, start - 15) and self.blob[begin - 1] == 0:
                    begin -= 1
                if not begin <= offset or offset + size > start + length:
                    continue
                self.proofs.append({'name': name, 'start': begin, 'object_start': start,
                                    'end': start + length, 'bytes': length, 'sha256': expected,
                                    'leading_zero_padding': start - begin,
                                    'description': description, 'source': source})
                return True
        return False

def linear(run: bytes) -> bool:
    if len(run) < 3:
        return True
    step = (run[1] - run[0]) & 0xFF
    return all(((run[i + 1] - run[i]) & 0xFF) == step for i in range(len(run) - 1))



def two_pieces(run: bytes) -> bool:
    """At most two arithmetic pieces: zero fill then a counting sequence, etc."""
    return linear(run) or any(linear(run[:s]) and linear(run[s:]) for s in range(1, len(run)))



def bit_transitions(window: bytes) -> int:
    """Changes between neighbouring bits, read least significant bit first
    (the order of a per-byte bitset such as the generated PRG_CODE_BYTES)."""
    bits = int.from_bytes(window, 'little')
    return bin((bits ^ (bits >> 1)) & ((1 << (len(window) * 8 - 1)) - 1)).count('1')



def trivial(window: bytes) -> bool:
    if len(set(window)) <= 3 or max(window.count(b) for b in set(window)) * 4 >= len(window) * 3:
        return True
    if two_pieces(window):
        return True
    # Two interleaved counting sequences (16-bit counters, pairs of a counter
    # and a constant): compression tables and font data hold these.
    if two_pieces(window[0::2]) and two_pieces(window[1::2]):
        return True
    # Four interleaved counting sequences (32-bit counters, each value repeated
    # four times as in zlib's length and distance tables).
    if all(linear(window[k::4]) for k in range(4)):
        return True
    # A bit mask with at most four bit edges (a few solid runs of set and
    # clear bits): bitsets of code positions and integer constants such as
    # 1, -2 or $3FFFFFFFFF read this way, and so does a solid graphics fill.
    return bit_transitions(window) <= 4



def pe_relocation_bytes(blob: bytes) -> set[int]:
    """File offsets of validated PE base-relocation pointers, else no exclusions.

    Do not infer pointers from their values alone: require the relocation
    directory, a supported relocation type, and a mapped in-image target.
    """
    def uint(at: int, size: int) -> int:
        if at < 0 or at + size > len(blob):
            raise ValueError('truncated PE field')
        return int.from_bytes(blob[at:at + size], 'little')

    try:
        if blob[:2] != b'MZ':
            return set()
        pe = uint(0x3C, 4)
        if pe < 0x40 or blob[pe:pe + 4] != b'PE\0\0':
            return set()
        count, opt_size = uint(pe + 6, 2), uint(pe + 20, 2)
        opt = pe + 24
        table = opt + opt_size
        if not count or table + count * 40 > len(blob):
            return set()
        magic = uint(opt, 2)
        if magic == 0x10B:
            width, kind, dirs, base_at = 4, 3, 96, 28
        elif magic == 0x20B:
            width, kind, dirs, base_at = 8, 10, 112, 24
        else:
            return set()
        if opt_size < dirs:
            return set()
        directory_count = uint(opt + dirs - 4, 4)
        if directory_count <= 5 or dirs + directory_count * 8 > opt_size:
            return set()
        image_base, image_size = uint(opt + base_at, width), uint(opt + 56, 4)
        headers = uint(opt + 60, 4)
        if (not image_size or image_base + image_size > 1 << (width * 8) or
                not table + count * 40 <= headers <= len(blob)):
            return set()
        # Keep both virtual and raw ranges unambiguous. A zero-filled virtual
        # tail may be a pointer target, but a relocation slot must be on disk.
        sections: list[tuple[int, int, int, int]] = []
        for i in range(count):
            at = table + i * 40
            virtual, rva = uint(at + 8, 4), uint(at + 12, 4)
            size, raw = uint(at + 16, 4), uint(at + 20, 4)
            span = max(virtual, size)
            if (not span or rva < headers or rva + span > image_size or
                    (size and (raw < headers or raw + size > len(blob)))):
                return set()
            for old_rva, old_span, old_raw, old_size in sections:
                if (rva < old_rva + old_span and old_rva < rva + span or
                        size and old_size and raw < old_raw + old_size and old_raw < raw + size):
                    return set()
            sections.append((rva, span, raw, size))

        def file_offset(rva: int, size: int) -> int:
            for start, _, raw, raw_size in sections:
                if start <= rva and rva + size <= start + raw_size:
                    return raw + rva - start
            raise ValueError('PE RVA is not fully file-backed')

        reloc_rva, reloc_size = uint(opt + dirs + 5 * 8, 4), uint(opt + dirs + 5 * 8 + 4, 4)
        if not reloc_rva or not reloc_size:
            return set()
        cursor = file_offset(reloc_rva, reloc_size)
        end = cursor + reloc_size
        relocated: set[int] = set()
        while cursor < end:
            if cursor + 8 > end:
                return set()
            page, block_size = uint(cursor, 4), uint(cursor + 4, 4)
            if page & 0xFFF or block_size < 8 or block_size % 4 or cursor + block_size > end:
                return set()
            for at in range(cursor + 8, cursor + block_size, 2):
                entry = uint(at, 2)
                if entry >> 12 == 0:  # IMAGE_REL_BASED_ABSOLUTE padding
                    continue
                if entry >> 12 != kind:
                    return set()
                slot = file_offset(page + (entry & 0xFFF), width)
                target = uint(slot, width) - image_base
                if not (0 <= target < headers or
                        any(rva <= target < rva + span for rva, span, _, _ in sections)):
                    return set()
                relocated.update(range(slot, slot + width))
            cursor += block_size
        return relocated
    except ValueError:
        return set()



def executable_ranges(blob: bytes) -> list[tuple[int, int]]:
    """Only native executable sections may contain translated instruction bytes."""
    def uint(at, size, order='little'):
        if at < 0 or at + size > len(blob): raise ValueError('truncated native image')
        return int.from_bytes(blob[at:at+size], order)
    try:
        if blob.startswith(b'MZ'):
            pe = uint(0x3c, 4)
            if blob[pe:pe+4] != b'PE\0\0': return []
            table = pe + 24 + uint(pe+20, 2)
            result = []
            for i in range(uint(pe+6, 2)):
                at = table+i*40
                size, start = uint(at+16, 4), uint(at+20, 4)
                if uint(at+36, 4) & 0x20000000 and start+size <= len(blob):
                    result.append((start, start+size))
            return result
        if blob.startswith(b'\x7fELF'):
            wide, order = blob[4] == 2, 'little' if blob[5] == 1 else 'big'
            off = uint(32 if wide else 28, 8 if wide else 4, order)
            width, count = uint(54 if wide else 42, 2, order), uint(56 if wide else 44, 2, order)
            result = []
            for i in range(count):
                at = off+i*width
                if uint(at, 4, order) != 1: continue
                flags = uint(at+4 if wide else at+24, 4, order)
                start = uint(at+8 if wide else at+4, 8 if wide else 4, order)
                size = uint(at+32 if wide else at+16, 8 if wide else 4, order)
                if flags & 1 and start+size <= len(blob): result.append((start, start+size))
            return result
    except (ValueError, IndexError):
        return []
    return []


def classify(blob: bytes, parts: list[dict], runs: list[bytes], window: int, wanted=None,
             software: SoftwareConstants | None = None, *, compiled=False) -> list[dict]:
    content = {run[i:i+window] for run in runs for i in range(len(run)-window+1)}
    if wanted is None: wanted = wanted_windows(parts, window)
    relocated = pe_relocation_bytes(blob)
    executable = executable_ranges(blob) if compiled else []
    seen = [bytearray(len(p['data'])) for p in parts]
    bad = [bytearray(len(p['data'])) for p in parts]
    known = [bytearray(len(p['data'])) for p in parts]
    matches = {}
    examples = []
    for j in range(len(blob)-window+1):
        w = blob[j:j+window]
        if w not in wanted or trivial(w) or any(k in relocated for k in range(j,j+window)): continue
        if software is not None and software.contains(j,window):
            case = 'independent_software_constants'
        elif compiled and w in content and any(start <= j and j+window <= end for start,end in executable):
            case = 'translated_instruction_bytes'
        else:
            # An input-derived table in .rdata/.data is data, even when a map
            # claims its words decode as instructions. Code elsewhere cannot
            # erase this distinct data occurrence.
            case = 'asset_or_data_bytes'
        marker = (w,case)
        if marker in matches: continue
        matches[marker] = j
        if len(examples) < 32: examples.append({'case':case,'payload_offset':j})
        target = known if case == 'independent_software_constants' else seen if case == 'translated_instruction_bytes' else bad
        for index, at in wanted[w]: target[index][at:at+window] = b'\x01'*window
    report = []
    for part, code, data, constants in zip(parts,seen,bad,known):
        cases=[]
        for case,mask in [('translated_instruction_bytes',code),('asset_or_data_bytes',data),('independent_software_constants',constants)]:
            start=mask.find(b'\x01')
            while start>=0:
                end=mask.find(b'\x00',start)
                if end<0:end=len(mask)
                cases.append({'case':case,'offset':start,'length':end-start})
                start=mask.find(b'\x01',end)
        size=len(part['data']);total=max(0,size-window+1)
        # For small firmware report exactly how much the low-information rule
        # excludes. Large cartridges defer that predicate until a hit occurs.
        usable=sum(not trivial(part['data'][i:i+window]) for i in range(total)) if size<=4096 else None
        report.append({'input':part['name'],'bytes':size,'code_positions':sum(part['code']),
                       'code_bytes_found':sum(code),'data_bytes_found':sum(data),
                       'independent_constant_bytes_found':sum(constants),
                       'first_data_offsets':[i for i,b in enumerate(data) if b][:16],
                       'cases':cases,'payload_examples':examples,'windows_total':total,
                       'windows_usable':usable,'windows_excluded_low_information':total-usable if usable is not None else None,
                       'coverage_note':'Input shorter than the scan window; not qualified.' if not total else 'Nontrivial windows; small-input usable/excluded counts are exact.',
                       'instruction_evidence':part.get('maps',[]),
                       'execution_evidence':'Independent decode and executable-section classification; execution is not asserted.'})
    return report


def path_hits(blob: bytes, paths: list[Path]) -> list[str]:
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


BYTE_ORDERS = {'native': 1, 'swap16': 2, 'swap32': 4}


def view_positions(start: int, end: int, group: int, size: int) -> list[int]:
    """Original positions behind bytes [start, end) of a view whose groups are byte-reversed
    (the last, partial group reversed as a whole), as every scanned view is built."""
    if not 0 <= start <= end <= size:
        raise ValueError('Matched range outside its original')
    result = []
    for at in range(start, end):
        base = at - at % group
        result.append(base + min(group, size - base) - 1 - (at - base))
    return result


def data_ranges(row: dict) -> list[tuple[str, str, int, int]]:
    """Maximal contiguous ranges of confirmed original data bytes in one scanned file,
    as (input, byte order, start, end) in view offsets; adjacent windows join."""
    runs = {}
    for image in row['inputs']:
        for case in image.get('cases', ()):
            if case['case'] == 'asset_or_data_bytes':
                runs.setdefault((image['input'], image.get('byte_order', 'native')), []).append(
                    (case['offset'], case['offset'] + case['length']))
    result = []
    for (name, order), spans in sorted(runs.items()):
        merged = []
        for start, end in sorted(spans):
            if merged and start <= merged[-1][1]:
                merged[-1][1] = max(end, merged[-1][1])
            else:
                merged.append([start, end])
        result += [(name, order, start, end) for start, end in merged]
    return result


def wanted_windows(parts: list[dict], window: int) -> dict:
    # Defer the more expensive low-information classification until a window
    # actually occurs in a payload. This preserves the NES checker's rules.
    wanted: dict[bytes, list[tuple[int, int]]] = {}
    for index, part in enumerate(parts):
        data = part['data']
        for offset in range(len(data) - window + 1):
            run = data[offset:offset + window]
            if len(set(run)) > 3:
                wanted.setdefault(run, []).append((index, offset))
    return wanted


class ReleaseImageCheck:
    def __init__(self, images: list[tuple[Path, Path]], paths: list[Path], decoders: dict | None = None):
        self.paths = paths
        self.decoders = decoders or {}
        self.parts = []
        self.runs = []
        for image, code_map in images:
            if code_map.suffix.lower() == '.json':
                self._machine(image, code_map)
            else:
                data = image.read_bytes()
                if len(data) < 512 or data[0x100:0x104] != b'SEGA':
                    raise ValueError(f'Not an original raw Genesis cartridge: {image}')
                part = {'name': image.name, 'data': data, 'code': bytearray(len(data)), 'maps': []}
                self._map(part, code_map, image.name, legacy=True)
                self._decode(image, code_map, 'rom', self.decoders.get(str(code_map)), 'legacy')
                self.parts.append(part)
        for part in self.parts:
            data, code = part['data'], part['code']
            offset = code.find(b'\x01')
            while offset >= 0:
                end = code.find(b'\x00', offset)
                if end < 0: end = len(code)
                self.runs.append(data[offset:end])
                offset = code.find(b'\x01', end)
        self.wanted = wanted_windows(self.parts, WINDOW)
        self.views = {}

    def _map(self, part: dict, code_map: Path, name: str, *, legacy=False):
        data, code = part['data'], part['code']
        lines = code_map.read_text(encoding='ascii').splitlines()
        expected = (f'# Genesis decoded instruction bytes v1; original_size={len(data)}' if legacy
                    else '# Machine emitted instruction bytes v1')
        if not lines or lines[0] != expected:
            raise ValueError(f'Missing or mismatched decoded instruction map: {code_map}')
        found = 0
        for line in lines[1:]:
            if not line or line.startswith('#'): continue
            kind, at, value = line.split()
            if legacy and kind != 'rom':
                raise ValueError('Unknown legacy instruction-map input: ' + kind)
            if kind != ('rom' if legacy else name): continue
            offset, run = int(at, 16), bytes.fromhex(value)
            if (not 2 <= len(run) <= 22 or offset < 0 or offset & 1 or
                    offset + len(run) > len(data) or data[offset:offset + len(run)] != run):
                raise ValueError(f'Instruction map does not match input at {at}: {code_map}')
            code[offset:offset + len(run)] = b'\x01' * len(run)
            found += 1
        if legacy and not found:
            raise ValueError(f'Instruction map has no decoded cartridge instructions: {code_map}')
        if found:
            part['maps'].append({'map': code_map.name, 'sha256': hashlib.sha256(code_map.read_bytes()).hexdigest(),
                                 'instructions': found})

    def _decode(self, image: Path, code_map: Path, kind: str, decoder, mode: str):
        if not decoder or not Path(decoder).is_file():
            raise ValueError('Missing independent instruction decoder for ' + code_map.name)
        result = subprocess.run([str(decoder), '--validate-map', str(image), str(code_map), kind, mode],
                                capture_output=True, text=True)
        if result.returncode:
            raise ValueError('Independent instruction decoding rejected map: ' + result.stderr.strip())

    def _machine(self, original: Path, manifest: Path):
        recipe = json.loads(manifest.read_text(encoding='utf-8'))
        if recipe.get('format') != 1 or recipe.get('kind') != 'machine-instructions' or not recipe.get('inputs') or not recipe.get('maps'):
            raise ValueError('Invalid companion instruction-map manifest')
        names = [item['name'] for item in recipe['inputs']]
        if len(set(names)) != len(names): raise ValueError('Repeated machine input name')
        for record in recipe['maps']:
            if not record.get('processor'): raise ValueError('Missing instruction-map processor')
            for line in (manifest.parent / record['path']).read_text(encoding='ascii').splitlines()[1:]:
                if line and not line.startswith('#') and line.split()[0] not in names:
                    raise ValueError('Unknown machine instruction-map input')
        originals = 0
        for item in recipe['inputs']:
            image = Path(item['path'])
            if not image.is_absolute(): image = manifest.parent / image
            data = image.read_bytes()
            if (len(data) != item['size'] or hashlib.sha256(data).hexdigest() != item['sha256']):
                raise ValueError('Machine original input identity mismatch: ' + item['name'])
            if item['role'] == 'cartridge':
                originals += 1
                if data != original.read_bytes(): raise ValueError('Machine cartridge differs from build input')
            elif item['role'] != 'bios':
                raise ValueError('Unknown machine input role')
            part = {'name': item['name'], 'data': data, 'code': bytearray(len(data)), 'maps': []}
            for record in recipe['maps']:
                path = manifest.parent / record['path']
                before = len(part['maps'])
                self._map(part, path, item['name'])
                self._decode(image, path, item['name'], record.get('decoder'), record.get('mode', 'step'))
                if len(part['maps']) != before: part['maps'][-1]['processor'] = record['processor']
            self.parts.append(part)
            self.paths += [image.resolve(), image.resolve().parent]
        if originals != 1: raise ValueError('A machine map requires exactly one original cartridge')

    def identities(self):
        return [{'name': p['name'], 'sha256': hashlib.sha256(p['data']).hexdigest()} for p in self.parts]

    def describe_range(self, name: str, order: str, start: int, end: int) -> dict | None:
        """Facts for view bytes [start, end) of one input: the bytes and whether every one
        is an instruction position in the build's maps. Raw cartridges carry no identity record."""
        part = next((p for p in self.parts if p['name'] == name), None)
        if part is None:
            return None
        positions = view_positions(start, end, BYTE_ORDERS[order], len(part['data']))
        return {'bytes': bytes(part['data'][at] for at in positions),
                'code': all(part['code'][at] for at in positions), 'identity': None}

    def scan(self, file: Path, *, compiled: bool) -> dict:
        blob = file.read_bytes()
        software = SoftwareConstants(blob)
        report = []
        for order, group in [('native',1),('swap16',2),('swap32',4)]:
            def swap(data):
                return b''.join(data[i:i+group][::-1] for i in range(0,len(data),group)) if group>1 else data
            if order not in self.views:
                view = [dict(p,data=swap(p['data']),code=swap(p['code'])) for p in self.parts]
                self.views[order] = (view, self.wanted if group == 1 else wanted_windows(view, WINDOW))
            view, wanted = self.views[order]
            parts = view if compiled else [dict(p,code=bytearray(len(p['data']))) for p in view]
            runs=[]
            if compiled:
                for part in parts:
                    mask=bytes(part['code']);at=mask.find(b'\x01')
                    while at>=0:
                        end=mask.find(b'\x00',at)
                        if end<0:end=len(mask)
                        runs.append(part['data'][at:end]);at=mask.find(b'\x01',end)
            rows=classify(blob,parts,runs,WINDOW,wanted,software,compiled=compiled)
            for row in rows:row['byte_order']=order
            report+=rows
        found_paths=path_hits(blob,self.paths)
        return {'file':file.name,'compiled_instruction_exemption':compiled,'inputs':report,
                'independent_software_constants':software.proofs,'build_paths':found_paths,
                'passed':not found_paths and not any(r['data_bytes_found'] or not r['windows_total'] for r in report)}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--image', type=Path, action='append', required=True)
    parser.add_argument('--code-map', type=Path, action='append', required=True)
    parser.add_argument('--exe', type=Path, action='append', default=[])
    parser.add_argument('--asset', type=Path, action='append', default=[])
    parser.add_argument('--private-path', type=Path, action='append', default=[])
    parser.add_argument('--json', type=Path)
    parser.add_argument('--decoder', type=Path, help='Build-host M68kStepRecomp for legacy maps')
    args = parser.parse_args()
    if len(args.image) != len(args.code_map) or not (args.exe or args.asset):
        parser.error('Give matching --image/--code-map pairs and at least one --exe or --asset')
    paths = args.private_path + [p.resolve() for p in args.image]
    paths += [p.parent for p in paths]
    check = ReleaseImageCheck(list(zip(args.image, args.code_map)), paths, {str(p): args.decoder for p in args.code_map})
    report = [check.scan(p, compiled=True) for p in args.exe]
    report += [check.scan(p, compiled=False) for p in args.asset]
    if args.json:
        args.json.write_text(json.dumps(report, indent=2) + '\n', encoding='utf-8')
    for row in report:
        print(('PASS' if row['passed'] else 'FAIL') + ': ' + row['file'])
        for image in row['inputs']:
            if image['data_bytes_found']:
                print(f"  {image['input']}: {image['data_bytes_found']} asset/data bytes; offsets {image['first_data_offsets']}")
        if row['build_paths']:
            print('  Carries a private build/input path')
    return 0 if all(row['passed'] for row in report) else 1


if __name__ == '__main__':
    sys.exit(main())
