#!/usr/bin/env python3
# Copyright 2026 Redline Development
# Use of this source code is governed by the GPL-3.0 license that can be
# found in the LICENSE file.
"""Brings an already compiled source tree up to date, so only what changed is compiled again.

    refresh_tree.py FRESH COMPILED FLAGS_FILE...

FRESH is a newly prepared source tree that was never compiled. COMPILED is the tree saved by an
earlier build. Files that differ are copied over with today's date; the rest keep theirs, which
is how the build tool knows it can keep their results. Files that only exist in COMPILED stay.

Compiler flags are not updated, because nearly everything depends on them, except the updater's own
settings. If others changed, this stops and a full build is needed.
"""
import os
import re
import shutil
import stat
import sys
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path


def flags(text):
    return {re.sub(r'\s+', '', line) for line in text.splitlines()
            if line.strip() and not line.lstrip().startswith('#')}


def same(a, b):
    if a.is_symlink() or b.is_symlink():
        return a.is_symlink() and b.is_symlink() and os.readlink(a) == os.readlink(b)
    if not b.is_file() or a.stat().st_size != b.stat().st_size:
        return False
    with open(a, 'rb') as x, open(b, 'rb') as y:
        while True:
            one, two = x.read(1 << 20), y.read(1 << 20)
            if one != two:
                return False
            if not one:
                return True


def main():
    fresh, old = Path(sys.argv[1]), Path(sys.argv[2])
    if not (fresh / 'BUILD.gn').is_file():
        sys.exit(f'refresh: {fresh} is not a source tree')
    args = old / 'out' / 'Default' / 'args.gn'
    if not args.is_file():
        sys.exit(f'refresh: {old} was never configured')
    wanted = set().union(*(flags(Path(f).read_text(encoding='utf-8')) for f in sys.argv[3:]))
    missing = wanted - flags(args.read_text(encoding='utf-8'))
    # The updater's settings reach only a few files, so they can change without a full build.
    updater = re.compile(r'(enable_)?(win)?sparkle(_\w+)?=')
    if missing and all(updater.match(m) for m in missing):
        kept = [line for line in args.read_text(encoding='utf-8').splitlines() if not updater.match(line.replace(' ', ''))]
        new = [line for f in sys.argv[3:] for line in Path(f).read_text(encoding='utf-8').splitlines() if updater.match(line)]
        args.write_text('\n'.join(kept + new) + '\n', encoding='utf-8')
        print('refresh: updater settings added: ' + ', '.join(new))
    elif missing:
        sys.exit('refresh: the compiler flags changed, so run a full build. New: ' + ', '.join(sorted(missing)))

    left = []

    def folder(where):
        changed, rel = [], Path(where).relative_to(fresh)
        for entry in os.scandir(where):
            if entry.is_dir(follow_symlinks=False):
                continue
            new, target = Path(entry.path), old / rel / entry.name
            if same(new, target):
                continue
            if target.is_dir() and not target.is_symlink():
                # Packing a tree on Windows can turn a link to a folder into a real folder. Only
                # test data has such links, so the old copy can stay.
                if not new.is_symlink():
                    raise IsADirectoryError(target)
                left.append(str(rel / entry.name))
                continue
            if target.is_symlink() or target.exists():
                try:
                    target.unlink()
                except PermissionError:
                    if new.is_symlink():
                        left.append(str(rel / entry.name))
                        continue
                    os.chmod(target, stat.S_IWRITE)  # Windows won't delete a read-only file
                    target.unlink()
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy(new, target, follow_symlinks=False)
            changed.append(str(rel / entry.name))
        return changed

    folders = []
    for where, dirs, _ in os.walk(fresh):
        if Path(where) == fresh:
            dirs[:] = [d for d in dirs if d != 'out']
        dirs[:] = [d for d in dirs if d not in ('.git', '__pycache__')]
        folders.append(where)
    with ThreadPoolExecutor(8) as pool:
        changed = sorted(f for found in pool.map(folder, folders) for f in found)
    print(f'refresh: {len(changed)} files updated')
    if left:
        print('refresh: links left as they were: ' + ', '.join(sorted(left)))
    print('\n'.join('  ' + f for f in changed[:400]))


if __name__ == '__main__':
    main()
