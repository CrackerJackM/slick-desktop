#!/usr/bin/env python3
"""Lists what to compile first: the files Slick changes, so a mistake in any of them stops the
build early and all at once, not one at a time over hours.

  first_targets.py <helium-chromium folder> <chromium source folder>
"""
import pathlib
import re
import sys

# Changed by layer.py through Helium's own patches, so not named in Slick's.
ALSO = ['components/helium_services/helium_services_helpers.cc',
        'chrome/browser/mac/sparkle_glue.mm',
        'chrome/browser/win/winsparkle_glue.cc',
        'components/sync/service/sync_user_settings_impl.cc']


def targets(helium, src):
    out = src / 'out' / 'Default'
    changed = set(ALSO)
    for patch in (helium / 'patches' / 'slick').glob('*.patch'):
        changed.update(re.findall(r'^\+\+\+ b/(\S+)', patch.read_text(), re.M))

    sources = {'../../' + f for f in changed if f.endswith(('.cc', '.mm', '.c'))}
    found = []
    for ninja in (out / 'obj').rglob('*.ninja'):
        for line in ninja.read_text(errors='replace').splitlines():
            if line.startswith('build obj/'):
                made, _, rest = line[6:].partition(': ')
                if any(word in sources for word in rest.split(' ')[1:2]):
                    found.append(made.split(' ')[0])

    labels = (out / 'build.ninja').read_text(errors='replace')
    pages = set()
    for f in changed:
        if f.endswith('.ts'):
            for folder in pathlib.PurePosixPath(f).parents:
                if f'build {folder}$:build_ts: ' in labels:
                    pages.add(f'{folder}:build_ts')
                    break
    if not found or not pages:
        sys.exit('first_targets: found nothing to compile first, so the build files look different now')
    return sorted(found) + sorted(pages)


if __name__ == '__main__':
    print('\n'.join(targets(pathlib.Path(sys.argv[1]), pathlib.Path(sys.argv[2]))))
