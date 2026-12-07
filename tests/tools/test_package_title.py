"""Package notices and accessories with a synthetic MSYS2 tree; no toolchain or game data is needed."""
from pathlib import Path
import hashlib
import json
import shutil
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))

import package_title  # noqa: E402
from title_resources import GENESIS_FEEDBACK_ACCESSORIES, feedback_accessories  # noqa: E402

PACKAGES = {
    "mingw-w64-x86_64-SDL2": ("2.32.10-1", "mingw-w64-SDL2", "spdx:Zlib",
                              ["bin/SDL2.dll", "share/licenses/SDL2/LICENSE.txt"]),
    "mingw-w64-x86_64-zlib": ("1.3.1-1", "mingw-w64-zlib", "spdx:Zlib",
                              ["bin/zlib1.dll", "share/licenses/zlib/LICENSE"]),
    "mingw-w64-x86_64-gcc-libs": ("15.2.0-9", "mingw-w64-gcc",
                                  "spdx:GPL-3.0-or-later WITH GCC-exception-3.1 AND LGPL-2.1-or-later",
                                  ["bin/libgcc_s_seh-1.dll", "bin/libstdc++-6.dll",
                                   "share/licenses/gcc-libs/COPYING.LIB", "share/licenses/gcc-libs/COPYING.RUNTIME",
                                   "share/licenses/gcc-libs/COPYING3", "share/licenses/gcc-libs/README"]),
    "mingw-w64-x86_64-libwinpthread": ("13.0.0-1", "mingw-w64-winpthreads", "spdx:MIT AND BSD-3-Clause-Clear",
                                       ["bin/libwinpthread-1.dll", "share/licenses/libwinpthread/COPYING"]),
    "mingw-w64-x86_64-crt-git": ("13.0.0-1", "mingw-w64-crt-git", "spdx:ZPL-2.1",
                                 ["lib/crt2.o", "lib/libmingw32.a", "lib/libmingwex.a",
                                  "share/licenses/crt/COPYING", "share/licenses/crt/COPYING.MinGW-w64-runtime.txt",
                                  "share/licenses/crt/COPYING.MinGW-w64.txt"]),
    "mingw-w64-x86_64-gcc": ("15.2.0-9", "mingw-w64-gcc", "spdx:GPL-3.0-or-later",
                             ["bin/gcc.exe", "share/licenses/gcc/COPYING3"]),
}
DLLS = ("SDL2.dll", "zlib1.dll", "libgcc_s_seh-1.dll", "libstdc++-6.dll", "libwinpthread-1.dll")
EXPECTED_NOTICES = {
    "SDL2.dll": ("mingw-w64-x86_64-SDL2", ["SDL2/LICENSE.txt"]),
    "zlib1.dll": ("mingw-w64-x86_64-zlib", ["zlib/LICENSE.txt"]),
    "libgcc_s_seh-1.dll": ("mingw-w64-x86_64-gcc-libs", ["gcc-libs/COPYING.LIB.txt", "gcc-libs/COPYING.RUNTIME.txt",
                                                         "gcc-libs/COPYING3.txt", "gcc-libs/README.txt"]),
    "libstdc++-6.dll": ("mingw-w64-x86_64-gcc-libs", ["gcc-libs/COPYING.LIB.txt", "gcc-libs/COPYING.RUNTIME.txt",
                                                      "gcc-libs/COPYING3.txt", "gcc-libs/README.txt"]),
    "libwinpthread-1.dll": ("mingw-w64-x86_64-libwinpthread", ["libwinpthread/COPYING.txt"]),
}
CRT_NOTICES = ["crt/COPYING.txt", "crt/COPYING.MinGW-w64-runtime.txt", "crt/COPYING.MinGW-w64.txt"]


def content(relative):
    return ("synthetic " + relative + "\n").encode("ascii")


class WindowsRuntimeNoticeTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="genesis-package-notices-")
        self.addCleanup(self.temp.cleanup)
        work = Path(self.temp.name)
        self.msys = work / "msys"
        self.stage = work / "stage"
        self.stage.mkdir()
        (self.stage / "Game.exe").write_bytes(b"MZ synthetic game")
        for name, (version, base, licence, files) in PACKAGES.items():
            self.install(name, version, base, licence, files)
        for dll in DLLS:
            (self.stage / dll).write_bytes(content("mingw64/bin/" + dll))
        self.cache = {"CMAKE_C_COMPILER": str(self.msys / "mingw64/bin/gcc.exe")}

    def install(self, name, version, base, licence, files):
        entry = self.msys / "var/lib/pacman/local" / (name + "-" + version)
        entry.mkdir(parents=True)
        (entry / "desc").write_text(f"%NAME%\n{name}\n\n%VERSION%\n{version}\n\n%BASE%\n{base}\n\n"
                                    f"%URL%\nhttps://www.mingw-w64.org/\n\n%LICENSE%\n{licence}\n\n",
                                    encoding="utf-8")
        listed = ["mingw64/", "mingw64/bin/"] + ["mingw64/" + f for f in files]
        (entry / "files").write_text("%FILES%\n" + "\n".join(listed) + "\n\n", encoding="utf-8")
        for relative in files:
            path = self.msys / "mingw64" / relative
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(content("mingw64/" + relative))

    def stage_notices(self, owned=None):
        return package_title.stage_windows_notices(self.stage, self.cache, [], owned or {})

    def test_each_known_dll_and_static_crt_get_their_package_notices(self):
        components = self.stage_notices()
        by_component = {item["component"]: item for item in components}
        notices = self.stage / "licenses/windows"
        for dll, (package, files) in EXPECTED_NOTICES.items():
            self.assertEqual(by_component[dll]["package"], package)
            for relative in files:
                licences = self.msys / "mingw64/share/licenses"
                source = licences / relative if (licences / relative).is_file() else licences / relative[:-4]
                self.assertEqual((notices / relative).read_bytes(), source.read_bytes(), relative)
        crt = [item for item in components if item["component"].startswith("MinGW-w64 runtime")]
        self.assertEqual([item["package"] for item in crt], ["mingw-w64-x86_64-crt-git"])
        for relative in CRT_NOTICES:
            self.assertTrue((notices / relative).is_file(), relative)
        table = (notices / "packages.tsv").read_text(encoding="utf-8").splitlines()
        self.assertEqual(table[0].split("\t")[:3], ["component", "package", "version"])
        rows = [row.split("\t") for row in table[1:]]
        self.assertEqual(sorted(row[0] for row in rows if row[0].endswith(".dll")), sorted(DLLS))
        self.assertEqual(len(rows), len(DLLS) + 1)
        self.assertTrue((notices / "README.txt").is_file())
        # The compiler package is not shipped; only what links into the package is attributed.
        self.assertFalse((notices / "gcc").exists())
        for path in notices.rglob("*"):
            if path.is_file():
                package_title.safe_name(path.relative_to(self.stage).as_posix())

    def test_unmapped_dll_stops_packaging(self):
        (self.stage / "unknown.dll").write_bytes(b"not from any package")
        with self.assertRaisesRegex(ValueError, "No licence notice mapping .*unknown.dll"):
            self.stage_notices()
        self.assertFalse((self.stage / "licenses").exists())

    def test_modified_package_dll_stops_packaging(self):
        (self.stage / "SDL2.dll").write_bytes(b"locally rebuilt SDL")
        with self.assertRaisesRegex(ValueError, "SDL2.dll"):
            self.stage_notices()

    def test_package_without_licence_files_stops_packaging(self):
        self.install("mingw-w64-x86_64-libfoo", "1.0-1", "mingw-w64-libfoo", "spdx:MIT", ["bin/libfoo-1.dll"])
        (self.stage / "libfoo-1.dll").write_bytes(content("mingw64/bin/libfoo-1.dll"))
        with self.assertRaisesRegex(ValueError, "mingw-w64-x86_64-libfoo ships no licence files"):
            self.stage_notices()

    def test_missing_mapped_licence_text_stops_packaging(self):
        (self.msys / "mingw64/share/licenses/libwinpthread/COPYING").unlink()
        with self.assertRaisesRegex(ValueError, "libwinpthread .*missing"):
            self.stage_notices()

    def test_static_runtime_requires_an_attributable_toolchain(self):
        self.cache["CMAKE_C_COMPILER"] = str(Path(self.temp.name) / "cross/bin/x86_64-w64-mingw32-gcc")
        with self.assertRaisesRegex(ValueError, "static MinGW-w64 runtime"):
            package_title.stage_windows_notices(self.stage, self.cache, [self.msys / "mingw64/bin"], {})

    def test_engine_owned_library_is_checked_not_attributed(self):
        (self.stage / "libgme.dll").write_bytes(b"verified libgme build")
        sha = package_title.digest(self.stage / "libgme.dll")
        components = self.stage_notices({"libgme.dll": sha})
        self.assertNotIn("libgme.dll", {item["component"] for item in components})
        with self.assertRaisesRegex(ValueError, "Engine-owned library differs"):
            self.stage_notices({"libgme.dll": "0" * 64})


class FeedbackAccessoryTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="genesis-package-accessories-")
        self.addCleanup(self.temp.cleanup)
        self.engine = Path(self.temp.name) / "engine"
        for relative in GENESIS_FEEDBACK_ACCESSORIES:
            (self.engine / relative).parent.mkdir(parents=True, exist_ok=True)
            (self.engine / relative).write_text("Genesis report format: " + relative + "\n", encoding="utf-8")

    def test_genesis_format_title_ships_the_feedback_accessories(self):
        accessories = feedback_accessories([{"target": "game"}, {"target": "other", "machine": "genesis"}])
        self.assertEqual(accessories, ("docs/PLAYER_FEEDBACK.md", "tools/replay_diagnostic.py"))
        payload = {relative: self.engine / relative for relative in accessories}
        package_title.check_feedback_accessories(payload, accessories, self.engine)

    def test_non_genesis_format_title_ships_none_of_them(self):
        self.assertEqual(feedback_accessories([{"target": "chaotix_boot", "machine": "32x"}]), ())
        for relative in GENESIS_FEEDBACK_ACCESSORIES:
            for destination in (relative, "extra/" + Path(relative).name):
                with self.assertRaisesRegex(ValueError, "do not fit"):
                    package_title.check_feedback_accessories(
                        {destination: self.engine / relative}, (), self.engine)
        own = Path(self.temp.name) / "title/PLAYER_FEEDBACK.md"
        own.parent.mkdir()
        own.write_text("32X report format\n", encoding="utf-8")
        package_title.check_feedback_accessories({"docs/PLAYER_FEEDBACK.md": own}, (), self.engine)

    def test_mixed_title_keeps_them_for_its_genesis_program(self):
        programs = [{"target": "x", "machine": "32x"}, {"target": "g"}]
        self.assertEqual(feedback_accessories(programs), GENESIS_FEEDBACK_ACCESSORIES)


class SegaCDInputAuditTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix='segacd-input-audit-')
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.stage = self.root / 'stage'
        self.stage.mkdir()
        inputs = []
        self.data = {}
        for name in ('bios', 'disc'):
            data = bytearray(hashlib.shake_256(name.encode()).digest(512))
            # Eight ordinary MOVE.W immediate instructions form this fixture's
            # disc program. Asset payloads never receive a code exemption.
            immediates = (0x12ab, 0x97f3, 0x6de1, 0x84bc, 0x3267, 0xeffa, 0x510e, 0xc983)
            data[32:64] = b''.join(bytes.fromhex('303c') + i.to_bytes(2, 'big') for i in immediates)
            image = self.root / (name + '.bin')
            image.write_bytes(data)
            code = self.root / (name + '.map')
            code.write_text('# Genesis decoded instruction bytes v1; original_size=512\n' +
                ''.join(f'rom {at:06X} {data[at:at+4].hex()}\n' for at in range(32, 64, 4)))
            item = self.root / (name + '-input.json')
            item.write_text(json.dumps({'format': 1, 'kind': 'segacd-original-instructions',
                'image': str(image), 'size': len(data), 'sha256': hashlib.sha256(data).hexdigest(),
                'name': name, 'maps': [{'image': str(image), 'map': str(code),
                    'sha256': hashlib.sha256(data).hexdigest(), 'decoder': 'synthetic-decoder',
                    'segments': [{'input_offset': 0, 'image_offset': 0, 'bytes': len(data)}]}]}))
            inputs.append({'image': str(image), 'map': str(item)})
            self.data[name] = bytes(data)
        manifest = self.root / 'original-inputs.json'
        manifest.write_text(json.dumps({'format': 1, 'kind': 'segacd-release-inputs', 'inputs': inputs}))
        self.record = {'rom': inputs[1]['image'], 'code_map': str(manifest)}

    def check_copy(self, name, at):
        copied = self.stage / ('copied-' + name + '.dat')
        copied.write_bytes(self.data[name][at:at+32])
        pairs = package_title.program_image_pairs(self.record)
        with mock.patch.object(package_title.ReleaseImageCheck, '_decode'):
            check = package_title.release_image_checker(pairs, [], {},
                {'CMAKE_CXX_COMPILER': shutil.which('g++')}, self.root, [copied])
            report = check.scan(copied, compiled=False)
        self.assertFalse(report['passed'], report)
        self.assertTrue(any(row['input'] == name and row['data_bytes_found'] for row in report['inputs']))
        self.assertEqual({row['name'] for row in check.identities()}, {'bios', 'disc'})

    def test_bios_run_is_refused(self):
        self.check_copy('bios', 80)

    def test_disc_program_run_is_refused(self):
        self.check_copy('disc', 32)

    def test_one_cartridge_keeps_the_existing_pair_and_checker(self):
        image = self.root / 'cartridge.bin'
        data = bytearray(self.data['disc'])
        data[0x100:0x104] = b'SEGA'
        image.write_bytes(data)
        code = self.root / 'disc.map'
        record = {'rom': str(image), 'code_map': str(code)}
        pairs = package_title.program_image_pairs(record)
        self.assertEqual(pairs, [(image, code)])
        with mock.patch.object(package_title.ReleaseImageCheck, '_decode'):
            check = package_title.release_image_checker(pairs, [], {}, {}, self.root, [])
        self.assertIs(type(check), package_title.ReleaseImageCheck)
        self.assertEqual(check.identities(), [{'name': image.name, 'sha256': hashlib.sha256(data).hexdigest()}])

    def test_development_source_overrides_are_refused(self):
        info = {'engine_root': str(self.root / 'engine'), 'companion_root': str(self.root / 'companion')}
        for key in ('SEGACD_APP_SOURCE_ROOT', 'GENESIS_RECOMP_ROOT', 'RECOMP_SHARED_CORE_ROOT'):
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, key):
                package_title.reject_source_overrides(info, {key: str(self.root / 'other-source')})
        package_title.reject_source_overrides(info, {
            'SEGACD_APP_SOURCE_ROOT': info['companion_root'], 'GENESIS_RECOMP_ROOT': info['engine_root'],
            'RECOMP_SHARED_CORE_ROOT': str(self.root / 'engine/external/shared-cores')})


if __name__ == "__main__":
    unittest.main()
