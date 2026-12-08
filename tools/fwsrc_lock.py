"""Read the two source pins; export only committed files (no worktree/old snapshot input)."""
import re
import subprocess
import tempfile
import zipfile
from pathlib import Path

FW_PATHS = ('lib', 'src', 'scripts/gen_i18n.py', 'scripts/embed_base_font.py',
            'scripts/embed_weread_package.py', 'scripts/gen_cloud_config.py', 'platformio.ini', 'app-sdk', 'assets/fonts')
# Even a mistakenly tracked dotenv file must not enter a board/firmware/FreeInk export.
NO_DOTENV = (':(exclude,icase,glob)**/*.env', ':(exclude,icase,glob)**/.env.*')


def read(repo):
    path = Path(repo) / 'app' / 'fwsrc.lock'
    pins = {}
    for line in path.read_text(encoding='utf-8-sig').splitlines():
        if not line.strip() or line.lstrip().startswith('#'):
            continue
        m = re.fullmatch(r'\s*(firmware|freeink-sdk)\s+([0-9a-f]{40})\s*', line)
        if not m or m[1] in pins:
            raise ValueError(f'{path}: invalid or duplicate pin: {line}')
        pins[m[1]] = m[2]
    if set(pins) != {'firmware', 'freeink-sdk'}:
        raise ValueError(f'{path}: both full commit IDs are required')
    return pins


def git(repo, *args):
    return subprocess.check_output(['git', '-C', str(repo), *args], encoding='utf-8').strip()


def resolve(fw, rev):
    commit = git(fw, 'rev-parse', '--verify', '--end-of-options', rev + '^{commit}')
    entry = git(fw, 'ls-tree', commit, '--', 'freeink-sdk')
    m = re.fullmatch(r'160000 commit ([0-9a-f]{40})\tfreeink-sdk', entry)
    if not m:
        raise ValueError(f'{commit}: freeink-sdk is not a gitlink')
    sub = Path(fw) / 'freeink-sdk'
    if Path(git(sub, 'rev-parse', '--show-toplevel')).resolve() != sub.resolve() or git(sub, 'cat-file', '-t', m[1]) != 'commit':
        raise ValueError(f'{sub}: need the submodule containing {m[1]}')
    return {'firmware': commit, 'freeink-sdk': m[1]}


def archive(repo, dest, commit, *paths):
    dest.mkdir(parents=True, exist_ok=False)
    with tempfile.TemporaryDirectory(dir=dest.parent) as tmp:
        path = Path(tmp) / 'src.zip'
        git(repo, 'archive', '--format=zip', '-0', '-o', str(path), commit, '--', *paths, *NO_DOTENV)
        with zipfile.ZipFile(path) as z:
            z.extractall(dest)


def export(fw, pins, dest):
    if resolve(fw, pins['firmware']) != pins:
        raise ValueError('app/fwsrc.lock: freeink-sdk differs from the firmware gitlink')
    archive(fw, dest, pins['firmware'], *FW_PATHS)
    archive(Path(fw) / 'freeink-sdk', dest / 'freeink-sdk', pins['freeink-sdk'], 'libs')


if __name__ == '__main__':
    import argparse
    import sys
    p = argparse.ArgumentParser(description=__doc__)
    sub = p.add_subparsers(dest='cmd', required=True)
    for cmd in ('bump', 'export'):
        op = sub.add_parser(cmd)
        op.add_argument('repo', type=Path)
        op.add_argument('commit')
        if cmd == 'export':
            op.add_argument('out', type=Path)
    args = p.parse_args()
    try:
        pins = resolve(args.repo, args.commit)
        if args.cmd == 'export':
            dest = args.out.resolve() / ('port-' + pins['firmware'][:8])
            export(args.repo, pins, dest)
            print(dest)
        else:
            root = Path(__file__).resolve().parents[1]
            read(root)  # refuse a malformed lock rather than editing it
            path = root / 'app/fwsrc.lock'
            data = path.read_bytes()
            for key, value in pins.items():
                data = re.sub(rb'(?m)^([ \t]*' + key.encode() + rb'[ \t]+)[0-9a-f]{40}',
                              lambda m: m[1] + value.encode(), data)
            path.write_bytes(data)
            print(pins)
    except (OSError, ValueError, subprocess.CalledProcessError) as exc:
        sys.exit(str(exc))
