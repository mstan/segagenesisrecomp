#!/usr/bin/env python3
"""Report the shared title close-out checklist from source and fetched refs.

This reads project state. It does not build, launch games or replace owner QA.
"""
import argparse
import json
import re
import subprocess
from pathlib import Path
from release.source_identity import gitlink_chain, default_lineage, assert_clean


def command(*argv):
    result = subprocess.run(argv, capture_output=True, text=True, encoding='utf-8')
    return result.stdout.strip() if result.returncode == 0 else None


def git(repo, *args):
    return command('git', '-C', str(repo), *args)


def ancestor(repo, commit, ref):
    return bool(commit) and subprocess.run(
        ['git', '-C', str(repo), 'merge-base', '--is-ancestor', commit, ref],
        capture_output=True).returncode == 0


def pin(title, path):
    line = git(title, 'ls-tree', 'HEAD', path) or ''
    match = re.match(r'160000 commit ([0-9a-f]{40})', line)
    return match.group(1) if match else None


def check(title, args):
    files = (git(title, 'ls-files') or '').splitlines()
    manifest_path = title / 'title.json'
    if not manifest_path.is_file():
        return {'manifest': False}, {'manifest': 'missing title.json'}
    manifest = json.loads(manifest_path.read_text(encoding='utf-8'))
    result, notes = {'manifest': manifest.get('format') == 1}, {}
    cmake = (title / 'CMakeLists.txt').read_text(encoding='utf-8')
    result['thin_build'] = (len(re.findall(r'^\s*genesisrecomp_add_title\(', cmake, re.M)) == 1
                            and not re.search(r'add_(executable|library|custom_command)|target_', cmake))
    result['cover'] = bool(manifest.get('programs')) and all(
        (title / p['cover']).is_file() for p in manifest.get('programs', []))
    result['generated'] = not any(re.search(r'(^|/)generated/.*\.(c|h|bin)$', f) for f in files)
    private = [f for f in files if re.match(
        r'(^(_build.*|regen)\.bat$|scripts/link-engine\.|tools/(build-(windows|linux|macos)|make_release|package_release|verify_release)|tools/release/)', f)]
    result['shared_tools'] = not private
    if private:
        notes['shared_tools'] = ', '.join(private)
    recipes = []
    for program in manifest['programs']:
        if program.get('machine', 'genesis') not in ('genesis', 'segacd'):
            recipe = title / program.get('machine_recipe', '')
            recipes.append(json.loads(recipe.read_text(encoding='utf-8')) if recipe.is_file() else {})
        else:
            recipes.append(None)
    cd_provider = any(path.endswith('/cmake/SegaCDTitle.cmake') and (title / path).is_file()
                      for path in manifest.get('machine_providers', []))
    def cd_mods(program):
        providers = [title / path for path in manifest.get('machine_providers', [])
                     if path.endswith('/cmake/SegaCDTitle.cmake')]
        if len(providers) != 1 or not providers[0].is_file():
            return False
        frontend = providers[0].parent.parent / 'runner/cd/app_frontend.c'
        if not frontend.is_file() or 'app_config_machine_mods_supported(title->view_create!=NULL,0,0,0,settings_path)' not in frontend.read_text():
            return False
        cd = frontend.parent
        required = {'app_frontend.c': ('genesis_preloaded_mod_initialize',),
                    'app.c': ('segacd_mod_initialize', 'segacd_mod_bind_machine', 'genesis_preloaded_mod_bind_image'),
                    'app_mods.cpp': ('rmod_bind_plan', 'rmod_apply', 'main-ram', 'prg-ram', 'word-ram', 'z80-ram')}
        for filename, calls in required.items():
            source = cd / filename
            if not source.is_file() or not all(call in source.read_text() for call in calls):
                return False
        if 'app_mods.cpp' not in providers[0].read_text():
            return False
        if not program.get('bios_only', False) and 'segacd_mod_program' not in (cd/'original_inputs.cpp').read_text():
            return False
        bodies = '\n'.join((title / path).read_text() for path in program.get('sources', [])
                           if (title / path).is_file())
        initializer = re.search(r'const\s+SegaCDAppTitle\s+segacd_app_title\s*=\s*\{(.*?)\};', bodies, re.S)
        if not initializer:
            return False
        fields = re.sub(r'"(?:\\.|[^"\\])*"', 'STRING', initializer[1]).split(',')
        if len(fields) != 19:
            return False
        hooks = [field.strip() for field in fields[13:18]]
        if program.get('bios_only', False):
            return all(hook in ('0', 'NULL') for hook in hooks)
        return all(re.fullmatch(r'[A-Za-z_]\w*', hook) and hook != 'NULL' and
                   re.search(r'\b' + re.escape(hook) + r'\s*\(', bodies) for hook in hooks)
    result['mods_data'] = all((cd_mods(p) if p.get('machine') == 'segacd' else
        'mods' in p if recipe is None else
        all(isinstance(recipe.get(key), bool) for key in ('widescreen', 'interpolation')))
        for p, recipe in zip(manifest['programs'], recipes))
    cartridge_programs = [(p, recipe) for p, recipe in zip(manifest['programs'], recipes)
                          if p.get('machine') != 'segacd']
    if cartridge_programs:
        result['accessories'] = all(('cartridge' in p if recipe is None else
        recipe.get('players') in (1, 2) and recipe.get('pad_buttons') in (3, 6) and
        bool(recipe.get('inputs', {}).get('cartridge')))
        for p, recipe in cartridge_programs)
    cd_programs = [p for p in manifest['programs'] if p.get('machine') == 'segacd']
    if cd_programs:
        def cd_inputs(program):
            if not program.get('rom') or not isinstance(program.get('bios_only', False), bool):
                return False
            if program.get('bios_only', False):
                identities = program.get('bios', [])
                return bool(identities) and all(
                    re.fullmatch(r'[0-9a-f]{64}', identity.get('sha256', '')) and
                    identity.get('size') == 131072 for identity in identities)
            return all(isinstance(manifest.get(key), str) and
                       (title / manifest[key]).is_file()
                       for key in ('native_recipe', 'input_preparer'))
        result['bios_disc_inputs'] = cd_provider and all(cd_inputs(p) for p in cd_programs)
    include = re.search(r'include\(["\s]*([^"\s)]+/cmake/GenesisTitle\.cmake)', cmake)
    engine_path = 'segagenesisrecomp/cmake/GenesisTitle.cmake'
    if include:
        candidate = re.sub(r'^\$\{CMAKE_CURRENT_(?:LIST|SOURCE)_DIR\}/', '', include[1])
        if '${' not in candidate:
            engine_path = candidate
    engine_root = (title / engine_path).parent.parent
    if cd_programs:
        # BIOS templates name the include through GENESIS_RECOMP_ROOT. Resolve
        # the committed companion chain, rather than guessing a title folder.
        for provider in manifest.get('machine_providers', []):
            if provider.endswith('/cmake/SegaCDTitle.cmake'):
                engine_root = (title / provider).parent.parent / 'external/segagenesisrecomp'
                break
    for key, root, reference, ref_repo in (
            ('engine_pin', engine_root, args.engine_ref, args.engine),
            ('ui_pin', title / manifest.get('ui', 'recomp-ui'), args.ui_ref, args.ui)):
        try:
            chain = gitlink_chain(title, root)
            result[key] = bool(chain) and ancestor(ref_repo, chain[-1]['commit'], reference)
            if key == 'engine_pin' and cd_programs:
                result['companion_pin'] = False
            for link in chain:
                assert_clean(link['root'], link['commit'])
                if link != chain[-1]:
                    default_lineage(link['root'], link['commit'])
                    if key == 'engine_pin' and cd_programs and link == chain[0]:
                        result['companion_pin'] = True
            if key == 'engine_pin' and cd_programs:
                result[key] = result[key] and result['companion_pin']
        except (ValueError, OSError) as error:
            result[key] = False
            notes[key] = str(error)
    engine_files = (git(args.engine, 'ls-tree', '-r', '--name-only', args.engine_ref) or '').splitlines()
    result['engine_ownership'] = not any(f.startswith(('sonicthehedgehog/', 'rka/', 'puyo/'))
                                          or f == 'ghidra/annotations/sonic1.annotations.json'
                                          for f in engine_files)
    if cd_programs:
        result['segacd_machine_home'] = cd_provider and not any(
            f.startswith(('runner/cd/', 'tests/segacd/')) for f in engine_files)
        if not result['segacd_machine_home']:
            notes['segacd_machine_home'] = 'Genesis reference still contains the retired Sega CD machine or companion provider is missing'
    if args.remote:
        remote = git(title, 'remote', 'get-url', 'origin') or ''
        match = re.search(r'[:/]([^/:]+/[^/]+?)(?:\.git)?$', remote)
        if not match:
            result['remote'] = False
        else:
            slug = match.group(1)
            info = command('gh', 'api', f'repos/{slug}', '--jq', '.default_branch')
            prs = command('gh', 'api', f'repos/{slug}/pulls?state=open&per_page=100', '--jq', '.[].head.ref')
            heads = git(title, 'ls-remote', '--heads', 'origin')
            if info is None or prs is None or heads is None:
                result['remote'] = False
                notes['remote'] = 'unable to read current repository state'
            else:
                branches = {line.split('refs/heads/', 1)[1] for line in heads.splitlines()}
                extra = sorted(branches - {info} - set(prs.splitlines()))
                result['remote'] = not extra
                if extra:
                    notes['remote'] = ', '.join(extra)
    return result, notes


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--engine', required=True, type=Path)
    parser.add_argument('--ui', required=True, type=Path)
    parser.add_argument('--engine-ref', default='origin/master')
    parser.add_argument('--ui-ref', default='origin/master')
    parser.add_argument('--remote', action='store_true', help='Include current remote branches/open PRs')
    parser.add_argument('--json', type=Path, help='Save the same report as JSON')
    parser.add_argument('titles', nargs='+', type=Path)
    args = parser.parse_args()
    rows = []
    for title in args.titles:
        result, notes = check(title.resolve(), args)
        rows.append(dict(title=title.name, checks=result, notes=notes))
        print(title.name + ': ' + ', '.join(f'{name}={"pass" if ok else "pending"}' for name, ok in result.items()))
    if args.json:
        args.json.write_text(json.dumps(rows, indent=2) + '\n', encoding='utf-8')
    raise SystemExit(0 if all(all(row['checks'].values()) for row in rows) else 1)


if __name__ == '__main__':
    main()
