#!/usr/bin/env python3
"""Report the Genesis title close-out checklist from source and fetched refs.

This reads project state. It does not build, launch games or replace owner QA.
"""
import argparse
import json
import re
import subprocess
from pathlib import Path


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
    result['mods_data'] = all('mods' in p for p in manifest['programs'])
    result['accessories'] = all('cartridge' in p for p in manifest['programs'])
    result['engine_pin'] = ancestor(args.engine, pin(title, 'segagenesisrecomp'), args.engine_ref)
    result['ui_pin'] = ancestor(args.ui, pin(title, 'recomp-ui'), args.ui_ref)
    engine_files = (git(args.engine, 'ls-tree', '-r', '--name-only', args.engine_ref) or '').splitlines()
    result['engine_ownership'] = not any(f.startswith(('sonicthehedgehog/', 'rka/', 'puyo/'))
                                          or f == 'ghidra/annotations/sonic1.annotations.json'
                                          for f in engine_files)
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
