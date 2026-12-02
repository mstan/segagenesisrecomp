#!/usr/bin/env python3
"""Check release payloads against the original cartridge and decoded code map.

Instruction ranges come from the actual emitted instruction markers, decoded
again by GenesisRecomp with the same decoder. Only those exact bytes qualify
as compiled code. Assets, tables, sound data and image paths do not. An asset
file never receives the instruction-code exemption. The window classification
and validated PE-relocation handling follow nesrecomp's release checker; these
unchanged mechanisms are candidates for future shared tooling.
"""
from __future__ import annotations
import argparse
import json
from pathlib import Path
import re
import sys

WINDOW = 16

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



def classify(blob: bytes, parts: list[dict], runs: list[bytes], window: int, wanted=None) -> list[dict]:
    # Windows of compiled instruction runs, wherever the image holds them.
    content = {run[i:i + window] for run in runs for i in range(len(run) - window + 1)}
    if wanted is None:
        wanted = wanted_windows(parts, window)
    relocated = pe_relocation_bytes(blob)
    present = set()
    for j in range(len(blob) - window + 1):
        w = blob[j:j + window]
        if w in wanted and w not in present and not any(k in relocated for k in range(j, j + window)):
            present.add(w)
    explained = [bytearray(len(p['data'])) for p in parts]
    data_hit = [bytearray(len(p['data'])) for p in parts]
    for w in present:
        if trivial(w):
            continue
        for index, i in wanted[w]:
            code = parts[index]['code']
            if w in content or (window - sum(code[i:i + window])) * 2 < window:
                # Compiled instruction bytes (here or at another copy of the
                # same instructions), or a code run next to a padding byte.
                for k in range(i, i + window):
                    if code[k] or w in content:
                        explained[index][k] = 1
            else:
                for k in range(i, i + window):
                    if not code[k]:
                        data_hit[index][k] = 1
    report = []
    for part, seen, bad in zip(parts, explained, data_hit):
        size = len(part['data'])
        bad = bytearray(1 if b and not e else 0 for b, e in zip(bad, seen))
        code_found = sum(seen)
        data_found = sum(bad)
        report.append({'input': part['name'], 'bytes': size, 'code_positions': sum(part['code']),
                       'code_bytes_found': code_found, 'data_bytes_found': data_found,
                       'code_percent': round(100.0 * code_found / max(size, 1), 2),
                       'data_percent': round(100.0 * data_found / max(size, 1), 2),
                       'first_data_offsets': [i for i, b in enumerate(bad) if b][:16]})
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
    def __init__(self, images: list[tuple[Path, Path]], paths: list[Path]):
        self.paths = paths
        self.parts = []
        self.runs = []
        for image, code_map in images:
            data = image.read_bytes()
            if len(data) < 512 or data[0x100:0x104] != b'SEGA':
                raise ValueError(f'Not an original raw Genesis cartridge: {image}')
            lines = code_map.read_text(encoding='ascii').splitlines()
            if not lines or lines[0] != f'# Genesis decoded instruction bytes v1; original_size={len(data)}':
                raise ValueError(f'Missing or mismatched decoded instruction map: {code_map}')
            code = bytearray(len(data))
            for line in lines[1:]:
                if not line or line.startswith('#'):
                    continue
                kind, at, value = line.split()
                offset, run = int(at, 16), bytes.fromhex(value)
                if kind != 'rom' or not 2 <= len(run) <= 22 or offset & 1 or data[offset:offset + len(run)] != run:
                    raise ValueError(f'Instruction map does not match cartridge at {at}: {code_map}')
                code[offset:offset + len(run)] = b'\x01' * len(run)
            if not any(code):
                raise ValueError(f'Instruction map has no decoded cartridge instructions: {code_map}')
            self.parts.append({'name': image.name, 'data': data, 'code': code})
            offset = code.find(b'\x01')
            while offset >= 0:
                end = code.find(b'\x00', offset)
                if end < 0:
                    end = len(code)
                self.runs.append(data[offset:end])
                offset = code.find(b'\x01', end)
        self.wanted = wanted_windows(self.parts, WINDOW)

    def scan(self, file: Path, *, compiled: bool) -> dict:
        blob = file.read_bytes()
        parts = self.parts if compiled else [dict(p, code=bytearray(len(p['data']))) for p in self.parts]
        report = classify(blob, parts, self.runs if compiled else [], WINDOW, self.wanted)
        found_paths = path_hits(blob, self.paths)
        return {'file': file.name, 'compiled_instruction_exemption': compiled,
                'inputs': report, 'build_paths': found_paths,
                'passed': not found_paths and not any(r['data_bytes_found'] for r in report)}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--image', type=Path, action='append', required=True)
    parser.add_argument('--code-map', type=Path, action='append', required=True)
    parser.add_argument('--exe', type=Path, action='append', default=[])
    parser.add_argument('--asset', type=Path, action='append', default=[])
    parser.add_argument('--private-path', type=Path, action='append', default=[])
    parser.add_argument('--json', type=Path)
    args = parser.parse_args()
    if len(args.image) != len(args.code_map) or not (args.exe or args.asset):
        parser.error('Give matching --image/--code-map pairs and at least one --exe or --asset')
    paths = args.private_path + [p.resolve() for p in args.image]
    paths += [p.parent for p in paths]
    check = ReleaseImageCheck(list(zip(args.image, args.code_map)), paths)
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
