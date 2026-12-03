"""Prepare one cached, software-only sound program from a declared profile."""
from pathlib import Path
import argparse
import hashlib
import json
import tempfile
import build


def prepare(profile_path, cache, assembler=None, p2bin=None, offline=False):
    profile_path = profile_path.resolve(strict=True)
    profile = json.loads(profile_path.read_text(encoding='utf-8'))
    legacy = profile.get('abi') == 'legacy'
    if profile.get('abi', 'modern') not in ('legacy', 'modern'):
        raise ValueError('Unknown sound program ABI')
    lock_path = ((profile_path.parent / profile['lock']).resolve(strict=True)
                 if profile.get('lock') else Path(build.__file__).with_name('sources.lock.json'))
    lock = json.loads(lock_path.read_text(encoding='utf-8'))
    if not legacy and lock['commit'] != build.SOURCE_COMMIT:
        raise ValueError('Modern software profile uses an unsupported source identity')
    wrapper = ((profile_path.parent / profile['wrapper']).resolve(strict=True)
               if legacy else None)
    inputs = [profile_path, lock_path, Path(__file__), Path(build.__file__),
              Path(build.runtime_tables.__file__), Path(build.__file__).parents[1] / 'sonic_disassembly.py']
    if wrapper:
        inputs.append(wrapper)
    else:
        inputs.extend([Path(build.__file__).with_name('driver.asm'),
                       Path(build.__file__).with_name('native_dac_order.asm')])
    if profile.get('sound_ids'):
        sound_ids = (profile_path.parent / profile['sound_ids']).resolve(strict=True)
        inputs.append(sound_ids)
        profile['sound_ids'] = sound_ids.read_text(encoding='utf-8')
    cache = cache.resolve()
    cache.mkdir(parents=True, exist_ok=True)
    source, assembler, p2bin = build.fetch_inputs(lock, cache, assembler, p2bin, offline)
    key = hashlib.sha256()
    for path in [*inputs, assembler, p2bin]:
        key.update(hashlib.sha256(path.read_bytes()).digest())
    program = cache / ('program-' + key.hexdigest()[:20])
    manifest_name = 'probe.json' if legacy else 'program.json'
    if not program.exists():
        with tempfile.TemporaryDirectory(prefix='.assemble-', dir=cache) as temporary:
            staged = Path(temporary) / 'program'
            try:
                if legacy:
                    build.assemble_legacy(source, assembler, p2bin, staged, profile, wrapper, lock)
                else:
                    build.assemble(source, assembler, p2bin, staged, profile)
            except Exception as error:
                log = cache / 'assembly-failure.log'
                logs = '\n'.join((staged / name).read_text(errors='replace')[-65536:]
                                 for name in ('assembler.log', 'driver-errors.log', 'p2bin.log')
                                 if (staged / name).is_file())
                log.write_text(logs or str(error), encoding='utf-8')
                raise RuntimeError(f'Sound software assembly failed; see {log}') from error
            staged.rename(program)
    manifest = json.loads((program / manifest_name).read_text(encoding='utf-8'))
    payload = (program / 'clone-driver.bin').read_bytes()
    transport = (program / 'clone-driver-runtime.bin').read_bytes()
    expected = manifest.get('payload_sha256') if legacy else manifest.get('sha256')
    source_commit = manifest.get('source_commit') if legacy else manifest.get('source')
    if (expected != build.digest(payload) or manifest.get('payload_size') != len(payload)
            or source_commit != lock['commit'] or (legacy and manifest.get('asset_mode') != 'rom')
            or manifest.get('transport_sha256') != build.digest(transport)
            or transport != build.runtime_tables.masked(payload, manifest.get('runtime_bindings', []))):
        raise ValueError('Cached sound program identity mismatch')
    return program


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--profile', type=Path, required=True)
    parser.add_argument('--cache', type=Path, required=True)
    parser.add_argument('--cmake-out', type=Path, required=True)
    parser.add_argument('--assembler', type=Path)
    parser.add_argument('--p2bin', type=Path)
    parser.add_argument('--offline', action='store_true')
    args = parser.parse_args()
    program = prepare(args.profile, args.cache, args.assembler, args.p2bin, args.offline)
    value = program.as_posix()
    equals = '='
    while ']' + equals + ']' in value:
        equals += '='
    args.cmake_out.parent.mkdir(parents=True, exist_ok=True)
    text = 'set(GENESIS_CLONE_PROGRAM [' + equals + '[' + value + ']' + equals + '])\n'
    if not args.cmake_out.is_file() or args.cmake_out.read_text() != text:
        args.cmake_out.write_text(text, encoding='utf-8')
    print('Sound software prepared; assets are derived from the player ROM at runtime')


if __name__ == '__main__':
    main()
