#!/usr/bin/env python3
"""Build declared ROM/content converters into native, self-contained helpers.

The title supplies entrypoints and data. PyInstaller setup, static stdlib import
discovery, source fingerprints, caches and runtime notices belong to the engine.
Build hosts install tools/release/requirements.txt; players need no Python.
"""
from __future__ import annotations

import argparse
import ast
import hashlib
import importlib.metadata
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

from title_resources import digest, resource_path, resources, safe_name

ENGINE = Path(__file__).resolve().parents[1]


def selected_tools(title: dict, programs: list[str]) -> list[dict]:
    result = []
    for spec in title.get('distribution', {}).get('python_tools', []):
        if not spec.get('programs') or set(spec['programs']).intersection(programs):
            result.append(spec)
    names = [p['name'] for p in result]
    if len(set(names)) != len(names) or any(not re.fullmatch(r'[A-Za-z0-9_]+', name) for name in names):
        raise ValueError('Frozen converter names must be unique executable names')
    return result


def build_tool(spec: dict, roots: dict, suffix: str, scratch: Path | None = None) -> dict:
    """Reuse the build's current freeze, or freeze into the build (a package check: into scratch)."""
    versions = {'Python': sys.version.split()[0]}
    requirements = {}
    for line in (ENGINE / 'tools/release/requirements.txt').read_text().splitlines():
        if line and not line.startswith('#'):
            package, version = line.split('==')
            requirements[package] = version
    for package in ['PyInstaller'] + spec.get('packages', []):
        versions[package] = importlib.metadata.version(package)
        if package in requirements and versions[package] != requirements[package]:
            raise ValueError('Install the engine release requirements in the selected converter-build Python')
    entry = resource_path(spec['entrypoint'], roots, suffix)
    # Entrypoints are committed source inputs too, even though PyInstaller
    # compiles them rather than adding them as data.
    list(resources(entry, entry.name))
    data = {}
    for declaration in spec.get('resources', []):
        source = resource_path(declaration['source'], roots, suffix)
        for path, destination in resources(source, declaration['destination'], extensions=declaration.get('extensions')):
            if destination in data and digest(data[destination]) != digest(path):
                raise ValueError('Conflicting frozen converter resource: ' + destination)
            data[destination] = path
    hidden = set(spec.get('hidden_imports', []))
    for source in [entry] + [p for p in data.values() if p.suffix == '.py']:
        for node in ast.walk(ast.parse(source.read_text(encoding='utf-8'))):
            modules = [n.name for n in node.names] if isinstance(node, ast.Import) else (
                [node.module] if isinstance(node, ast.ImportFrom) and not node.level and node.module else [])
            hidden.update(module for module in modules if module.split('.')[0] in sys.stdlib_module_names
                          and module.split('.')[0] != 'tkinter')
    identity = {'format': 1, 'spec': spec, 'versions': versions, 'python_executable_sha256': digest(Path(sys.executable)),
                'freezer_sha256': digest(Path(__file__)), 'resources_sha256': digest(ENGINE / 'tools/title_resources.py'),
                'entrypoint_sha256': digest(entry), 'inputs': {name: digest(path) for name, path in sorted(data.items())}}
    fingerprint = hashlib.sha256(json.dumps(identity, sort_keys=True).encode()).hexdigest()
    work = roots['build'] / 'frozen-tools' / spec['name']
    if scratch is None:
        work.mkdir(parents=True, exist_ok=True)
    executable = roots['build'] / 'bin' / (spec['name'] + suffix)
    receipt = work / 'build.json'
    if receipt.is_file() and executable.is_file():
        cached = json.loads(receipt.read_text(encoding='utf-8'))
        if cached.get('fingerprint') == fingerprint and cached.get('sha256') == digest(executable):
            if all(Path(item['source']).is_file() and digest(Path(item['source'])) == item['sha256'] for item in cached['licenses']):
                return cached
    if scratch is not None:
        # A package check freezes a stale converter in its own scratch, which
        # it deletes; the build's freeze and receipt are left untouched.
        work = scratch / 'frozen-tools' / spec['name']
        work.mkdir(parents=True, exist_ok=True)
        executable = scratch / 'bin' / (spec['name'] + suffix)
        receipt = work / 'build.json'
    data_root = work / 'data'
    for destination, source in data.items():
        target = data_root / destination
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(source, target)
    executable.parent.mkdir(parents=True, exist_ok=True)
    command = [sys.executable, '-B', '-m', 'PyInstaller', '--noconfirm', '--onefile', '--console',
               '--name', spec['name'], '--distpath', str(executable.parent),
               '--workpath', str(work / 'work'), '--specpath', str(work)]
    for module in sorted(set(['tkinter', 'numpy', 'matplotlib'] + spec.get('exclude_modules', []))):
        command += ['--exclude-module', module]
    for root in spec.get('import_roots', []):
        command += ['--paths', str(resource_path(root, roots, suffix))]
    for module in sorted(hidden):
        command += ['--hidden-import', module]
    separator = ';' if sys.platform == 'win32' else ':'
    for destination in sorted(data):
        command += ['--add-data', str(data_root / destination) + separator + str(Path(destination).parent)]
    command.append(str(entry))
    env = os.environ.copy()
    for name, path in {'TEMP': 'tmp', 'TMP': 'tmp', 'TMPDIR': 'tmp', 'PYINSTALLER_CONFIG_DIR': 'cache',
                       'PYTHONPYCACHEPREFIX': 'pycache', 'XDG_CACHE_HOME': 'cache',
                       'APPDATA': 'profile/roaming', 'LOCALAPPDATA': 'profile/local'}.items():
        directory = work / path
        directory.mkdir(parents=True, exist_ok=True)
        env[name] = str(directory)
    env['PYTHONDONTWRITEBYTECODE'] = '1'
    subprocess.run(command, env=env, cwd=roots['source'], check=True)
    if not executable.is_file():
        raise ValueError('Freezer did not produce ' + str(executable))
    notices = work / 'licenses'
    notices.mkdir(exist_ok=True)
    python_candidates = [Path(sys.base_prefix) / 'LICENSE.txt', Path(sys.base_prefix) / 'LICENSE',
        Path(sys.base_prefix) / f'lib/python{sys.version_info.major}.{sys.version_info.minor}/LICENSE.txt',
        Path(f'/usr/share/doc/python{sys.version_info.major}.{sys.version_info.minor}/copyright')]
    python_license = next((p for p in python_candidates if p.is_file()), None)
    if python_license is None:
        raise ValueError('Python runtime license was not found on the converter build host')
    copied = ['Python.txt', 'versions.json']
    shutil.copy2(python_license, notices / 'Python.txt')
    for package in ['PyInstaller'] + spec.get('packages', []):
        distribution = importlib.metadata.distribution(package)
        for relative in distribution.files or ():
            source = distribution.locate_file(relative)
            if relative.name.lower().startswith(('license', 'copying')) and source.is_file():
                name = safe_name(package + '-' + relative.name)
                if name in copied and digest(notices / name) != digest(source):
                    name = package + '-' + hashlib.sha256(str(relative).encode()).hexdigest()[:10] + '-' + relative.name
                shutil.copy2(source, notices / name)
                copied.append(name)
    (notices / 'versions.json').write_text(json.dumps(versions, sort_keys=True, indent=2) + '\n', encoding='utf-8')
    license_destination = spec.get('licenses_destination', 'licenses/' + spec['name'])
    artifact = {'name': spec['name'], 'fingerprint': fingerprint, 'executable': str(executable),
                'sha256': digest(executable), 'licenses': [{'source': str(notices / name),
                    'destination': safe_name(license_destination + '/' + name), 'sha256': digest(notices / name)}
                    for name in sorted(set(copied))]}
    receipt.write_text(json.dumps(artifact, indent=2) + '\n', encoding='utf-8')
    return artifact


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--title', type=Path, required=True)
    parser.add_argument('--build-dir', type=Path, required=True)
    parser.add_argument('--engine-root', type=Path, default=ENGINE)
    parser.add_argument('--program', action='append', default=[])
    parser.add_argument('--python', help='Installed build-host Python containing the release requirements')
    parser.add_argument('--scratch', type=Path, help='Package check: reuse a current freeze read-only, freeze a stale '
                        'one here, and write the artifact list here instead of into the build')
    args = parser.parse_args()
    if args.python and Path(args.python).resolve() != Path(sys.executable).resolve():
        argv = sys.argv[1:]
        index = argv.index('--python')
        argv = argv[:index] + argv[index + 2:]
        return subprocess.run([args.python, '-B', str(Path(__file__).resolve()), *argv]).returncode
    if sys.version_info < (3, 11):
        raise ValueError('Converter builds require Python 3.11 or newer')
    manifest = args.title.resolve()
    title = json.loads(manifest.read_text(encoding='utf-8'))
    programs = args.program or [p['target'] for p in title['programs']]
    roots = {'source': manifest.parent, 'engine': args.engine_root.resolve(),
             'ui': manifest.parent / 'recomp-ui', 'build': args.build_dir.resolve()}
    scratch = args.scratch.resolve() if args.scratch else None
    artifacts = [build_tool(spec, roots, '.exe' if sys.platform == 'win32' else '', scratch)
                 for spec in selected_tools(title, programs)]
    listing = scratch or roots['build']
    listing.mkdir(parents=True, exist_ok=True)
    (listing / 'frozen-title-tools.json').write_text(json.dumps(artifacts, indent=2) + '\n', encoding='utf-8')
    print('Prepared converters: ' + ', '.join(a['name'] for a in artifacts))
    return 0


if __name__ == '__main__':
    try:
        sys.exit(main())
    except (ValueError, OSError, subprocess.CalledProcessError, importlib.metadata.PackageNotFoundError) as error:
        print('ERROR: ' + str(error), file=sys.stderr)
        sys.exit(1)
