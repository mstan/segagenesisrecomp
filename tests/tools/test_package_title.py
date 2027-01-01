"""Package notices and accessories with a synthetic MSYS2 tree; no toolchain or game data is needed."""
from pathlib import Path
import hashlib
import json
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from unittest import mock
import zipfile

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tools"))

import package_title  # noqa: E402
from release.source_identity import _RELEASE_QUALITY  # noqa: E402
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


def msys_install(msys, name, version, base, licence, files):
    entry = msys / "var/lib/pacman/local" / (name + "-" + version)
    entry.mkdir(parents=True)
    (entry / "desc").write_text(f"%NAME%\n{name}\n\n%VERSION%\n{version}\n\n%BASE%\n{base}\n\n"
                                f"%URL%\nhttps://www.mingw-w64.org/\n\n%LICENSE%\n{licence}\n\n",
                                encoding="utf-8")
    listed = ["mingw64/", "mingw64/bin/"] + ["mingw64/" + f for f in files]
    (entry / "files").write_text("%FILES%\n" + "\n".join(listed) + "\n\n", encoding="utf-8")
    for relative in files:
        path = msys / "mingw64" / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(content("mingw64/" + relative))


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
        msys_install(self.msys, name, version, base, licence, files)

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

    def test_sdl3_dll_gets_its_package_notice(self):
        self.install("mingw-w64-x86_64-sdl3", "3.4.0-1", "mingw-w64-sdl3", "spdx:Zlib",
                     ["bin/SDL3.dll", "share/licenses/SDL3/LICENSE.txt"])
        (self.stage / "SDL3.dll").write_bytes(content("mingw64/bin/SDL3.dll"))
        components = {item["component"]: item["package"] for item in self.stage_notices()}
        self.assertEqual(components["SDL3.dll"], "mingw-w64-x86_64-sdl3")
        self.assertEqual(package_title.stage_sdl3_notice(self.stage, {"GENESIS_SDL_BACKEND": "SDL3"}),
                         "licenses/windows/SDL3/LICENSE.txt")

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


class SDL3NoticeTests(unittest.TestCase):
    """SDL3's licence text reaches the package whether the program links a shared or a static SDL3."""

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="genesis-package-sdl3-")
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name).resolve()
        self.stage = self.root / "stage"
        self.stage.mkdir()

    def write(self, relative, text):
        path = self.root / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")
        return path

    def notice(self, **cache):
        return package_title.stage_sdl3_notice(self.stage, {"GENESIS_SDL_BACKEND": "SDL3", **cache})

    def staged(self):
        return (self.stage / "licenses/SDL3.txt").read_text(encoding="utf-8")

    def test_sdl2_build_gets_nothing(self):
        source = self.write("sdl/LICENSE.txt", "SDL3 terms\n").parent
        for cache in ({}, {"GENESIS_SDL_BACKEND": "SDL2", "GENESIS_SDL3_BUILT_SOURCE_DIR": str(source)}):
            self.assertIsNone(package_title.stage_sdl3_notice(self.stage, cache))
        self.assertEqual(list(self.stage.iterdir()), [])

    def test_sdl3_built_from_source_uses_that_tree(self):
        source = self.write("sdl/LICENSE.txt", "SDL3 terms\n").parent
        self.write("usr/share/licenses/SDL3/LICENSE.txt", "another SDL3\n")
        installed = str(self.root / "usr/lib/cmake/SDL3")
        self.notice(GENESIS_SDL3_BUILT_SOURCE_DIR=str(source), SDL3_DIR=installed)
        self.assertEqual(self.staged(), "SDL3 terms\n")
        (source / "LICENSE.txt").unlink()
        with self.assertRaisesRegex(ValueError, "SDL3, but its licence text was not found.*LICENSE.txt"):
            self.notice(GENESIS_SDL3_BUILT_SOURCE_DIR=str(source), SDL3_DIR=installed)

    def test_installed_sdl3_uses_the_text_under_its_prefix(self):
        self.write("usr/share/licenses/SDL3/LICENSE.txt", "installed SDL3\n")
        for libdir in ("lib", "lib/x86_64-linux-gnu"):
            self.notice(GENESIS_SDL3_BUILT_SOURCE_DIR="", SDL3_DIR=str(self.root / "usr" / libdir / "cmake/SDL3"))
            self.assertEqual(self.staged(), "installed SDL3\n")
            (self.stage / "licenses/SDL3.txt").unlink()

    def test_runtime_notices_cover_a_shared_sdl3(self):
        installed = {"SDL3_DIR": str(self.root / "usr/lib/cmake/SDL3")}
        # A package list or description names SDL3 but carries no terms.
        self.write("stage/licenses/linux/sdl3.txt", "Name : sdl3\n")
        self.write("stage/licenses/windows/packages.tsv", "SDL3.dll\n")
        with self.assertRaisesRegex(ValueError, "licence text was not found"):
            self.notice(**installed)
        self.write("stage/licenses/linux/libsdl3-0.copyright", "terms\n")
        self.assertEqual(self.notice(**installed), "licenses/linux/libsdl3-0.copyright")

    def test_sdl3_without_any_text_stops_packaging(self):
        for cache in ({}, {"SDL3_DIR": "SDL3_DIR-NOTFOUND"}, {"SDL3_DIR": str(self.root / "usr/lib/cmake/SDL3")}):
            with self.assertRaisesRegex(ValueError, "licence text was not found"):
                self.notice(**cache)

    @unittest.skipUnless(shutil.which("cmake"), "needs cmake")
    def test_cmake_records_the_sdl3_it_builds(self):
        cmake = Path(__file__).resolve().parents[2] / "cmake/GenesisSDL.cmake"
        target = "add_library(sdl3_stub INTERFACE)\nadd_library(SDL3::SDL3 ALIAS sdl3_stub)\n"
        self.write("sdl/CMakeLists.txt", target)
        self.write("sdl/include/SDL3/SDL_version.h", "#define SDL_MAJOR_VERSION 3\n#define SDL_MINOR_VERSION 4\n"
                   "#define SDL_MICRO_VERSION 0\n")
        self.write("sdl/LICENSE.txt", "SDL3 terms\n")
        self.write("usr/lib/cmake/SDL3/SDL3Config.cmake", "add_library(SDL3::SDL3 INTERFACE IMPORTED)\n")
        self.write("usr/lib/cmake/SDL3/SDL3ConfigVersion.cmake", "set(PACKAGE_VERSION 3.4.0)\n"
                   "set(PACKAGE_VERSION_COMPATIBLE TRUE)\n")
        self.write("usr/share/licenses/SDL3/LICENSE.txt", "installed SDL3\n")
        self.write("project/CMakeLists.txt", "cmake_minimum_required(VERSION 3.19)\nproject(Synthetic LANGUAGES NONE)\n"
                   f'include("{cmake.as_posix()}")\ngenesisrecomp_find_sdl()\n')
        build = self.root / "build"

        def configure(*options):
            subprocess.run(["cmake", "-S", str(self.root / "project"), "-B", str(build),
                            "-DGENESIS_SDL_BACKEND=SDL3", *options], check=True, capture_output=True, text=True)
            return package_title.cmake_cache(build)
        cache = configure("-DCMAKE_DISABLE_FIND_PACKAGE_SDL3=ON",
                          "-DGENESIS_SDL3_SOURCE_DIR=" + (self.root / "sdl").as_posix())
        package_title.stage_sdl3_notice(self.stage, cache)
        self.assertEqual(self.staged(), "SDL3 terms\n")
        # The same build directory, now with an installed SDL3: the earlier source tree no longer counts.
        cache = configure("-DCMAKE_DISABLE_FIND_PACKAGE_SDL3=OFF",
                          "-DSDL3_DIR=" + (self.root / "usr/lib/cmake/SDL3").as_posix())
        package_title.stage_sdl3_notice(self.stage, cache)
        self.assertEqual(self.staged(), "installed SDL3\n")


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

    def staged(self, files):
        for name, data in files.items():
            (self.stage / name).write_bytes(data)
        inputs = package_title.original_inputs(package_title.program_image_pairs(self.record))
        return inputs, package_title.staged_refusals(package_title.scan_staged(self.stage, inputs, [self.root / 'private-tree']))

    def test_both_sega_cd_inputs_are_identified_from_their_records(self):
        inputs, refused = self.staged({})
        self.assertEqual([(i['name'], i['sha256']) for i in inputs],
                         [(n, hashlib.sha256(self.data[n]).hexdigest()) for n in ('bios', 'disc')])
        self.assertEqual(refused, [])

    def test_a_staged_copy_of_an_original_is_refused_whatever_its_name(self):
        _, refused = self.staged({'renamed.dat': self.data['bios'], 'other.png': self.data['disc']})
        self.assertEqual(refused, ['other.png is the original disc input', 'renamed.dat is the original bios input'])

    def test_an_image_file_type_is_refused(self):
        # .bin, .cue, .iso and similar are already refused by name when staged.
        _, refused = self.staged({'game.sgcd': b'converted', 'disk.img': b'image', 'Notes.md': b'# Markdown is fine'})
        self.assertEqual(refused, ['disk.img has a disc/cartridge image file type',
                                   'game.sgcd has a disc/cartridge image file type'])

    def test_pieces_of_an_original_are_not_scanned(self):
        _, refused = self.staged({'piece.dat': self.data['disc'][32:288]})
        self.assertEqual(refused, [])

    def test_a_machine_path_is_refused(self):
        _, refused = self.staged({'log.txt': str(self.root / 'private-tree' / 'x').encode()})
        self.assertEqual(len(refused), 1)
        self.assertIn('log.txt contains', refused[0])

    def test_one_cartridge_keeps_the_existing_pair(self):
        image = self.root / 'cartridge.bin'
        data = bytearray(self.data['disc'])
        data[0x100:0x104] = b'SEGA'
        image.write_bytes(data)
        code = self.root / 'disc.map'
        record = {'rom': str(image), 'code_map': str(code)}
        pairs = package_title.program_image_pairs(record)
        self.assertEqual(pairs, [(image, code)])
        self.assertEqual([(i['name'], i['sha256']) for i in package_title.original_inputs(pairs)],
                         [(image.name, hashlib.sha256(data).hexdigest())])

    def test_development_source_overrides_are_refused(self):
        info = {'engine_root': str(self.root / 'engine'), 'companion_root': str(self.root / 'companion')}
        for key in ('SEGACD_APP_SOURCE_ROOT', 'GENESIS_RECOMP_ROOT', 'RECOMP_SHARED_CORE_ROOT'):
            with self.subTest(key=key), self.assertRaisesRegex(ValueError, key):
                package_title.reject_source_overrides(info, {key: str(self.root / 'other-source')})
        package_title.reject_source_overrides(info, {
            'SEGACD_APP_SOURCE_ROOT': info['companion_root'], 'GENESIS_RECOMP_ROOT': info['engine_root'],
            'RECOMP_SHARED_CORE_ROOT': str(self.root / 'engine/external/shared-cores')})


ENGINE_NOTICES = (
    'tools/release/licenses/GCC-GPL-3.0.txt', 'tools/release/licenses/GCC-Runtime-Exception-3.1.txt',
    'runner/external/ymfm/LICENSE', 'runner/external/superzazu/LICENSE', 'runner/external/clowncommon/LICENCE.txt',
    'runner/external/minicoro/LICENSE', 'external/SDL2/LICENSE.txt', 'external/recomp-net/LICENSE',
    'external/rbengine/LICENSE', 'external/m68k-recomp-core/LICENSE', 'external/z80-recomp-core/LICENSE',
    'external/shared-cores/recomp-persistence-core/third_party/zlib/LICENSE',
    'tools/release/licenses/OFL-1.1.txt', 'tools/release/licenses/CC-BY-SA-4.0.txt')


def git(directory, *args):
    return subprocess.run(['git', '-c', 'user.name=Synthetic', '-c', 'user.email=synthetic@example.invalid',
                           '-c', 'core.autocrlf=false', '-c', 'advice.addEmbeddedRepo=false', '-C', str(directory),
                           *args], check=True, capture_output=True, text=True).stdout.strip()


def repository(directory, files, origin):
    for relative, data in files.items():
        path = directory / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data if isinstance(data, bytes) else data.encode('utf-8'))
    git(directory, 'init', '-q')
    git(directory, 'config', 'core.autocrlf', 'false')
    git(directory, 'remote', 'add', 'origin', 'https://github.com/mstan/' + origin + '.git')
    git(directory, 'add', '-A')
    git(directory, 'commit', '-q', '-m', 'synthetic')
    return git(directory, 'rev-parse', 'HEAD')


@unittest.skipUnless(shutil.which('git') and shutil.which('cmake') and shutil.which('g++'),
                     'needs git, cmake and a host C++ compiler')
def pe_image(sections, *, symbols=0, strings=b'', tail=b''):
    """A minimal PE: DOS header, COFF header, section table, section data, COFF symbols, then tail."""
    table = 64 + 24
    at = table + 40 * len(sections)
    rows, body = b'', b''
    for size in sections:
        rows += b'.s'.ljust(8, b'\0') + struct.pack('<IIII', size, 0, size, at + len(body)) + bytes(16)
        body += b'\xcc' * size
    symbols_at = at + len(body) if symbols else 0
    coff = struct.pack('<HHIIIHH', 0x8664, len(sections), 0, symbols_at, symbols, 0, 0)
    dos = b'MZ' + bytes(0x3A) + struct.pack('<I', 64)
    image = dos + b'PE\0\0' + coff + rows + body
    if symbols:
        image += bytes(18 * symbols) + struct.pack('<I', 4 + len(strings)) + strings
    return image + tail


def frozen_archive(members, library='python312.dll'):
    """A PyInstaller-style CArchive: member data, table of contents, cookie."""
    data, toc = b'', b''
    for name, payload in members:
        raw = name.encode() + b'\0'
        raw += bytes(-(package_title.PYINSTALLER_ROW.size + len(raw)) % 16)
        toc += package_title.PYINSTALLER_ROW.pack(package_title.PYINSTALLER_ROW.size + len(raw), len(data),
                                                  len(payload), len(payload), 0, b'b') + raw
        data += payload
    length = len(data) + len(toc) + package_title.PYINSTALLER_COOKIE.size
    return data + toc + package_title.PYINSTALLER_COOKIE.pack(package_title.PYINSTALLER_MAGIC, length, len(data),
                                                              len(toc), 312, library.encode())


class DeveloperBoundaryTests(unittest.TestCase):
    """Player packages refuse development options, ring/listener text and symbols."""

    def setUp(self):
        temp = tempfile.TemporaryDirectory(prefix='genesis-boundary-check-')
        self.addCleanup(temp.cleanup)
        self.program = Path(temp.name) / 'Game.exe'
        self.program.write_bytes(b'MZ synthetic player program')
        self.cache = {'CMAKE_NM': sys.executable}

    def inspect(self, symbols='0000 T _main\n', status=0):
        listing = mock.MagicMock()
        listing.__enter__.return_value = listing
        listing.stdout = iter(symbols.splitlines(keepends=True))
        listing.wait.return_value = status
        with mock.patch.object(package_title.subprocess, 'Popen', return_value=listing):
            package_title.reject_developer_runtime([self.program], self.cache)

    def test_clean_program_passes(self):
        self.inspect()

    def test_development_options_are_refused(self):
        self.cache['GEN_ENABLE_TRACE'] = 'ON'
        with self.assertRaisesRegex(ValueError, 'development option: GEN_ENABLE_TRACE'):
            self.inspect()

    def test_missing_nm_is_refused(self):
        self.cache['CMAKE_NM'] = str(self.program.parent / 'missing-nm.exe')
        with self.assertRaisesRegex(ValueError, 'requires the build toolchain nm'):
            self.inspect()

    def test_listener_text_is_refused(self):
        self.program.write_bytes(b'MZ [owner_review] Listening on ')
        with self.assertRaisesRegex(ValueError, 'bus history or listener remains'):
            self.inspect()

    def test_ring_symbols_are_refused(self):
        with self.assertRaisesRegex(ValueError, 'development symbols remain: bus_ring_push, s_bus_ring'):
            self.inspect('0000 T _bus_ring_push\n0000 b s_bus_ring.lto_priv.0\n')

    def test_unreadable_symbols_are_refused(self):
        with self.assertRaisesRegex(ValueError, 'Cannot inspect native symbols'):
            self.inspect(status=1)


class HelperIntegrityTests(unittest.TestCase):
    """Programs carrying appended data are never stripped and must survive staging intact."""

    def setUp(self):
        temp = tempfile.TemporaryDirectory(prefix='genesis-helper-check-')
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        self.platform = 'windows' if sys.platform == 'win32' else 'linux'
        self.suffix = '.exe' if self.platform == 'windows' else ''

    def write(self, name, data):
        path = self.root / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)
        return path

    def test_sections_and_coff_symbols_are_not_appended_data(self):
        self.assertEqual(package_title.pe_appended_bytes(self.write('a.exe', pe_image([512, 64]))), 0)
        image = pe_image([512], symbols=3, strings=b'.debug_info\0')
        self.assertEqual(package_title.pe_appended_bytes(self.write('b.exe', image)), 0)

    def test_appended_data_is_measured(self):
        image = pe_image([512], symbols=2, strings=b'x\0', tail=b'A' * 77)
        self.assertEqual(package_title.pe_appended_bytes(self.write('c.exe', image)), 77)

    def test_unreadable_images_are_refused(self):
        for name, data in (('d.dll', b'MZ synthetic'), ('e.dll', pe_image([512])[:300])):
            with self.assertRaisesRegex(ValueError, 'not a readable PE image'):
                package_title.pe_appended_bytes(self.write(name, data))

    def test_strip_leaves_programs_with_appended_data_untouched(self):
        stage = self.root / 'stage'
        self.write('stage/Game.exe', pe_image([512]))
        self.write('stage/Importer.exe', pe_image([512], tail=frozen_archive([('python312.dll', b'p')])))
        with mock.patch.object(package_title.subprocess, 'run') as run:
            kept = package_title.strip_natives(stage, {'CMAKE_STRIP': sys.executable})
        self.assertEqual(kept, ['Importer.exe'])
        self.assertEqual([call.args[0][-1] for call in run.call_args_list], [str(stage / 'Game.exe')])

    def test_archive_walk(self):
        image = pe_image([512], tail=frozen_archive([('python312.dll', b'p' * 40), ('entry', b'e' * 9)]))
        self.assertEqual(package_title.verify_pyinstaller_archive(self.write('f.exe', image)), 2)
        with self.assertRaisesRegex(ValueError, 'archive is missing'):
            package_title.verify_pyinstaller_archive(self.write('g.exe', pe_image([512])))
        with self.assertRaisesRegex(ValueError, 'lacks python312.dll'):
            package_title.verify_pyinstaller_archive(
                self.write('h.exe', pe_image([512], tail=frozen_archive([('entry', b'e')]))))
        cut = image[:600] + image[-package_title.PYINSTALLER_COOKIE.size:]
        with self.assertRaisesRegex(ValueError, 'truncated|invalid member'):
            package_title.verify_pyinstaller_archive(self.write('i.exe', cut))

    def helper(self, *, self_check=None, staged=None):
        built = pe_image([512], tail=frozen_archive([('python312.dll', b'p' * 40)]))
        stage = self.root / 'stage'
        self.write('stage/Importer' + self.suffix, built if staged is None else staged)
        spec = {'name': 'Importer', 'entrypoint': 'tools/entry.py'}
        if self_check:
            spec['self_check'] = self_check
        title = {'distribution': {'python_tools': [spec]}}
        artifact = {'name': 'Importer', 'sha256': hashlib.sha256(built).hexdigest()}
        return stage, title, artifact

    def test_helpers_must_match_the_frozen_build_output(self):
        stage, title, artifact = self.helper()
        detail = package_title.verify_helpers(stage, {}, [artifact], title, self.platform, self.root / 'work')
        self.assertEqual(detail, 'Importer' + self.suffix + ' 1 archive members')
        stripped = pe_image([512])
        stage, title, artifact = self.helper(staged=stripped)
        with self.assertRaisesRegex(ValueError, 'differs from the frozen build output'):
            package_title.verify_helpers(stage, {}, [artifact], title, self.platform, self.root / 'work')

    def test_declared_self_check_runs_and_must_pass(self):
        stage, title, artifact = self.helper(self_check=['--help'])
        answer = subprocess.CompletedProcess([], 0, b'usage: importer', b'')
        with mock.patch.object(package_title.subprocess, 'run', return_value=answer) as run:
            detail = package_title.verify_helpers(stage, {}, [artifact], title, self.platform, self.root / 'work')
        self.assertEqual(run.call_args.args[0], [str(stage / ('Importer' + self.suffix)), '--help'])
        self.assertTrue(detail.endswith('self-check --help passed'), detail)
        with mock.patch.object(package_title.subprocess, 'run',
                               return_value=subprocess.CompletedProcess([], 1, b'', b'Could not load archive')):
            with self.assertRaisesRegex(ValueError, 'self-check --help exited 1'):
                package_title.verify_helpers(stage, {}, [artifact], title, self.platform, self.root / 'work')

    def test_self_check_field_must_list_arguments(self):
        for value, ok in ((['--help'], True), ([], False), (['--help', ''], False), ('--help', False)):
            title = {'format': 1, 'programs': [{'target': 'Game', 'name': 'Game', 'cover': 'c.png'}],
                     'distribution': {'python_tools': [{'name': 'Importer', 'entrypoint': 'e.py',
                                                        'self_check': value}]}}
            errors = package_title.title_field_errors(title, Path('title.json'), 'windows', [])
            self.assertEqual(not any('self_check' in error for error in errors), ok, (value, errors))


class CheckOnlyTests(unittest.TestCase):
    """A synthetic Sega CD-style title through the real packaging sequence; no game data."""

    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix='genesis-package-check-')
        self.addCleanup(self.temp.cleanup)
        self.root = root = Path(self.temp.name).resolve()
        tool = root / 'tool'
        script = Path(__file__).resolve().parents[2] / 'cmake/GenesisRequireRelease.cmake'
        repository(tool, {'cmake/GenesisRequireRelease.cmake': script.read_bytes()}, 'SyntheticPackagingTool')
        title = self.title = root / 'title'
        engine_files = {relative: 'Synthetic notice ' + relative + '\n' for relative in ENGINE_NOTICES}
        engine_files['THIRD-PARTY-LICENSES.md'] = 'Synthetic third-party list\n'
        engine_files['runner/external/minicoro/minicoro.h'] = (
            '/* minicoro\n Copyright (C) 2004-2016 Mike Pall. Synthetic LuaCoco notice.\n*/\n')
        self.engine_commit = repository(title / 'engine', engine_files, 'segagenesisrecomp')
        mit = '/*\nSynthetic\nALTERNATIVE A - MIT License\nSynthetic terms\n*/\n'
        self.ui_commit = repository(title / 'ui', {
            'assets/common/fonts/Synthetic.ttf': b'synthetic font', 'assets/common/img/ui.png': b'synthetic image',
            'assets/consoles/genesis/img/console.png': b'synthetic console', 'LICENSE': 'Synthetic UI licence\n',
            'src/third_party/imgui/LICENSE.txt': 'Synthetic ImGui licence\n',
            'src/third_party/stb_image.h': mit, 'src/third_party/stb_image_write.h': mit,
            'src/third_party/stb_truetype.h': mit,
            'src/third_party/tinyfiledialogs.c': '/* synthetic tinyfiledialogs notice */\nint x;\n'}, 'recomp-ui')
        self.manifest = {'format': 1, 'programs': [{'target': 'Game', 'name': 'Synthetic Game',
                                                    'cover': 'cover.png', 'machine': 'segacd'}],
                         'distribution': {'resources': [{'source': 'notices/extra.txt',
                                                         'destination': 'licenses/extra.txt'}]}}
        self.title_files = {'title.json': json.dumps(self.manifest), 'cover.png': b'synthetic cover',
                            'LICENSE.md': 'PolyForm Noncommercial License 1.0.0\n',
                            'notices/extra.txt': 'Synthetic extra notice\n'}
        self.inputs = root / 'inputs'
        self.inputs.mkdir()
        self.originals = {}
        pairs = []
        for name in ('bios', 'disc'):
            # The disc is an SGCD container (header, one track entry, 7 raw sectors);
            # move.w #imm,d0 instructions fill 32-64 and, on the disc, 8192-12352.
            size = 4096 if name == 'bios' else 128 + 7 * 2352
            data = bytearray(hashlib.shake_256(('check ' + name).encode()).digest(size))
            spans = [(32, 64)] + ([(8192, 12352)] if name == 'disc' else [])
            for start, end in spans:
                for at in range(start, end, 4):
                    data[at:at+4] = bytes.fromhex('303c') + hashlib.shake_256(b'%d' % at).digest(2)
            if name == 'disc':
                from segacd.disc_image import ENTRY, HEADER, MAGIC
                payload = bytes(data[128:])
                data[:128] = HEADER.pack(MAGIC, 1, 128, 2352, 1, -150, -143, 128, len(payload),
                                         hashlib.sha256(payload).digest(), bytes(16)) + \
                    ENTRY.pack(1, 1, -150, -150, -143, bytes(12))
            image = self.inputs / (name + '.img')
            image.write_bytes(data)
            code = self.inputs / (name + '.map')
            code.write_text(f'# Genesis decoded instruction bytes v1; original_size={size}\n' +
                            ''.join(f'rom {at:06X} {data[at:at+4].hex()}\n'
                                    for start, end in spans for at in range(start, end, 4)))
            item = self.inputs / (name + '-input.json')
            item.write_text(json.dumps({'format': 1, 'kind': 'segacd-original-instructions', 'image': str(image),
                'size': len(data), 'sha256': hashlib.sha256(data).hexdigest(), 'name': name,
                'maps': [{'image': str(image), 'map': str(code), 'sha256': hashlib.sha256(data).hexdigest(),
                          'decoder': 'synthetic-decoder',
                          'segments': [{'input_offset': 0, 'image_offset': 0, 'bytes': len(data)}]}]}))
            pairs.append({'image': str(image), 'map': str(item)})
            self.originals[name] = bytes(data)
        self.input_manifest = self.inputs / 'original-inputs.json'
        self.input_manifest.write_text(json.dumps({'format': 1, 'kind': 'segacd-release-inputs', 'inputs': pairs}))
        self.msys = root / 'msys'
        msys_install(self.msys, *(('mingw-w64-x86_64-crt-git',) + PACKAGES['mingw-w64-x86_64-crt-git']))
        msys_install(self.msys, *(('mingw-w64-x86_64-gcc',) + PACKAGES['mingw-w64-x86_64-gcc']))
        self.tool = tool
        self.remote = {}

    def make(self, *, manifest=None, extra_title_files=None, planted=b'', cache=''):
        files = dict(self.title_files)
        if manifest is not None:
            files['title.json'] = json.dumps(manifest)
        files.update(extra_title_files or {})
        source_commit = repository(self.title, files, 'SyntheticTitle')
        for path in (self.title, self.title / 'engine', self.title / 'ui', self.tool):
            branch = git(path, 'symbolic-ref', '--short', 'HEAD')
            self.remote[git(path, 'remote', 'get-url', 'origin')] = (branch, git(path, 'rev-parse', 'HEAD'))
        build = self.build = self.root / 'build'
        (build / 'runtime').mkdir(parents=True)
        executable = build / 'runtime/Game.exe'
        executable.write_bytes(b'MZ synthetic\0' + _RELEASE_QUALITY + source_commit[:10].encode() + b'\0' + self.engine_commit[:10].encode() + b'\0' +
            hashlib.shake_256(b'synthetic code').digest(2048) + planted)
        (build / 'CMakeCache.txt').write_text(
            'GENESIS_BUILD_PROFILE:STRING=release\nGENESIS_DEBUG_RINGS:BOOL=OFF\n'
            'GENESIS_EXECUTION_PROFILE:STRING=hle\nCMAKE_BUILD_TYPE:STRING=Release\n'
            f'CMAKE_CXX_COMPILER:FILEPATH={shutil.which("g++")}\n'
            f'CMAKE_C_COMPILER:FILEPATH={self.msys / "mingw64/bin/gcc.exe"}\n' + cache, encoding='utf-8')
        (build / 'genesis-title-build.json').write_text(json.dumps({
            'format': 1, 'programs': [{'target': 'Game', 'executable': str(executable), 'decoder': '',
                                       'code_map': str(self.input_manifest),
                                       'rom': str(self.inputs / 'disc.img')}],
            'title_manifest': str(self.title / 'title.json'), 'system': 'Windows', 'configuration': 'Release',
            'profile': 'release', 'version': '0.0.1',
            'source_root': str(self.title), 'source_commit': source_commit,
            'engine_root': str(self.title / 'engine'), 'engine_commit': self.engine_commit,
            'ui_root': str(self.title / 'ui'), 'ui_commit': self.ui_commit}), encoding='utf-8')

    def run_tool(self, *extra, appended=lambda path: 0, strip=None):
        argv = ['package_title.py', '--title', str(self.title / 'title.json'), '--build-dir', str(self.build),
                '--platform', 'windows', *extra]
        with mock.patch.object(sys, 'argv', argv), mock.patch.object(package_title, 'ENGINE', self.tool), \
                mock.patch('release.source_identity.remote_default', lambda url: self.remote[url]), \
                mock.patch.object(package_title, 'windows_closure'), \
                mock.patch.object(package_title, 'reject_developer_runtime'), \
                mock.patch.object(package_title, 'pe_appended_bytes', appended), \
                mock.patch.object(package_title, 'strip_natives', side_effect=strip, return_value=[]), \
\
                mock.patch('sys.stdout', new=__import__('io').StringIO()):
            return package_title.main()

    def check(self, *extra, **options):
        report = self.root / 'reports/check.json'
        status = self.run_tool('--check-only', '--report', str(report), *extra, **options)
        return status, json.loads(report.read_text(encoding='utf-8'))

    def assert_nothing_left(self):
        self.assertEqual([p.name for p in (self.build / 'package-work').iterdir()], [])
        self.assertFalse((self.build / 'package-reports').exists())
        self.assertFalse((self.build / 'package-tools').exists())
        self.assertFalse(any(self.root.glob('**/*.zip')))

    def test_clean_title_passes_and_packages(self):
        self.make()
        status, report = self.check()
        self.assertEqual((status, report['failures'], report['refused_until_merged']), (0, [], []), report)
        self.assertEqual(report['source_record']['programs'][0]['name'], 'Synthetic Game')
        checked = {row['check'] for row in report['checks'] if row['status'] == 'passed'}
        self.assertTrue({'appended-data', 'strip', 'helper-integrity'} <= checked, checked)
        self.assert_nothing_left()
        output = self.root / 'out/Game.zip'
        self.assertEqual(self.run_tool('--output', str(output)), 0)
        with zipfile.ZipFile(output) as archive:
            names = set(archive.namelist())
        self.assertTrue({'Game.exe', 'SOURCE.json', 'licenses/extra.txt', 'README.txt'} <= names, names)

    def test_a_static_sdl3_ships_its_licence_or_stops_the_package(self):
        source = self.root / 'sdl3-src'
        source.mkdir()
        self.make(cache=f'GENESIS_SDL_BACKEND:STRING=SDL3\nGENESIS_SDL3_BUILT_SOURCE_DIR:INTERNAL={source}\n')
        status, report = self.check()
        self.assertEqual(status, package_title.CHECK_FAILED)
        self.assertEqual([row['check'] for row in report['failures']], ['sdl3-notice'])
        with self.assertRaisesRegex(ValueError, 'uses SDL3, but its licence text was not found'):
            self.run_tool('--output', str(self.root / 'out/Game.zip'))
        (source / 'LICENSE.txt').write_text('Synthetic SDL3 terms\n', encoding='utf-8')
        output = self.root / 'out/Game.zip'
        self.assertEqual(self.run_tool('--output', str(output)), 0)
        with zipfile.ZipFile(output) as archive:
            self.assertEqual(archive.read('licenses/SDL3.txt').split(), b'Synthetic SDL3 terms'.split())

    def test_three_independent_defects_are_all_reported(self):
        # Three unrelated defects: a missing title field, a bundled DLL with
        # no licence notice, and a copy of the original BIOS under another name.
        manifest = json.loads(json.dumps(self.manifest))
        del manifest['programs'][0]['name']
        manifest['distribution']['resources'] += [{'source': 'runtime/unknown.dll', 'destination': 'unknown.dll'},
                                                  {'source': 'extras/data.dat', 'destination': 'data.dat'}]
        self.make(manifest=manifest, extra_title_files={'runtime/unknown.dll': b'unattributed runtime',
                                                        'extras/data.dat': self.originals['bios']})
        status, report = self.check()
        self.assertEqual(status, package_title.CHECK_FAILED)
        failures = {(row['check'], row['status']): row for row in report['failures']}
        self.assertIn('missing required field "name"', failures[('title-fields', 'failed')]['detail'])
        self.assertIn('title.json', failures[('title-fields', 'failed')]['detail'])
        self.assertIn('unknown.dll', failures[('runtime-notices', 'failed')]['detail'])
        self.assertEqual(failures[('package-scan', 'failed')]['detail'], 'data.dat is the original bios input')
        self.assertEqual(failures[('readme', 'blocked')]['detail'][:8], 'not run:')
        self.assert_nothing_left()
        with self.assertRaisesRegex(ValueError, 'missing required field "name"'):
            self.run_tool('--output', str(self.root / 'out/Game.zip'))

    def test_unmerged_commits_are_listed_and_a_package_run_still_refuses_them(self):
        self.make()
        url = 'https://github.com/mstan/SyntheticTitle.git'
        branch, head = self.remote[url]
        self.remote[url] = (branch, git(self.title / 'engine', 'rev-parse', 'HEAD'))
        status, report = self.check()
        self.assertEqual((status, report['failures']), (0, []))
        self.assertEqual([(u['repository'], u['commit']) for u in report['refused_until_merged']],
                         [('mstan/SyntheticTitle', head)])
        with self.assertRaisesRegex(ValueError, 'not proven on current'):
            self.run_tool('--output', str(self.root / 'out/Game.zip'))
        self.assertFalse((self.root / 'out/Game.zip').exists())

    def test_a_pull_request_branch_checkout_is_listed_and_still_refused(self):
        self.make()
        git(self.title, 'checkout', '-q', '-b', 'topic')
        status, report = self.check()
        self.assertEqual((status, report['failures']), (0, []))
        self.assertEqual([u['reason'] for u in report['refused_until_merged']],
                         ['checked out on branch topic; package from ' + self.remote[
                             git(self.title, 'remote', 'get-url', 'origin')][0] + ' or its exact detached commit'])
        with self.assertRaisesRegex(ValueError, 'check out .*exact detached commit'):
            self.run_tool('--output', str(self.root / 'out/Game.zip'))

    def test_a_program_whose_appended_data_changes_is_refused(self):
        self.make()

        def rewrite(stage, cache):
            with (stage / 'Game.exe').open('ab') as stream:
                stream.write(b'changed')
            return []
        appended = lambda path: 16 if path.name == 'Game.exe' else 0
        status, report = self.check(appended=appended, strip=rewrite)
        self.assertEqual(status, package_title.CHECK_FAILED)
        self.assertEqual([(row['check'], row['detail']) for row in report['failures']],
                         [('helper-integrity', 'Game.exe: its appended data changed while staging')])
        with self.assertRaisesRegex(ValueError, 'appended data changed'):
            self.run_tool('--output', str(self.root / 'out/Game.zip'), appended=appended, strip=rewrite)

    def test_a_scratch_outside_the_build_leaves_nothing(self):
        self.make(planted=self.originals['disc'][1000:1064])
        scratch = self.root / 'fast-disk'
        status, report = self.check('--scratch', str(scratch))
        self.assertEqual((status, report['failures']), (0, []), report)
        self.assertEqual(list((scratch / 'package-work').iterdir()), [])
        self.assertFalse((self.build / 'package-work').exists())


if __name__ == "__main__":
    unittest.main()
