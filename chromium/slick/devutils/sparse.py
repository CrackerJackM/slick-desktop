#!/usr/bin/env python3
"""Sparse Chromium tree for writing Slick patches without the full 100 GB checkout.

Downloads only the Chromium files listed in sparse-files.txt (at Helium's pinned Chromium
version), applies every Helium patch hunk that touches them, in series order, then applies
the Slick patches on top. The result is a tiny tree whose files are byte-for-byte what a
full Helium checkout would hold at patch time, so patches written here apply to the real build.

Usage:
  sparse.py init     rebuild the tree: baseline commit = Helium, second commit = Slick
  sparse.py check    verify every Slick patch applies cleanly on top of Helium
"""
import configparser, io, subprocess, sys, urllib.request, shutil, re, zipfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
SLICK = HERE.parent
ROOT = SLICK.parent
UP = ROOT / 'upstream.nosync'
SRC = ROOT / 'sparse.nosync' / 'src'
CACHE = ROOT / 'sparse.nosync' / 'orig'


def series(patch_dir):
    out = []
    for line in (patch_dir / 'series').read_text().splitlines():
        line = line.split('#')[0].strip()
        if line:
            out.append(patch_dir / line)
    return out


def sections(patch_path):
    """Yield (file path, patch text, is_new_file) for each file a patch touches."""
    lines = patch_path.read_text(errors='surrogateescape').splitlines(keepends=True)
    starts = [i for i in range(len(lines) - 1) if lines[i].startswith('--- ') and lines[i + 1].startswith('+++ ')]
    for n, i in enumerate(starts):
        end = starts[n + 1] if n + 1 < len(starts) else len(lines)
        old = lines[i][4:].split('\t')[0].strip()
        new = lines[i + 1][4:].split('\t')[0].strip()
        path = new[2:] if new != '/dev/null' else old[2:]
        yield path, ''.join(lines[i:end]), old == '/dev/null'


def fetch(version, path):
    cached = CACHE / path
    if cached.exists():
        return cached
    if path.startswith('third_party/ublock/'):  # comes from its own download, not from Chromium
        dep = configparser.ConfigParser(); dep.read(UP / 'helium' / 'deps.ini'); dep = dep['ublock_origin']
        with urllib.request.urlopen(dep['url']) as r, zipfile.ZipFile(io.BytesIO(r.read())) as z:
            cached.parent.mkdir(parents=True, exist_ok=True)
            cached.write_bytes(z.read(dep['strip_leading_dirs'] + path.removeprefix('third_party/ublock')))
        return cached
    url = f'https://raw.githubusercontent.com/chromium/chromium/{version}/{path}'
    cached.parent.mkdir(parents=True, exist_ok=True)
    try:
        with urllib.request.urlopen(url) as r:
            cached.write_bytes(r.read())
    except Exception as e:  # file may be created by a patch
        print(f'  (not upstream: {path}: {e})')
        return None
    return cached


def apply(text, label):
    r = subprocess.run(['patch', '-p1', '--ignore-whitespace', '--no-backup-if-mismatch', '--forward', '-d', str(SRC)],
                       input=text.encode('utf-8', 'surrogateescape'), capture_output=True)
    if r.returncode != 0:
        print(f'FAILED {label}\n{r.stdout.decode()}{r.stderr.decode()}')
        return False
    out = r.stdout.decode()
    if 'fuzz' in out or 'offset' in out:
        print(f'  note {label}: {" ".join(l.strip() for l in out.splitlines() if "fuzz" in l or "offset" in l)}')
    return True


def git(*a):
    subprocess.run(['git', '-C', str(SRC), '-c', 'user.name=slick', '-c', 'user.email=slick@localhost', *a], check=True, capture_output=True)


def wanted():
    return [l.strip() for l in (SLICK / 'sparse-files.txt').read_text().splitlines() if l.strip() and not l.startswith('#')]


def init(with_slick=True):
    version = (UP / 'helium' / 'chromium_version.txt').read_text().strip()
    files = set(wanted())
    if SRC.exists():
        shutil.rmtree(SRC)
    SRC.mkdir(parents=True)
    for f in sorted(files):
        c = fetch(version, f)
        if c:
            (SRC / f).parent.mkdir(parents=True, exist_ok=True)
            shutil.copy(c, SRC / f)
    ok = True
    for p in series(UP / 'helium' / 'patches') + series(UP / 'helium-macos' / 'patches'):
        for path, text, new in sections(p):
            if path in files:
                (SRC / path).parent.mkdir(parents=True, exist_ok=True)
                ok &= apply(text, f'{p.name} -> {path}')
    git('init', '-q')
    git('add', '-A')
    git('commit', '-q', '-m', f'Helium baseline on Chromium {version}')
    if not ok:
        sys.exit('Helium patches did not apply cleanly to the sparse tree')
    if with_slick:
        ok = apply_slick(files)
        git('add', '-A')
        git('commit', '-q', '--allow-empty', '-m', 'Slick layer')
    print('sparse tree ready at', SRC, 'OK' if ok else 'WITH FAILURES')
    return ok


def apply_slick(files):
    ok = True
    missing = set()
    for p in series(SLICK / 'patches'):
        for path, text, new in sections(p):
            if path not in files and not new:
                missing.add(path)
                continue
            (SRC / path).parent.mkdir(parents=True, exist_ok=True)
            ok &= apply(text, f'{p.name} -> {path}')
    if missing:
        print('Slick patches touch files missing from sparse-files.txt:', *sorted(missing), sep='\n  ')
        ok = False
    return ok


if __name__ == '__main__':
    cmd = sys.argv[1] if len(sys.argv) > 1 else ''
    if cmd == 'init':
        sys.exit(0 if init() else 1)
    elif cmd == 'check':
        sys.exit(0 if init() else 1)
    else:
        print(__doc__)
