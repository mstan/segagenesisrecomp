"""Package notices and accessories with a synthetic MSYS2 tree; no toolchain or game data is needed."""
from pathlib import Path
import hashlib
import json
import shutil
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

    def make(self, *, manifest=None, extra_title_files=None, planted=b''):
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
            f'CMAKE_C_COMPILER:FILEPATH={self.msys / "mingw64/bin/gcc.exe"}\n', encoding='utf-8')
        (build / 'genesis-title-build.json').write_text(json.dumps({
            'format': 1, 'programs': [{'target': 'Game', 'executable': str(executable), 'decoder': '',
                                       'code_map': str(self.input_manifest),
                                       'rom': str(self.inputs / 'disc.img')}],
            'title_manifest': str(self.title / 'title.json'), 'system': 'Windows', 'configuration': 'Release',
            'profile': 'release', 'version': '0.0.1',
            'source_root': str(self.title), 'source_commit': source_commit,
            'engine_root': str(self.title / 'engine'), 'engine_commit': self.engine_commit,
            'ui_root': str(self.title / 'ui'), 'ui_commit': self.ui_commit}), encoding='utf-8')

    def run_tool(self, *extra):
        argv = ['package_title.py', '--title', str(self.title / 'title.json'), '--build-dir', str(self.build),
                '--platform', 'windows', *extra]
        with mock.patch.object(sys, 'argv', argv), mock.patch.object(package_title, 'ENGINE', self.tool), \
                mock.patch('release.source_identity.remote_default', lambda url: self.remote[url]), \
                mock.patch.object(package_title, 'windows_closure'), \
                mock.patch.object(package_title, 'strip_natives'), \
                mock.patch.object(package_title.ReleaseImageCheck, '_decode'), \
                mock.patch('sys.stdout', new=__import__('io').StringIO()):
            return package_title.main()

    def check(self, *extra):
        report = self.root / 'reports/check.json'
        status = self.run_tool('--check-only', '--report', str(report), *extra)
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
        self.assert_nothing_left()
        output = self.root / 'out/Game.zip'
        self.assertEqual(self.run_tool('--output', str(output)), 0)
        with zipfile.ZipFile(output) as archive:
            names = set(archive.namelist())
        self.assertTrue({'Game.exe', 'SOURCE.json', 'licenses/extra.txt', 'README.txt'} <= names, names)

    def test_three_independent_defects_are_all_reported(self):
        # Three unrelated defects: a missing title field, a bundled DLL with
        # no licence notice, and 64 original disc bytes inside the program.
        manifest = json.loads(json.dumps(self.manifest))
        del manifest['programs'][0]['name']
        manifest['distribution']['resources'].append({'source': 'runtime/unknown.dll', 'destination': 'unknown.dll'})
        self.make(manifest=manifest, extra_title_files={'runtime/unknown.dll': b'unattributed runtime'},
                  planted=self.originals['disc'][1000:1064])
        status, report = self.check()
        self.assertEqual(status, package_title.CHECK_FAILED)
        failures = {(row['check'], row['status']): row for row in report['failures']}
        self.assertIn('missing required field "name"', failures[('title-fields', 'failed')]['detail'])
        self.assertIn('title.json', failures[('title-fields', 'failed')]['detail'])
        self.assertIn('unknown.dll', failures[('runtime-notices', 'failed')]['detail'])
        self.assertEqual(failures[('original-bytes', 'failed')]['item'], 'Game.exe')
        self.assertEqual(failures[('original-bytes', 'failed')]['detail'],
                         'disc native 1000-1063 (64 bytes) original-content: '
                         'not an identity record, guard words or a reviewed exception')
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

    def exceptions(self, *entries):
        return {'release-exceptions.json': json.dumps({'format': 1, 'kind': 'release-exceptions', 'entries': [
            {'file': name, 'length': len(data), 'sha256': hashlib.sha256(data).hexdigest(), 'reason': reason}
            for name, data, reason in entries]}, indent=2)}

    def planted(self, *slices):
        # Original slices separated by synthetic bytes, so each is its own range.
        return b''.join(piece + hashlib.shake_256(b'gap %d' % index).digest(24) for index, piece in enumerate(slices))

    def classes(self, report):
        return sorted((item['input'], item['start'], item['length'], item['class'], item['failed'])
                      for item in report['original_bytes'])

    def test_identity_guard_and_reviewed_ranges_are_reported_and_pass(self):
        disc, bios = self.originals['disc'], self.originals['bios']
        self.make(extra_title_files=self.exceptions(('Game.exe', bios[2000:2032], 'Synthetic reviewed signature')),
                  planted=self.planted(disc[44:80], disc[8200:8240], bios[2000:2032]))
        status, report = self.check()
        self.assertEqual((status, report['failures'], report['refused_until_merged']), (0, [], []), report)
        self.assertEqual(self.classes(report), [('bios', 2000, 32, 'reviewed', False),
                                                ('disc', 44, 36, 'identity', False),
                                                ('disc', 8200, 40, 'guard', False)])
        identity = next(item for item in report['original_bytes'] if item['class'] == 'identity')
        self.assertEqual(identity['reason'], 'container identity record: payload_bytes, payload_sha256')
        reviewed = next(item for item in report['original_bytes'] if item['class'] == 'reviewed')
        self.assertEqual((reviewed['hex'], reviewed['reason']), (bios[2000:2032].hex(), 'Synthetic reviewed signature'))
        classes = report['original_byte_classes']
        self.assertEqual({k: v['ranges'] for k, v in classes['classes'].items()},
                         {'identity': 1, 'guard': 1, 'reviewed': 1, 'original-content': 0})
        self.assertEqual(classes['exempted_bytes'], {'Game.exe': 108})
        self.assert_nothing_left()
        output = self.root / 'out/Game.zip'
        self.assertEqual(self.run_tool('--output', str(output)), 0)
        audit = json.loads((self.build / 'package-reports/Game.zip.audit.json').read_text(encoding='utf-8'))
        self.assertEqual(sorted((i['class'], i['length']) for row in audit for i in row['ranges']),
                         [('guard', 40), ('identity', 36), ('reviewed', 32)])

    def test_a_4_kib_slice_of_guard_words_still_fails(self):
        self.make(planted=self.originals['disc'][8192:12288])
        status, report = self.check()
        self.assertEqual(status, package_title.CHECK_FAILED)
        self.assertEqual(self.classes(report), [('disc', 8192, 4096, 'guard', True)])
        self.assertEqual([(row['check'], row['item']) for row in report['failures']], [('original-bytes', 'Game.exe')])
        self.assertIn('refused: 4096 bytes is over the 64-byte bound', report['failures'][0]['detail'])
        with self.assertRaisesRegex(ValueError, 'over the 64-byte bound'):
            self.run_tool('--output', str(self.root / 'out/Game.zip'))

    def test_a_reviewed_entry_matches_only_its_exact_bytes(self):
        bios = self.originals['bios']
        changed = bytearray(bios[2000:2032])
        changed[17] ^= 1
        self.make(extra_title_files=self.exceptions(('Game.exe', bytes(changed), 'One byte differs')),
                  planted=self.planted(bios[2000:2032]))
        status, report = self.check()
        self.assertEqual(status, package_title.CHECK_FAILED)
        self.assertEqual(self.classes(report), [('bios', 2000, 32, 'original-content', True)])
        with self.assertRaisesRegex(ValueError, 'original-content'):
            self.run_tool('--output', str(self.root / 'out/Game.zip'))

    def test_without_an_exceptions_file_original_bytes_fail_as_before(self):
        bios = self.originals['bios']
        self.make(planted=self.planted(bios[2000:2032]))
        status, report = self.check()
        self.assertEqual(status, package_title.CHECK_FAILED)
        self.assertEqual(self.classes(report), [('bios', 2000, 32, 'original-content', True)])
        self.assertEqual([row['check'] for row in report['failures']], ['original-bytes'])
        self.assertIn('release-exceptions', {row['check'] for row in report['checks'] if row['status'] == 'passed'})

    def test_an_oversized_reviewed_entry_is_refused(self):
        bios = self.originals['bios']
        self.make(extra_title_files=self.exceptions(('Game.exe', bios[2000:2065], 'Too long')),
                  planted=self.planted(bios[2000:2065]))
        status, report = self.check()
        failures = {row['check']: row['detail'] for row in report['failures']}
        self.assertEqual(status, package_title.CHECK_FAILED)
        self.assertIn('refused, 65 bytes is over the 64-byte bound', failures['release-exceptions'])
        self.assertIn('original-bytes', failures)
        with self.assertRaisesRegex(ValueError, 'over the 64-byte bound'):
            self.run_tool('--output', str(self.root / 'out/Game.zip'))

    def test_a_malformed_exceptions_file_fails(self):
        self.make(extra_title_files={'release-exceptions.json': '{"format": 1, "kind": "release-exceptions"'})
        status, report = self.check()
        self.assertEqual(status, package_title.CHECK_FAILED)
        self.assertEqual([(row['check'], row['detail'][:43]) for row in report['failures']],
                         [('release-exceptions', 'release-exceptions.json is not valid JSON: ')])
        with self.assertRaisesRegex(ValueError, 'not valid JSON'):
            self.run_tool('--output', str(self.root / 'out/Game.zip'))

    def later_commit(self, files, *, branch=None, orphan=False):
        """A title commit after the build; the checkout returns to the built commit, detached."""
        built = git(self.title, 'rev-parse', 'HEAD')
        if orphan:
            git(self.title, 'checkout', '-q', '--orphan', 'unrelated')
            git(self.title, 'read-tree', '--empty')
        elif branch:
            git(self.title, 'checkout', '-q', '-b', branch)
        for relative, data in files.items():
            path = self.title / relative
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(data if isinstance(data, bytes) else data.encode('utf-8'))
            git(self.title, 'add', relative)
        git(self.title, 'commit', '-q', '-m', 'later')
        commit = git(self.title, 'rev-parse', 'HEAD')
        git(self.title, 'checkout', '-q', '-f', '--detach', built)
        git(self.title, 'clean', '-q', '-fdx')
        return built, commit

    def publish_default(self, commit):
        url = git(self.title, 'remote', 'get-url', 'origin')
        self.remote[url] = (self.remote[url][0], commit)

    def reviewed_bios(self, reason='Reviewed after the build'):
        return self.exceptions(('Game.exe', self.originals['bios'][2000:2032], reason))

    def test_exceptions_from_an_unmerged_title_commit_are_listed_until_merged(self):
        self.make(planted=self.planted(self.originals['bios'][2000:2032]))
        branch = self.remote[git(self.title, 'remote', 'get-url', 'origin')][0]
        built, pending = self.later_commit(self.reviewed_bios(), branch='exceptions')
        status, report = self.check('--exceptions-commit', pending)
        self.assertEqual((status, report['failures']), (0, []), report)
        self.assertEqual(self.classes(report), [('bios', 2000, 32, 'reviewed', False)])
        [item] = report['refused_until_merged']
        self.assertEqual((item['commit'], item['reason']),
                         (pending, f'release-exceptions.json read from this commit: not yet in {branch}'))
        with self.assertRaisesRegex(ValueError, 'not proven on current'):
            self.run_tool('--output', str(self.root / 'out/Game.zip'), '--exceptions-commit', pending)
        self.assertFalse((self.root / 'out/Game.zip').exists())

    def test_a_package_run_reads_exceptions_from_a_later_default_commit(self):
        self.make(planted=self.planted(self.originals['bios'][2000:2032]))
        files = dict(self.reviewed_bios())
        files['docs/REVIEW.md'] = 'Why the entry is not an asset' + chr(10)
        built, later = self.later_commit(files)
        self.publish_default(later)
        output = self.root / 'out/Game.zip'
        with self.assertRaisesRegex(ValueError, 'original-content'):
            self.run_tool('--output', str(output))
        self.assertEqual(self.run_tool('--output', str(output), '--exceptions-commit', later), 0)
        with zipfile.ZipFile(output) as archive:
            record = json.loads(archive.read('SOURCE.json'))
        self.assertEqual(record['release_exceptions'], {
            'file': 'release-exceptions.json', 'commit': later, 'build_title_commit': built,
            'changed_since_build': ['docs/REVIEW.md', 'release-exceptions.json']})
        self.assertEqual(record['source']['commit'], built)

    def test_a_package_run_refuses_exceptions_not_descended_from_the_build(self):
        self.make(planted=self.planted(self.originals['bios'][2000:2032]))
        built, unrelated = self.later_commit(self.reviewed_bios(), orphan=True)
        # The default branch holds both histories, so only descent is wrong.
        git(self.title, 'checkout', '-q', '-b', 'joined')
        git(self.title, 'merge', '-q', '--allow-unrelated-histories', '-m', 'join', unrelated)
        joined = git(self.title, 'rev-parse', 'HEAD')
        git(self.title, 'checkout', '-q', '--detach', built)
        git(self.title, 'clean', '-q', '-fdx')
        self.publish_default(joined)
        with self.assertRaisesRegex(ValueError, 'does not descend from the build title commit'):
            self.run_tool('--output', str(self.root / 'out/Game.zip'), '--exceptions-commit', unrelated)
        self.assertFalse((self.root / 'out/Game.zip').exists())

    def test_a_package_run_refuses_exceptions_when_build_inputs_changed(self):
        self.make(planted=self.planted(self.originals['bios'][2000:2032]))
        files = dict(self.reviewed_bios())
        files['cover.png'] = b'a different cover'
        built, later = self.later_commit(files)
        self.publish_default(later)
        with self.assertRaisesRegex(ValueError, 'changes build inputs since the build title commit .*: cover.png;'):
            self.run_tool('--output', str(self.root / 'out/Game.zip'), '--exceptions-commit', later)
        self.assertFalse((self.root / 'out/Game.zip').exists())

    def test_a_scratch_outside_the_build_reads_copies_and_leaves_nothing(self):
        disc = self.originals['disc']
        self.make(planted=self.planted(disc[44:80], disc[8200:8240]))
        scratch = self.root / 'fast-disk'
        status, report = self.check('--scratch', str(scratch))
        self.assertEqual((status, report['failures']), (0, []), report)
        self.assertEqual(self.classes(report), [('disc', 44, 36, 'identity', False), ('disc', 8200, 40, 'guard', False)])
        self.assertEqual(list((scratch / 'package-work').iterdir()), [])
        self.assertFalse((self.build / 'package-work').exists())


class ExceptionPatternTests(unittest.TestCase):
    def test_a_pattern_without_a_slash_matches_the_file_name(self):
        match = package_title.exception_matches
        self.assertTrue(match('sonic-cd.brm', 'seed/sonic-cd.brm'))
        self.assertTrue(match('seed/sonic-cd.brm', 'seed/sonic-cd.brm'))
        self.assertTrue(match('*.ttf', 'assets/fonts/Font.ttf'))
        self.assertFalse(match('other/sonic-cd.brm', 'seed/sonic-cd.brm'))
        self.assertFalse(match('sonic-cd.brm', 'seed/sonic-cd.brm.bak'))


class ViewPositionTests(unittest.TestCase):
    def test_positions_match_every_scanned_view(self):
        from check_embedded_data import view_positions
        from segacd.release_images import swap
        for size in (16, 17, 18, 19, 21, 23):
            data = bytes(range(size))
            for group in (1, 2, 4):
                view = swap(data, group)
                for start in range(size):
                    for end in range(start, size + 1):
                        positions = view_positions(start, end, group, size)
                        self.assertEqual(bytes(data[at] for at in positions), view[start:end])


if __name__ == "__main__":
    unittest.main()
