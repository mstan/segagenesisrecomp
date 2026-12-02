#!/usr/bin/env python3
"""Create title data and hook bodies from the engine's title template.

The original cartridge is read for identity/vectors and is never copied into
the repository. Add game hooks and discovery data in the generated game folder.
"""
import argparse
import hashlib
import json
import re
import shutil
import zlib
from pathlib import Path


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--directory', required=True, type=Path)
    parser.add_argument('--project', required=True)
    parser.add_argument('--name', required=True)
    parser.add_argument('--prefix', required=True)
    parser.add_argument('--rom', required=True, type=Path)
    parser.add_argument('--cover', required=True, type=Path)
    parser.add_argument('--version', default='0.1.0')
    args = parser.parse_args()
    if (not re.fullmatch(r'[A-Za-z][A-Za-z0-9_]*', args.project)
            or not re.fullmatch(r'[A-Za-z][A-Za-z0-9_]*', args.prefix)):
        parser.error('Project and prefix must each start with a letter and use letters, numbers and underscores')
    if args.directory.exists():
        parser.error('Destination must not already exist')
    image = args.rom.read_bytes()
    if len(image) < 0x200 or image[0x100:0x104] != b'SEGA':
        parser.error('Supply the original raw Genesis cartridge image')
    if args.cover.suffix.lower() not in ('.tga', '.png', '.jpg', '.jpeg'):
        parser.error('Cover must be a TGA, PNG or JPEG image')
    engine = Path(__file__).resolve().parents[1]
    args.directory.mkdir(parents=True)
    game = args.directory / 'game'
    game.mkdir()
    template = (engine / 'templates/title/CMakeLists.txt.in').read_text(encoding='utf-8')
    (args.directory / 'CMakeLists.txt').write_text(template, encoding='utf-8', newline='\n')
    cover = 'boxart' + args.cover.suffix.lower()
    shutil.copyfile(args.cover, args.directory / cover)
    crc = zlib.crc32(image) & 0xffffffff
    serial = image[0x180:0x18e].decode('ascii', errors='replace').strip()
    program = dict(target=args.project, name=args.name, prefix=args.prefix, game='game',
                   rom=args.prefix + '.bin', cover=cover, sources=['game/' + args.prefix + '_spec.c'],
                   cartridge=dict(crc32=f'{crc:08X}', sha256=hashlib.sha256(image).hexdigest(),
                                  size=len(image), serial=serial), mods=[])
    manifest = dict(format=1, project=args.project, version=args.version, programs=[program])
    (args.directory / 'title.json').write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8')
    vectors = {name: int.from_bytes(image[offset:offset + 4], 'big')
               for name, offset in [('entry', 4), ('vblank', 0x78), ('hblank', 0x70)]}
    code = ['#include "game_spec.h"', '#include "genesis_runtime.h"', '']
    for name, address in vectors.items():
        code.append(f'static void title_{name}(void) {{ recomp_call_addr(0x{address:06X}u); }}')
    code += ['', 'const GameSpec g_game_spec = {',
             f'    .display_name = {json.dumps(args.name)},', f'    .short_name = {json.dumps(args.prefix.upper())},',
             f'    .boxart = {json.dumps(cover)},',
             f'    .expected_rom_crc32 = 0x{crc:08X}u,', f'    .expected_rom_size = {len(image)}u,']
    for name in vectors:
        code.append(f'    .call_{"entry_point" if name == "entry" else name} = title_{name},')
    code += ['};', '']
    (game / (args.prefix + '_spec.c')).write_text('\n'.join(code), encoding='utf-8')
    seeds = ', '.join(f'0x{address:06X}' for address in sorted(set(vectors.values())))
    stack = int.from_bytes(image[:4], 'big')
    (game / 'game.toml').write_text(
        f'[game]\noutput_prefix = {json.dumps(args.prefix)}\njump_table_autodiscovery = true\n\n'
        f'[ram_layout]\ninitial_ssp = 0x{stack:08X}\nvbla_stack = 0x{stack:08X}\nintr_stack = 0x{stack:08X}\n\n'
        f'[functions]\nextra = [{seeds}]\n', encoding='utf-8')
    (args.directory / '.gitmodules').write_text(
        '[submodule "segagenesisrecomp"]\n\tpath = segagenesisrecomp\n\turl = https://github.com/mstan/segagenesisrecomp.git\n'
        '[submodule "recomp-ui"]\n\tpath = recomp-ui\n\turl = https://github.com/RetroPortingToolKit/recomp-ui.git\n', encoding='utf-8')
    (args.directory / '.gitignore').write_text('/build*/\n/game/*.bin\n/game/generated/\n', encoding='utf-8')
    print('Created title data. Initialize Git, pin the engine/UI default commits, then build through tools/build_title.py.')


if __name__ == '__main__':
    main()
