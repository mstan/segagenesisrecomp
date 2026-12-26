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


def create_bios_title(args, image, engine):
    """Companion data/hooks on the same title template and app provider."""
    if len(image) != 128 * 1024:
        raise ValueError('Supply an original 128 KiB Sega CD BIOS')
    args.directory.mkdir(parents=True, exist_ok=True)
    game = args.directory / 'game'
    game.mkdir()
    template = (engine / 'templates/title/CMakeLists.txt.in').read_text(encoding='utf-8')
    template = template.replace('${CMAKE_CURRENT_SOURCE_DIR}/segagenesisrecomp',
        '${CMAKE_CURRENT_SOURCE_DIR}/external/segacdrecomp/external/segagenesisrecomp')
    (args.directory / 'CMakeLists.txt').write_text(template, encoding='utf-8')
    cover = 'boxart' + args.cover.suffix.lower()
    shutil.copyfile(args.cover, args.directory / cover)
    digest = hashlib.sha256(image).hexdigest()
    manifest = dict(format=1, project=args.project, version=args.version,
        ui='external/recomp-ui',
        machine_providers=['external/segacdrecomp/cmake/SegaCDTitle.cmake'],
        programs=[dict(target=args.project, name=args.name, prefix=args.prefix,
            game='game', rom=args.prefix+'.bin', cover=cover,
            machine='segacd', bios_only=True, sources=['game/'+args.prefix+'_spec.c'],
            includes=['game'], bios=[dict(sha256=digest, size=len(image))])])
    (args.directory / 'title.json').write_text(json.dumps(manifest,indent=2)+'\n',encoding='utf-8')
    name, version = json.dumps(args.name), json.dumps('v'+args.version)
    spec = f'''/* Title identities and BIOS binding hooks; no firmware bytes. */
#include "app_title.h"
#include "program_inputs.h"
#include "segacd_bios.h"
static int accept_bios(const uint8_t *bytes,size_t size)
{{return size=={len(image)}u&&segacd_program_image_matches(bytes,size,"{digest}");}}
static int bind_inputs(const uint8_t *bytes,size_t size,SegaCDImage *image)
{{(void)image;return accept_bios(bytes,size)&&segacd_bios_bind_image(bytes,size);}}
static const SegaCDNativeProgram *program(void)
{{
    static const M68kStepModule *const main_modules[]={{&segacd_bios_module}};
    static const SegaCDNativeProgram value={{main_modules,NULL,1,0,NULL}};
    return &value;
}}
const SegaCDAppTitle segacd_app_title={{
    {name},{version},"{args.prefix}.brm","{args.prefix}-settings.ini","{cover}",320,0,
    program,bind_inputs,accept_bios,NULL,NULL,NULL,NULL,NULL,NULL,NULL,NULL
}};
'''
    (game/(args.prefix+'_spec.c')).write_text(spec,encoding='utf-8')
    (args.directory/'.gitmodules').write_text(
        '[submodule "external/segacdrecomp"]\n\tpath = external/segacdrecomp\n'
        '\turl = https://github.com/mstan/segacdrecomp.git\n'
        '[submodule "external/recomp-ui"]\n\tpath = external/recomp-ui\n'
        '\turl = https://github.com/RetroPortingToolKit/recomp-ui.git\n',encoding='utf-8')
    (args.directory/'.gitignore').write_text('/build*/\n/game/*.bin\n',encoding='utf-8')


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--directory', required=True, type=Path)
    parser.add_argument('--project', required=True)
    parser.add_argument('--name', required=True)
    parser.add_argument('--prefix', required=True)
    parser.add_argument('--rom', required=True, type=Path)
    parser.add_argument('--cover', required=True, type=Path)
    parser.add_argument('--version', default='0.1.0')
    parser.add_argument('--machine',choices=('genesis','segacd-bios'),default='genesis')
    parser.add_argument('--existing-empty-repository',action='store_true',
        help='Allow an existing repository containing only .git and README.md')
    args = parser.parse_args()
    if (not re.fullmatch(r'[A-Za-z][A-Za-z0-9_]*', args.project)
            or not re.fullmatch(r'[A-Za-z][A-Za-z0-9_]*', args.prefix)):
        parser.error('Project and prefix must each start with a letter and use letters, numbers and underscores')
    if args.directory.exists() and not (args.existing_empty_repository and
            all(p.name in ('.git','README.md') for p in args.directory.iterdir())):
        parser.error('Destination must be new or an explicitly selected empty repository')
    image = args.rom.read_bytes()
    if args.machine=='genesis' and (len(image) < 0x200 or image[0x100:0x104] != b'SEGA'):
        parser.error('Supply the original raw Genesis cartridge image')
    if args.cover.suffix.lower() not in ('.tga', '.png', '.jpg', '.jpeg'):
        parser.error('Cover must be a TGA, PNG or JPEG image')
    engine = Path(__file__).resolve().parents[1]
    if args.machine=='segacd-bios':
        try:create_bios_title(args,image,engine)
        except ValueError as error:parser.error(str(error))
        print('Created BIOS title data/hooks from the common title template; pin its engine and UI.')
        return
    args.directory.mkdir(parents=True,exist_ok=args.existing_empty_repository)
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
        '[submodule "segagenesisrecomp"]\n\tpath = segagenesisrecomp\n\turl = https://github.com/RetroPortingToolKit/segagenesisrecomp.git\n'
        '[submodule "recomp-ui"]\n\tpath = recomp-ui\n\turl = https://github.com/RetroPortingToolKit/recomp-ui.git\n', encoding='utf-8')
    (args.directory / '.gitignore').write_text('/build*/\n/game/*.bin\n/game/generated/\n', encoding='utf-8')
    print('Created title data. Initialize Git, pin the engine/UI default commits, then build through tools/build_title.py.')


if __name__ == '__main__':
    main()
