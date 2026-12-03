"""Derive native sound-generation inputs from original ROM and software profiles."""
from pathlib import Path
import argparse
import hashlib
import importlib.util
import json
import re
import subprocess
import sys
import zlib
import build


def write(path, data):
    if isinstance(data, str):
        data = data.encode('utf-8')
    if not path.exists() or path.read_bytes() != data:
        path.write_bytes(data)


def software(program, description):
    legacy = description.get('abi') == 'legacy'
    header = build.LEGACY_HEADER if legacy else build.HEADER
    fields = build.LEGACY_FIELDS if legacy else build.FIELDS
    manifest = json.loads((program / ('probe.json' if legacy else 'program.json')).read_text())
    payload = (program / 'clone-driver.bin').read_bytes()
    transport = (program / 'clone-driver-runtime.bin').read_bytes()
    if not header.size <= len(payload) <= 0x400000:
        raise ValueError('Sound software exceeds cartridge bounds')
    magic, *values = header.unpack_from(payload)
    expected_hash = manifest.get('payload_sha256') if legacy else manifest.get('sha256')
    source = manifest.get('source_commit') if legacy else manifest.get('source')
    if (magic != description.get('magic', 'S3CR').encode('ascii')
            or any(manifest.get(key) != value for key, value in zip(fields, values))
            or expected_hash != build.digest(payload) or manifest['payload_size'] != len(payload)
            or source != description.get('source_commit', build.SOURCE_COMMIT)
            or (legacy and manifest.get('asset_mode') != 'rom')
            or manifest.get('transport_sha256') != build.digest(transport)
            or transport != build.runtime_tables.masked(payload, manifest.get('runtime_bindings', []))):
        raise ValueError('Sound software identity mismatch')
    base = description['load_address']
    if (manifest['load_address'] != base or base + len(payload) > 0x800000
            or manifest['ram_address'] != description['ram_address']
            or not 0 < manifest['ram_size'] <= description['ram_capacity']
            or not 0 <= manifest['queue_offset'] <= manifest['ram_size'] - 8
            or not 0 <= manifest['pause_offset'] < manifest['ram_size']):
        raise ValueError('Sound software memory bounds mismatch')
    for key in description.get('required_policies', []):
        if manifest.get(key) != 1:
            raise ValueError('Rebuild sound software with required policy: ' + key)
    return manifest, payload, fields


def c_array(symbol, payload):
    return ('static const uint8_t ' + symbol + '[] = {\n' + ''.join(
        '    ' + ','.join(f'0x{byte:02X}' for byte in payload[i:i + 16]) + ',\n'
        for i in range(0, len(payload), 16)) + '};\n')


def macros(prefix, manifest, fields):
    text = '#define ' + prefix + '_SHA256 "' + str(manifest.get('payload_sha256', manifest.get('sha256'))) + '"\n'
    for key in fields:
        text += f'#define {prefix}_{key.upper()} 0x{manifest[key]:X}u\n'
    return text


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ('profile', 'program', 'game', 'rom', 'output'):
        parser.add_argument('--' + name, type=Path, required=True)
    parser.add_argument('--music-program', type=Path)
    args = parser.parse_args()
    profile_path = args.profile.resolve(strict=True)
    profile = json.loads(profile_path.read_text(encoding='utf-8'))
    program, game = args.program.resolve(strict=True), args.game.resolve(strict=True)
    output = args.output.resolve()
    engine = Path(__file__).resolve().parents[2]
    if any(output.is_relative_to(path) or path.is_relative_to(output)
           for path in (game, engine, program, args.rom.resolve(strict=True))):
        parser.error('Generation output must be separate from original inputs')
    marker = output / '.genesis-clone-generation'
    existing_marker = output / profile.get('legacy_marker', '.genesis-clone-generation')
    if output.exists() and not (marker.is_file() or existing_marker.is_file()) and any(output.iterdir()):
        # Older modern preparation had no ownership marker. Its declared
        # generated header identifies only an existing sound-generation tree.
        if not profile.get('allow_previous_header') or not (output / profile['program_header']).is_file():
            parser.error('Output must be new, empty or an existing sound-generation directory')
    mode = profile.get('modes', {}).get(game.name, profile.get('mode', {}))
    rom = args.rom.read_bytes()
    identity = mode.get('rom', profile.get('rom'))
    if identity and (len(rom) != identity['size'] or zlib.crc32(rom) != int(identity['crc32'], 16)):
        parser.error('Native generation requires the supported original cartridge')
    info, payload, fields = software(program, profile)
    base = profile['load_address']
    if len(rom) > base:
        parser.error('Sound software overlaps the original cartridge')
    image = rom + bytes(base - len(rom)) + payload
    spec = importlib.util.spec_from_file_location('genesis_sound_disasm', engine / 'tools/sonic_disassembly.py')
    disasm = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(disasm)
    labels = {pc: names for pc, names in disasm.symbols(program / 'driver.lst', image).items()
              if base <= pc < base + len(payload)}
    entry_fields = profile.get('entry_fields', [
        'initialise', 'update', 'queue_music', 'queue_sfx', 'queue_extra',
        'guarded_update', 'pcm_idle', 'stop_all', 'megapcm_load_driver', 'megapcm_load_table'])
    entries = {info[key] for key in entry_fields}
    entries.update(labels)
    extra = None
    if args.music_program:
        description = profile['music_program']
        music_info, music_payload, music_fields = software(args.music_program, description)
        music_base = description['load_address']
        if music_base < len(image):
            parser.error('Sound software banks overlap')
        image += bytes(music_base - len(image)) + music_payload
        for pc, names in disasm.symbols(args.music_program / 'driver.lst', image).items():
            if music_base <= pc < music_base + len(music_payload):
                labels[pc] = ['Music_' + name for name in names]
                entries.add(pc)
        entries.update(music_info[key] for key in description.get('entry_fields', entry_fields))
        extra = (description, music_info, music_payload, music_fields)
    pauses = []
    scan = profile.get('pause_scan')
    if scan:
        prefix, suffix = bytes.fromhex(scan['prefix']), bytes.fromhex(scan['suffix'])
        values = {bytes.fromhex(value) for value in scan['values']}
        for pc in range(0, len(rom) - 7, 2):
            if rom[pc:pc + 2] == prefix and rom[pc + 2:pc + 4] in values and rom[pc + 4:pc + 8] == suffix:
                pauses.append(pc)
        entries.update(pc + scan['resume_delta'] for pc in pauses)
    output.mkdir(parents=True, exist_ok=True)
    write(marker, 'Engine-owned sound generation; original input remains read-only.\n')
    code_file = profile.get('code_addresses', '').format(mode=game.name)
    omitted = {'game.toml', 'annotations_from_disasm.csv', code_file}
    for pattern in profile.get('copy_patterns', ['*.toml', '*.csv']):
        for source in game.glob(pattern):
            if source.name not in omitted:
                write(output / source.name, source.read_bytes())
    config = (game / 'game.toml').read_text(encoding='utf-8')
    driver_file, tables_file = profile['driver_config'], profile['tables_config']
    config, count = re.subn(r'discovery_files\s*=\s*\[',
                            'discovery_files = [\n    "' + driver_file + '", "' + tables_file + '",',
                            config, count=1)
    if count != 1:
        parser.error('Cartridge discovery list missing')
    if profile.get('absolute_annotations'):
        annotations_path = (output / 'annotations_from_disasm.csv').as_posix()
        config, count = re.subn(r'^annotations\s*=\s*"annotations_from_disasm\.csv"',
                                lambda _: 'annotations = ' + json.dumps(annotations_path),
                                config, count=1, flags=re.MULTILINE)
        if count != 1:
            parser.error('Cartridge annotation declaration missing')
    for pc in sorted(set(mode.get('hook_sites', profile.get('hook_sites', [])) + pauses)):
        config += f'\n[[widescreen_site]]\naddr = 0x{pc:06X}\nkind = "game_hook"\n'
    write(output / 'game.toml', config)
    write(output / driver_file, '[functions]\nextra = [\n' + ''.join(
        f'    0x{pc:06X},\n' for pc in sorted(entries)) + ']\n')
    code = disasm.instruction_starts(program / 'driver.lst', image)
    if extra:
        code.update(disasm.instruction_starts(args.music_program / 'driver.lst', image))
    if profile.get('instruction_map'):
        library = json.loads((profile_path.parent / profile['instruction_map']).read_text())
        start = info['megapcm_load_driver']
        if build.digest(image[start:start + library['library_bytes']]) != library['sha256']:
            parser.error('Software instruction map is stale')
        code.update(start + offset for offset in library['code_offsets'])
    write(output / 'clone-code.txt', ''.join(f'{pc:06X}\n' for pc in sorted(code)))
    if code_file:
        write(output / code_file, (game / code_file).read_text(encoding='utf-8') + '\n' + ''.join(
            f'{pc:06X}\n' for pc in sorted(code)))
    pending_tables = output / 'clone_tables.next'
    subprocess.run([sys.executable, '-B', str(engine / 'tests/tools/gen_disasm_jumptables.py'),
                    '--lst', str(program / 'driver.lst'), '--code-addrs', str(output / 'clone-code.txt'),
                    '--output', str(pending_tables), '--prefix', profile['tables_prefix']], check=True)
    write(output / tables_file, pending_tables.read_bytes())
    pending_tables.unlink()
    annotations = (game / 'annotations_from_disasm.csv').read_text(encoding='utf-8')
    annotations += ''.join(f'{pc:06X},Clone_{names[0]},\n' for pc, names in sorted(labels.items()))
    write(output / 'annotations_from_disasm.csv', annotations)
    macro_prefix = profile['macro_prefix']
    metadata = '/* Generated software identity; no cartridge assets. */\n#pragma once\n#include <stdint.h>\n'
    metadata += macros(macro_prefix, info, profile.get('metadata_fields', ['load_address', *fields]))
    if profile.get('asset_macro'):
        metadata += '#define ' + profile['asset_macro'] + ' 1\n'
    if profile.get('data_labels'):
        data_labels = {}
        for line in (program / 'driver.lst').read_text(errors='replace').splitlines():
            row = disasm.ROW.match(line)
            label = disasm.LABEL.match(row[2]) if row else None
            if label:
                data_labels[label[1]] = int(row[1], 16)
        for label, macro in profile['data_labels'].items():
            address = data_labels[label]
            if not base <= address < base + len(payload):
                parser.error('Sound table lies outside its software image')
            metadata += f'#define {macro_prefix}_{macro} 0x{address:X}u\n'
    for alias, target in profile.get('macro_aliases', {}).items():
        metadata += f'#define {macro_prefix}_{alias} {macro_prefix}_{target}\n'
    program_header = '/* Generated sound software only; no cartridge assets. */\n#pragma once\n#include <stdint.h>\n'
    program_header += c_array(profile['program_symbol'], build.runtime_tables.masked(payload, info['runtime_bindings']))
    program_header += build.runtime_tables.c_bindings(profile['program_symbol'], info['runtime_bindings'])
    if scan:
        program_header += 'static const uint32_t ' + scan['symbol'] + '[] = {' + ','.join(
            f'0x{pc:X}u' for pc in pauses) + '};\n'
    if profile.get('metadata_header') == profile['program_header']:
        write(output / profile['program_header'], metadata + program_header)
    else:
        write(output / profile['metadata_header'], metadata)
        write(output / profile['program_header'], program_header)
    if profile.get('program_binary'):
        write(output / profile['program_binary'], payload)
    if extra:
        description, music_info, music_payload, music_fields = extra
        header = '/* Generated sound software only. */\n#pragma once\n'
        header += '#define ' + description['feature_macro'] + ' 1\n'
        header += macros(description['macro_prefix'], music_info,
                         [key for key, value in music_info.items() if isinstance(value, int)])
        write(output / description['metadata_header'], header)
        write(output / description['program_header'], '#include <stdint.h>\n' + c_array(
            description['program_symbol'], build.runtime_tables.masked(music_payload, music_info['runtime_bindings']))
            + build.runtime_tables.c_bindings(description['program_symbol'], music_info['runtime_bindings']))
        write(output / description['program_binary'], music_payload)
    print(f'Prepared {len(entries)} sound entry seeds; original {len(rom)} ROM bytes preserved')


if __name__ == '__main__':
    main()
