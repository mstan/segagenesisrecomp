"""Synthetic contracts for the release original-window index (release_windows.cpp).

The checker must report exactly the input windows whose hash is one of the
packaged files' useful window hashes, in (input, byte group, offset) order,
whatever its memory partitioning. A pure-Python model of that contract (the
single in-memory set of the original tool) is the oracle. No owned data.
"""
import argparse
import os
from pathlib import Path
import random
import shutil
import subprocess
import sys
import tempfile
import time
import unittest

ROOT = Path(__file__).resolve().parent
SOURCE = ROOT / 'release_windows.cpp'
WIDTH, BASE, MASK = 16, 257, (1 << 64) - 1
POWER = pow(BASE, WIDTH, 1 << 64)
ARGS = argparse.Namespace(cxx=None, reference=None, source=None)


def useful(window):
    return len(set(window)) >= 4


def stream(data, group):
    """The byte order the tool hashes: each `group` bytes reversed."""
    out = bytearray()
    for block in range(0, len(data), group):
        out += data[block:block + group][::-1]
    return bytes(out)


def hashes(data, group):
    view, value = stream(data, group), 0
    for position, byte in enumerate(view):
        value = (value * BASE + byte) & MASK
        if position >= WIDTH:
            value = (value - view[position - WIDTH] * POWER) & MASK
        if position + 1 >= WIDTH:
            at = position + 1 - WIDTH
            yield value, at, view[at:at + WIDTH]


def oracle(payloads, inputs):
    known = {h for path in payloads for h, _, window in hashes(path.read_bytes(), 1) if useful(window)}
    lines = []
    for index, path in enumerate(inputs):
        data = path.read_bytes()
        for group in (1, 2, 4):
            for h, at, window in hashes(data, group):
                if useful(window) and h in known:
                    lines.append(f'{index} {group} {at} {window.hex()}\n')
    return ''.join(lines)


def compiler():
    found = ARGS.cxx or os.environ.get('CXX') or shutil.which('g++') or shutil.which('c++')
    if not found:
        raise unittest.SkipTest('no host C++ compiler')
    return found


class ReleaseWindowsTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.temp = tempfile.TemporaryDirectory(prefix='release-windows-')
        cls.root = Path(cls.temp.name)
        source = Path(ARGS.source) if ARGS.source else SOURCE
        cls.tools = {}
        # The production capacity, and a small one that forces many exact
        # partition passes, repartitioning restarts and a many-way merge.
        for name, define in (('default', []), ('small', ['-DRELEASE_WINDOWS_PARTITION_CAPACITY=4096'])):
            tool = cls.root / ('release-windows-' + name + ('.exe' if os.name == 'nt' else ''))
            subprocess.run([compiler(), '-std=c++17', '-O2', *define, str(source), '-o', str(tool)], check=True)
            cls.tools[name] = tool
        if ARGS.reference:
            cls.tools['reference'] = Path(ARGS.reference)
        rng = random.Random(20261207)
        cls.rng = rng
        original = bytearray(rng.randbytes(200_000))
        original[20_000:28_000] = bytes(8_000)          # trivial runs inside the original
        original[90_000:96_000] = b'\xff' * 6_000
        cls.original_a = cls.write('original-a.bin', original)
        cls.original_b = cls.write('original-b.bin', rng.randbytes(70_000))

    @classmethod
    def tearDownClass(cls):
        cls.temp.cleanup()

    @classmethod
    def write(cls, name, data):
        path = cls.root / name
        path.write_bytes(bytes(data))
        return path

    def run_tool(self, name, payloads, inputs):
        lists = self.root / name
        lists.mkdir(exist_ok=True)
        (lists / 'payloads.txt').write_text(''.join(str(p) + '\n' for p in payloads), encoding='utf-8')
        (lists / 'inputs.txt').write_text(''.join(str(p) + '\n' for p in inputs), encoding='utf-8')
        output = lists / 'matches.txt'
        results = {}
        for tool_name, tool in self.tools.items():
            if output.exists():
                output.unlink()
            started = time.monotonic()
            done = subprocess.run([str(tool), str(lists / 'payloads.txt'), str(lists / 'inputs.txt'), str(output)],
                                  capture_output=True, text=True)
            self.assertEqual(done.returncode, 0, tool_name + ': ' + done.stderr)
            results[tool_name] = (output.read_text(encoding='ascii'), time.monotonic() - started)
            self.assertEqual(sorted(p.name for p in lists.iterdir()), ['inputs.txt', 'matches.txt', 'payloads.txt'],
                             tool_name + ' left spill files behind')
        return results

    def test_planted_original_windows_are_reported_like_one_exact_set(self):
        a, b = self.original_a.read_bytes(), self.original_b.read_bytes()
        package = bytearray(self.rng.randbytes(300_000))
        plants = {0: a[1_000:1_016],                          # 16 bytes at the start
                  150_000: a[50_000:50_064],                  # 64 bytes in the middle
                  len(package) - 4096: a[100_000:104_096],    # 4 KiB at the end
                  65_536 - 30: a[150_000:150_064]}            # straddles the 64 KiB read buffer
        for at, data in plants.items():
            package[at:at + len(data)] = data
        package[200_000:200_064] = stream(a[120_000:120_064], 2)   # a 16-bit byte-swapped copy
        package[220_000:220_064] = stream(b[30_000:30_064], 4)     # a 32-bit byte-swapped copy
        payload = self.write('package-planted.bin', package)
        second = self.write('package-second.bin', self.rng.randbytes(90_000))
        expected = oracle([payload, second], [self.original_a, self.original_b])
        for source in (1_000, 50_000, 100_000, 104_096 - WIDTH, 150_000):
            self.assertIn(f'0 1 {source} {a[source:source + WIDTH].hex()}\n', expected)
        self.assertIn(f'0 2 120000 ', expected)
        self.assertIn(f'1 4 30000 ', expected)
        for name, (output, _) in self.run_tool('planted', [payload, second],
                                               [self.original_a, self.original_b]).items():
            self.assertEqual(output, expected, name)

    def test_package_without_original_bytes_reports_nothing(self):
        clean = self.write('package-clean.bin', self.rng.randbytes(250_000))
        self.assertEqual(oracle([clean], [self.original_a, self.original_b]), '')
        for name, (output, _) in self.run_tool('clean', [clean],
                                               [self.original_a, self.original_b]).items():
            self.assertEqual(output, '', name)

    def test_duplicate_and_trivial_windows_stay_bounded(self):
        # Windows with fewer than four distinct byte values are not indexed
        # and never reported (the unchanged `useful` rule); a repeated useful
        # pattern contributes one hash per distinct window, not one per copy.
        pattern = bytes(range(7, 39))
        payload = self.write('package-runs.bin', bytes(4 << 20) + b'\xff' * (4 << 20) + pattern * 8192)
        original = self.write('original-runs.bin', bytes(2 << 20) + b'\xff' * (1 << 20) + self.rng.randbytes(65_536))
        planted = self.write('original-runs-pattern.bin', bytes(1 << 18) + pattern * 4 + b'\xff' * (1 << 18))
        expected = oracle([payload], [original, planted])
        # Only the planted pattern in the second original is reported.
        self.assertTrue(expected.startswith('1 1 '))
        self.assertTrue(all(line.startswith('1 ') for line in expected.splitlines()))
        for name, (output, seconds) in self.run_tool('runs', [payload], [original, planted]).items():
            self.assertEqual(output, expected, name)
            self.assertLess(seconds, 60.0, name)

    def test_unreadable_input_fails_loudly(self):
        payload = self.write('package-x.bin', self.rng.randbytes(1_000))
        lists = self.root / 'missing'
        lists.mkdir(exist_ok=True)
        (lists / 'payloads.txt').write_text(str(payload) + '\n', encoding='utf-8')
        (lists / 'inputs.txt').write_text(str(self.root / 'no-such-original.bin') + '\n', encoding='utf-8')
        for name, tool in self.tools.items():
            done = subprocess.run([str(tool), str(lists / 'payloads.txt'), str(lists / 'inputs.txt'),
                                   str(lists / 'matches.txt')], capture_output=True, text=True)
            self.assertEqual(done.returncode, 1, name)


if __name__ == '__main__':
    parser = argparse.ArgumentParser()
    parser.add_argument('--cxx')
    parser.add_argument('--reference', help='Optional older checker binary that must give identical output')
    parser.add_argument('--source', help='Checker source to test (default: the adjacent release_windows.cpp)')
    ARGS, rest = parser.parse_known_args()
    unittest.main(argv=[sys.argv[0], *rest])
