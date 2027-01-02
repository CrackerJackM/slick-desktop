#!/usr/bin/env python3
"""Turns a Helium checkout into Slick.

Slick is a thin layer on top of Helium (https://github.com/imputnet/helium, GPL-3.0). This script
edits a fresh helium-macos (or helium-windows) checkout in place, before Helium's own build runs:

  1. adds the Slick patches (name, dark default, Redline colours, rounded look) to the patch series
  2. makes Helium's renaming step produce "Slick" and slick:// instead of "Helium" and helium://
  3. swaps in the Slick logo and app icon
  4. makes extensions install straight from the Chrome Web Store, so Slick does not lean on
     Helium's hosted services
  5. renames the packaged app

Every edit checks that the text it expects is there and stops loudly if Helium changed underneath,
so a Helium update can never half-apply. Run it once on a clean checkout:

  python3 layer.py --platform-repo /path/to/helium-macos [--helium /path/to/helium]
"""
import argparse
import hashlib
import json
import re
import shutil
import subprocess
import sys
from pathlib import Path



# Always UTF-8. A Windows checkout may have CRLF line endings: edits are written against LF,
# so text is handed out as LF and written back with whatever the file had.
_crlf = set()


def _read_text(self, *_a, **_k):
    text = self.read_bytes().decode('utf-8')
    if '\r\n' in text:
        _crlf.add(str(self))
        text = text.replace('\r\n', '\n')
    return text


def _write_text(self, data, *_a, **_k):
    if str(self) in _crlf:
        data = data.replace('\n', '\r\n')
    return self.write_bytes(data.encode('utf-8'))


Path.read_text = _read_text
Path.write_text = _write_text

SLICK = Path(__file__).resolve().parent
PINNED = (SLICK / 'HELIUM_REVISION').read_text().split()[0]

changes = []

# Where Slick looks for updates. The feed names the newest version and carries its signature, made with a
# key that never leaves the release Mac (devutils/sign_update.mjs). UPDATE_KEY.pub is its public half.
UPDATE_FEED = 'https://github.com/CrackerJackM/slick-desktop/releases/latest/download/'
UPDATE_KEY = (SLICK / 'UPDATE_KEY.pub').read_text().strip()
# The last part of Slick's version. Raise it for every build that is handed out.
BUILD_NUMBER = (SLICK / 'BUILD_NUMBER').read_text().strip()


def layer_updates(repo, flags, name):
    flags = repo / flags
    flags.write_text(flags.read_text().rstrip('\n') + f"""
enable_{name}=true
{name}_ed_key="{UPDATE_KEY}"
{name}_check_interval=14400
""" + ('winsparkle_authenticode_org="Slick has no certificate"\n' if name == 'winsparkle' else ''))
    (repo / 'revision.txt').write_text(BUILD_NUMBER + '\n')
    changes.append(f'version ends in {BUILD_NUMBER}, updates signed with Slick\'s key')


def compile_ours_first(repo, name):
    """Slick's own changes are compiled before the other 50,000 files. See devutils/first_targets.py."""
    shutil.copy(SLICK / 'devutils' / 'first_targets.py', repo / 'slick_first_targets.py')
    if name == 'macos':
        edit(repo / 'devutils' / 'shared.sh', '-C "$_out_dir" chrome chromedriver)',
             '-C "$_out_dir" ${SLICK_TARGETS-chrome chromedriver})')
        edit(repo / '.github' / 'scripts' / 'github_build.sh', '_error_code=0\ntimeout -k 7m', '''_error_code=0
# Bring the build plan up to date first: a tree from an earlier build has an older one.
SLICK_TARGETS=build.ninja "$_root_dir/devutils/shared.sh" build
_first="$(python3 "$_root_dir/slick_first_targets.py" "$_root_dir/helium-chromium" "$_src_dir" | tr '\\n' ' ')"
SLICK_TARGETS="$_first" timeout -k 7m -s SIGTERM "${_remaining_time}s" \\
    "$_root_dir/devutils/shared.sh" build -k 0 || _error_code=$?
[ "$_error_code" -eq 124 ] && exit 0
[ "$_error_code" -ne 0 ] && exit "$_error_code"
_remaining_time=$(( 360*60 - 60*60 - $(date +%s) + epoch_job_start ))

timeout -k 7m''')
    else:
        edit(repo / 'build.py', '    gn.autoninja(gn.RELEASE_TARGETS, args.thread_count, timeout)\n', '''    # A Windows command line is short, so a few at a time.
    # First the plan itself: a tree from an earlier build has an older one.
    import slick_first_targets
    gn.autoninja(['build.ninja'], args.thread_count, timeout)
    first = slick_first_targets.targets(SOURCE_TREE.parent.parent / 'helium-chromium', SOURCE_TREE)
    failed = None
    for i in range(0, len(first), 30):
        try:
            gn.autoninja(['-k', '0', *first[i:i + 30]], args.thread_count, timeout)
        except Exception as e:  # show the mistakes in the other files too
            failed = e
        if args.ci:
            timeout = int(_CI_STAGE_SECONDS - (int(time.time()) - args.ci))
    if failed:
        raise failed

    gn.autoninja(gn.RELEASE_TARGETS, args.thread_count, timeout)
''')


def edit(path, old, new, count=1):
    """Replace exact text in a file; fail if it is not there exactly `count` times."""
    text = path.read_text()
    found = text.count(old)
    if found != count:
        sys.exit(f'layer: expected {count} occurrence(s) in {path}, found {found}:\n  {old[:120]!r}\n'
                 'Helium changed here. Update slick/layer.py before building.')
    path.write_text(text.replace(old, new))
    changes.append(f'{path.name}: {old.strip()[:60]!r}')


# "Helium" -> "Slick" in user-facing text. Helium's hosted services keep their real name,
# and copyright lines are never touched.
KEEP = re.compile(r'Helium(?= [Ss]ervices| Authors)')
WORD = re.compile(r'\bHelium(?![\w])')


def rename(text):
    text = KEEP.sub('\x00KEEP\x00', text)
    text = WORD.sub('Slick', text)
    text = text.replace('helium://', 'slick://')
    return text.replace('\x00KEEP\x00', 'Helium')


def rename_file(path):
    out, n = [], 0
    for line in path.read_text().splitlines(keepends=True):
        new = line if 'Copyright' in line else rename(line)
        n += new != line
        out.append(new)
    if n:
        path.write_text(''.join(out))
    return n


def new_sources(name):
    """A feature's own files as a patch that creates them, so slick/<name> stays the only copy."""
    out = []
    files = sorted((SLICK / name).rglob('*'))
    if name == 'account':
        files.append(SLICK / 'flow' / 'page' / 'flow.css')  # its page looks like Quick Shift's
    for f in files:
        if f.suffix not in ('.cc', '.h', '.gn', '.css', '.html', '.js', '.json') or f.name.endswith('_test.cc'):
            continue
        folder = 'resources/slick_account' if name == 'account' and f.suffix != '.h' else \
            f'resources/slick/{name}' if f.parent.name == 'page' else f'slick/{name}'
        lines = f.read_text().splitlines()
        out += ['--- /dev/null', f'+++ b/chrome/browser/{folder}/{f.name}', f'@@ -0,0 +1,{len(lines)} @@']
        out += ['+' + line for line in lines]
    return '\n'.join(out) + '\n'


def layer_helium(helium):
    rev = subprocess.run(['git', '-C', str(helium), 'rev-parse', 'HEAD'], capture_output=True, text=True).stdout.strip()
    if rev != PINNED:
        print(f'layer: WARNING Helium is at {rev[:10]}, Slick was written against {PINNED[:10]}. Edits are checked, but review the result.')

    # 1. patches
    dest = helium / 'patches' / 'slick'
    if dest.exists():
        sys.exit('layer: this checkout already has the Slick layer. Start from a clean checkout.')
    shutil.copytree(SLICK / 'patches' / 'slick', dest)
    for name in ('flow', 'report', 'account', 'update', 'network'):
        (dest / f'slick-{name}-sources.patch').write_text(new_sources(name))
    series = helium / 'patches' / 'series'
    series.write_text(series.read_text().rstrip('\n') + '\n' + (SLICK / 'patches' / 'series').read_text().rstrip('\n') + '\nslick/slick-flow-sources.patch\nslick/slick-report-sources.patch\nslick/slick-account-sources.patch\nslick/slick-update-sources.patch\nslick/slick-network-sources.patch\n')

    # 2. renaming step: Chrome/Chromium/Helium -> Slick, chrome:// -> slick://
    utils = helium / 'utils' / 'name_substitution_utils.py'
    edit(utils, "    (r'(\\b)chrome://', r'\\1helium://'),\n    (r'(?:Google )?Chrom(e|ium)(?!\\w)', r'Helium'),\n",
         "    (r'Helium(?= [Ss]ervices)', r'Helium_unreplace'),\n"
         "    (r'(\\b)(chrome|helium)://', r'\\1slick://'),\n"
         "    (r'(?:Google )?Chrom(e|ium)(?!\\w)', r'Slick'),\n"
         "    (r'\\bHelium(?!\\w)', r'Slick'),\n")
    edit(utils, "    (r'((?:Google )?Chrom(e|ium))_unreplace', r'\\1'),\n",
         "    (r'((?:Google )?Chrom(e|ium)|Helium)_unreplace', r'\\1'),\n")
    # Slick's names for tab groups, themes and the task manager. A translation is found by its
    # English text, so each one is also filed under the new text. The old entry stays, because
    # other messages may share it.
    shutil.copy(SLICK / 'resources' / 'slick_feature_names.py', helium / 'utils')
    edit(utils, 'import re\nimport sys\n', 'import copy\nimport re\nimport sys\n')
    edit(utils, 'REPLACEMENT_REGEXES_STR = [', 'import slick_feature_names\n\nREPLACEMENT_REGEXES_STR = [')
    edit(utils, """        if replace_grit_message(message):
            new_fp = compute_fp(message)
            if old_fp != new_fp:
                fp_map[old_fp] = new_fp
""", """        renamed = slick_feature_names.rename(message)
        if replace_grit_message(message) or renamed:
            new_fp = compute_fp(message)
            if old_fp != new_fp:
                fp_map[('also ' if renamed else '') + old_fp] = new_fp
""")
    edit(utils, """    for translation in xml_tree.findall('.//translation'):
        assert translation.get('id')
        changed |= replace_xtb_translation(translation, fp_map)
        dedup_translations_in_place(translation, ids_seen)
""", """    copies = []
    for translation in xml_tree.findall('.//translation'):
        assert translation.get('id')
        renamed = fp_map.get('also ' + translation.get('id'))
        changed |= replace_xtb_translation(translation, fp_map)
        dedup_translations_in_place(translation, ids_seen)
        if renamed:
            copies.append((renamed, copy.deepcopy(translation)))
    for new_id, translation in copies:
        if new_id not in ids_seen:
            translation.set('id', new_id)
            ids_seen.add(new_id)
            xml_tree.append(translation)
            changed = True
""")
    sub = helium / 'utils' / 'name_substitution.py'
    # Renaming rewrites each string file through an XML writer, which adds an <?xml ...?> line.
    # Helium's onboarding strings now get renamed too, and their own reader rejects that line.
    edit(sub, "    replaced = replaced.replace('!!dollar-sign-literal!!', '&#36;')\n",
         "    replaced = replaced.replace('!!dollar-sign-literal!!', '&#36;')\n"
         "    if not original_text.lstrip().startswith('<?xml'):\n"
         "        replaced = replaced.split('?>', 1)[1].lstrip('\\n')\n", count=2)
    edit(sub, "('chrome://about', 'helium://about')", "('chrome://about', 'slick://about')")
    edit(sub, "(' Chrome  ', ' Helium  ')", "(' Chrome  ', ' Slick  ')")
    edit(sub, "('Google Chrome', 'Helium')", "('Google Chrome', 'Slick')")
    edit(sub, "('Chrome Google Chrome Chrome Chromium', 'Helium Helium Helium Helium')",
         "('Chrome Google Chrome Chrome Chromium', 'Slick Slick Slick Slick'),\n"
         "        ('Helium is fast', 'Slick is fast'),\n"
         "        ('Helium services', 'Helium services'),\n"
         "        ('helium://settings', 'slick://settings')")
    edit(sub, "('Chrome', 'Helium'),\n        ('Chromium', 'Helium'),", "('Chrome', 'Slick'),\n        ('Chromium', 'Slick'),")

    # the internal page scheme: helium:// -> slick://
    proto = helium / 'patches' / 'helium' / 'core' / 'override-chrome-protocol.patch'
    edit(proto, 'kHeliumUIScheme[] = "helium";', 'kHeliumUIScheme[] = "slick";', count=2)
    edit(proto, 'u"chrome", u"helium");', 'u"chrome", u"slick");')
    edit(proto, 'embedderAbout = u"helium://";', 'embedderAbout = u"slick://";')
    edit(proto, '.replace(0, 6, u"helium"),', '.replace(0, 6, u"slick"),')
    edit(proto, "protocol === 'helium:'", "protocol === 'slick:'")
    edit(proto, "createTextNode('helium://')", "createTextNode('slick://')")

    # Helium's own pages and translations
    n = 0
    for ext in ('ts', 'html', 'grd', 'grdp'):
        for f in (helium / 'chromium').rglob(f'*.{ext}'):
            n += rename_file(f)
    src = helium / 'i18n' / 'source.gen.json'
    data = json.loads(src.read_text())
    for m in data:
        m['message'] = rename(m['message'])
    src.write_text(json.dumps(data, ensure_ascii=False, indent=2) + '\n')
    for f in (helium / 'i18n' / 'translations').glob('*.json'):
        n += rename_file(f)
    changes.append(f'renamed Helium -> Slick on {n} lines of Helium pages and translations')

    # 3. logo
    for f in (SLICK / 'resources' / 'branding').rglob('*'):
        if f.is_file():
            target = helium / 'resources' / 'branding' / f.relative_to(SLICK / 'resources' / 'branding')
            if not target.exists():
                sys.exit(f'layer: Helium no longer has {target}')
            shutil.copy(f, target)

    # 3b. Slick art. Helium's own resource step copies these into the source tree.
    art = {
        'private_helmet.png': ['chrome/browser/resources/new_tab_page_incognito_guest/slick_private_helmet.png'],
        'no_downloads.png': ['chrome/browser/resources/downloads/images/slick_no_downloads.png'],
        'error_cone_100.png': ['components/resources/default_100_percent/neterror/error_network_generic.png'],
        'error_cone_200.png': ['components/resources/default_200_percent/neterror/error_network_generic.png'],
        'favicon_ntp_16.png': ['chrome/app/theme/default_100_percent/common/favicon_ntp.png'],
        'favicon_ntp_32.png': ['chrome/app/theme/default_200_percent/common/favicon_ntp.png'],
        **{f'background_{n}.jpg': [f'chrome/browser/resources/new_tab_page/slick_background_{n}.jpg'] for n in (1, 2, 3, 4)},
    }
    art_dir = helium / 'resources' / 'slick_art'
    art_dir.mkdir(exist_ok=True)
    listing = helium / 'resources' / 'helium_resources.txt'
    lines = listing.read_text().rstrip('\n') + '\n\n# Slick art\n'
    for name, targets in art.items():
        shutil.copy(SLICK / 'resources' / 'art' / name, art_dir / name)
        for target in targets:
            lines += f'slick_art/{name} {target}\n'
    shutil.copy(SLICK / 'filters' / 'slick.txt', art_dir / 'filters.txt')
    lines += 'slick_art/filters.txt third_party/ublock/assets/ublock/slick.txt\n'
    listing.write_text(lines)
    changes.append(f'added {len(art)} Slick art files')

    # 3d. Import. Opera keeps its one profile in "Default" without listing it, and Opera GX was missing.
    edit(helium / 'chromium' / 'chrome' / 'browser' / 'importer' / 'chrome_importer_list.cc',
         """      GetOperaUserDataFolder(), kOperaBrowser, user_data_importer::TYPE_OPERA);
""", """      GetOperaUserDataFolder(), kOperaBrowser, user_data_importer::TYPE_OPERA);
  const base::FilePath opera_gx =
      GetOperaUserDataFolder().DirName().Append(kOperaGxFolder);
  AddChromeToProfiles(profiles, OperaProfiles(opera_gx), opera_gx, "Opera GX",
                      user_data_importer::TYPE_OPERA);
""")
    edit(helium / 'chromium' / 'chrome' / 'browser' / 'importer' / 'chrome_importer_list.cc',
         """      GetChromeSourceProfiles(GetOperaUserDataFolder().Append(
          base::FilePath::StringType(FILE_PATH_LITERAL("Local State")))),
""", """      OperaProfiles(GetOperaUserDataFolder()),
""")
    edit(helium / 'chromium' / 'chrome' / 'browser' / 'importer' / 'chrome_importer_list.cc',
         """void DetectChromeProfiles(
""", """#if BUILDFLAG(IS_WIN)
constexpr base::FilePath::CharType kOperaGxFolder[] =
    FILE_PATH_LITERAL("Opera GX Stable");
#else
constexpr base::FilePath::CharType kOperaGxFolder[] =
    FILE_PATH_LITERAL("com.operasoftware.OperaGX");
#endif

base::ListValue OperaProfiles(const base::FilePath& folder) {
  base::ListValue found = GetChromeSourceProfiles(
      folder.Append(FILE_PATH_LITERAL("Local State")));
  // An empty id means none were listed.
  if (found.size() == 1 && found[0].GetDict().FindString("id")->empty()) {
    base::DictValue& only = found[0].GetDict();
    only.Set("name", "");
    if (base::DirectoryExists(folder.Append(FILE_PATH_LITERAL("Default")))) {
      only.Set("id", "Default");
    }
  }
  return found;
}

void DetectChromeProfiles(
""")
    changes.append('import finds Opera and Opera GX')

    # 3c. Ad lists. Helium only updates them through its own servers, and only for people who agreed to
    # that, so in Slick they would stay as old as the build. slick-ad-lists.patch turns uBlock Origin's own
    # updates back on; here its Helium replacement and that one's switch in settings go away.
    edit(helium / 'chromium' / 'components' / 'helium_services' / 'helium_services_helpers.cc',
         """    return ShouldAccessServices(prefs) &&
            prefs.GetBoolean(prefs::kHeliumUBlockAssetsEnabled);
""", """    // Slick: uBlock Origin updates its lists itself, for everyone.
    return false;
""")
    edit(helium / 'chromium' / 'chrome' / 'browser' / 'resources' / 'settings' / 'privacy_page' / 'services_page.html',
         """            <settings-toggle-button id="filterlistToggleButton"
                pref-key="helium.services.ublock_assets"
                label="$i18n{heliumUboToggle}"
                sub-label="$i18n{heliumUboToggleDescription}">
            </settings-toggle-button>
""", '')
    # The build lists that folder again only when this script changes, so name the list's contents in it.
    lister = helium / 'chromium' / 'third_party' / 'ublock' / 'generate_file_list.py'
    lister.write_text(lister.read_text() + '\n# Slick filters ' + hashlib.sha256((SLICK / 'filters' / 'slick.txt').read_bytes()).hexdigest() + '\n')

    # 3e. Updates. Helium's updaters, pointed at Slick's own feed and key, and no longer tied to Helium's
    # hosted services. A downloaded, checked update shows the "Install update" button.
    services = helium / 'chromium' / 'components' / 'helium_services' / 'helium_services_helpers.cc'
    edit(services, 'kUpdateBaseUrl = "https://updates.helium.computer/";', f'kUpdateBaseUrl =\n    "{UPDATE_FEED}";')
    edit(services, '"mac/appcast-" CPU_ARCH_STR ".xml"', '"update-mac-" CPU_ARCH_STR ".xml"')
    edit(services, '"win/appcast.xml"', '"update-windows-" CPU_ARCH_STR ".xml"')
    edit(services, """  return ShouldAccessServices(prefs) &&
         prefs.GetBoolean(prefs::kHeliumUpdateFetchingEnabled);
""", """  // Slick: its updates come from its own address, not from Helium's services.
  return prefs.GetBoolean(prefs::kHeliumUpdateFetchingEnabled);
""")
    edit(services, """  if (command_line->HasSwitch(helium::kUpdateServerUrlCommandLine)) {
    baseUrl =
        command_line->GetSwitchValueASCII(helium::kUpdateServerUrlCommandLine);
  }
""", """  // Slick: only a secure address, or this computer itself for testing.
  if (auto custom = GetValidUserOverridenURL(command_line->GetSwitchValueASCII(
          helium::kUpdateServerUrlCommandLine))) {
    baseUrl = custom->spec();
  }
""")
    # The parts Chromium fetches by itself: the one that plays protected video (Netflix, Spotify) and lists
    # of bad certificates. Helium's server is only for those who turned Helium's services on, so without
    # this such video never played. Each part carries its maker's signature.
    edit(services, """    return ShouldAccessServices(prefs) &&
            HasAcceptedSchema(prefs, 1) &&
            prefs.GetBoolean(prefs::kHeliumUpdateFetchingEnabled);
""", """    // Slick: straight from Google, see GetComponentUpdateURL.
    return prefs.GetBoolean(prefs::kHeliumUpdateFetchingEnabled);
""")
    edit(services, """    return GURL(kComponentServerUrl);
}
""", """    if (!ShouldAccessServices(*prefs)) {
        return GURL("https://update.googleapis.com/service/update2/json");
    }

    return GURL(kComponentServerUrl);
}
""")
    # Saved addresses and form entries stay on this computer: a Slick account does not say it syncs them.
    edit(helium / 'patches' / 'helium' / 'core' / 'sync' / 'datatype-policy.patch',
         '+      AUTOFILL, AUTOFILL_PROFILE,\n', '+      // Slick: saved addresses stay on this computer.\n')
    include = '#include "chrome/browser/slick/update/update_state.h"\n'
    mac = helium / 'chromium' / 'chrome' / 'browser' / 'mac' / 'sparkle_glue.mm'
    edit(mac, '#include "chrome/browser/ui/global_error/global_error.h"\n', include + '#include "chrome/browser/ui/global_error/global_error.h"\n')
    edit(mac, """  SetStatus(VersionUpdater::NEARLY_UPDATED);
}
""", """  SetStatus(VersionUpdater::NEARLY_UPDATED);
  slick::update::SetReadyToReopen();
  if (std::exchange(reopen_when_ready_, false)) {
    slick::update::Install();
  }
}
""")
    edit(mac, """  pending_version_ = nil;
  install_handler_ = nil;
  SetStatus(VersionUpdater::FAILED, 0,
""", """  pending_version_ = nil;
  install_handler_ = nil;
  reopen_when_ready_ = false;
  slick::update::SetNotReady();
  SetStatus(VersionUpdater::FAILED, 0,
""")
    edit(mac, """  approval_reply_ = reply;
  SetApprovalErrorShown(true);
""", """  approval_reply_ = reply;
  // Slick: the button asks for the approval; macOS may want a password.
  slick::update::SetReady(
      base::BindRepeating([] { SparkleUpdater::Get().ApproveUpdate(); }));
""")
    edit(mac, """  approval_reply_ = nil;
  SetApprovalErrorShown(false);
  SetStatus(VersionUpdater::UPDATING);
""", """  approval_reply_ = nil;
  reopen_when_ready_ = true;
  slick::update::SetNotReady();
  SetStatus(VersionUpdater::UPDATING);
""")
    edit(mac, """  approval_reply_ = nil;
  SetApprovalErrorShown(false);
}
""", """  // Slick: take the button away only if it was asking for approval.
  if (approval_reply_) {
    approval_reply_ = nil;
    slick::update::SetNotReady();
  }
}
""")
    edit(mac, """    // Profiles loaded later need the approval item too.
    if (approval_reply_) {
      SetApprovalErrorShown(true);
    }
""", '')
    edit(mac, '    // The password prompt was canceled, so offer the update again.\n',
         '    // The password prompt was canceled, so offer the update again.\n'
         '    SparkleUpdater::Get().ForgetReopen();\n')
    edit(mac, '  void ApproveUpdate()', '  void ForgetReopen() { reopen_when_ready_ = false; }\n  void ApproveUpdate()')
    edit(mac, '  void (^install_handler_)(void);\n', '  void (^install_handler_)(void);\n  bool reopen_when_ready_ = false;\n')
    win = helium / 'chromium' / 'chrome' / 'browser' / 'win' / 'winsparkle_glue.cc'
    edit(win, '#include "chrome/browser/ui/webui/help/version_updater.h"\n', include + '#include "chrome/browser/ui/webui/help/version_updater.h"\n')
    edit(win, """    DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
    callbacks_.Notify(status, progress, message);
""", """    DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
    if (status == VersionUpdater::NEARLY_UPDATED) {
      slick::update::SetReadyToReopen();
    }
    callbacks_.Notify(status, progress, message);
""")
    edit(win, 'win_sparkle_set_app_details(L"Helium", L"Helium", version.c_str());',
         'win_sparkle_set_app_details(L"Redline", L"Slick", version.c_str());')
    # Helium's helper for installs shared by all users needs a bought signing certificate. Slick has none.
    edit(win, """bool IsSupportedInstallation() {
""", """bool IsSupportedInstallation() {
  if (install_static::IsSystemInstall()) {
    return false;
  }
""")
    changes.append('updates come from Slick')

    # 4. extensions straight from the Chrome Web Store when Helium's proxy is not in use
    helpers = helium / 'chromium' / 'components' / 'helium_services' / 'helium_services_helpers.cc'
    edit(helpers, """GURL GetExtensionUpdateURL(const PrefService& prefs) {
    if (!ShouldAccessExtensionService(prefs)) {
        return GetDummyURL();
    }
""", """// Slick: without the Helium services proxy, extensions install and update
// straight from the Chrome Web Store, as they do in Chrome and Brave.
constexpr char kWebStoreUpdateUrl[] =
    "https://clients2.google.com/service/update2/crx";
constexpr char kWebStoreApiUrl[] = "https://chromewebstore.googleapis.com/";

GURL GetExtensionUpdateURL(const PrefService& prefs) {
    if (!ShouldAccessExtensionService(prefs)) {
        return GURL(kWebStoreUpdateUrl);
    }
""")
    edit(helpers, """GURL GetWebstoreSnippetURL(const PrefService& prefs, std::string_view id) {
    if (!ShouldAccessExtensionService(prefs)) {
        return GetDummyURL();
    }
""", """GURL GetWebstoreSnippetURL(const PrefService& prefs, std::string_view id) {
    if (!ShouldAccessExtensionService(prefs)) {
        return GURL(kWebStoreApiUrl)
            .Resolve("v2/items/" + std::string(id) + ":fetchItemSnippet");
    }
""")
    # the store page: say Slick on the install button, and clear Google's newer "use Chrome" popup,
    # which covers that button
    store = helium / 'chromium' / 'components' / 'extstore_fixups' / 'chrome-webstore.js'
    edit(store, "nodeValue.replace(CHROME_NAME_REGEX, 'Helium')", "nodeValue.replace(CHROME_NAME_REGEX, 'Slick')")
    edit(store, "    document.querySelector(SWITCH_NAG_SELECTOR)?.remove();\n",
         "    document.querySelector(SWITCH_NAG_SELECTOR)?.remove();\n"
         "    document.querySelector('iframe[name=callout]')?.parentElement?.remove();\n")
    layer_account(helium)
    text = helpers.read_text()
    if '#include <string>' not in text:
        edit(helpers, '#include <optional>\n', '#include <optional>\n#include <string>\n')


def layer_account(helium):
    """Helium can sync a browser through storage that an extension provides, encrypted before it
    leaves, but has no screen for setting that up yet. For Slick's own account, signing in is the
    whole setup: the steps a person would click through are answered here. Any other provider still
    has to be set up by hand."""
    sync = helium / 'chromium' / 'chrome' / 'browser' / 'sync' / 'private_sync'
    edit(sync / 'private_sync_coordinator.h', """  // Running sync.
  void OnCheckpointAdvanced(""", """  // Slick: sets up sync for whoever is signed in to a Slick account.
  void FollowSlickAccount();
  // Tells Slick's own page how sync is doing, when that changed.
  void TellSlickAccount();

  // Running sync.
  void OnCheckpointAdvanced(""")
    edit(sync / 'private_sync_coordinator.h', "  std::optional<std::string> provider_message_;\n",
         "  std::optional<std::string> provider_message_;\n  // Slick: what TellSlickAccount() said last.\n  std::string told_slick_;\n")
    cc = sync / 'private_sync_coordinator.cc'
    edit(cc, '#include "chrome/browser/profiles/profile_keyed_service_factory.h"\n',
         '#include "chrome/browser/profiles/profile_keyed_service_factory.h"\n#include "chrome/browser/slick/account/account_id.h"\n#include "chrome/browser/slick/flow/flow_service.h"\n')
    edit(cc, """    setup_->step = PrivateSyncSetupStep::kRecoveringKey;
  } else {
    setup_->step = PrivateSyncSetupStep::kEnteringRecoveryKey;
  }

  busy_ = false;
  NotifyStatusChanged();
""", """    setup_->step = PrivateSyncSetupStep::kRecoveringKey;
  } else if (setup_->provider_id == kSlickAccountProviderId) {
    // Slick: the vault was made, but the browser closed before its key was
    // stored. Nothing can be in it, so it gets a new key. Creating it again
    // under the same UUID changes nothing at the provider.
    setup_->creating_vault = true;
    setup_->vault_key = crypto::RandBytesAsVector(
        syncer::SyncVaultCryptographer::kVaultKeySize);
    setup_->step = PrivateSyncSetupStep::kProtectingKey;
  } else {
    setup_->step = PrivateSyncSetupStep::kEnteringRecoveryKey;
  }

  busy_ = false;
  NotifyStatusChanged();
  if (setup_->provider_id == kSlickAccountProviderId) {
    UseProviderKey(true);
  }
""")
    edit(cc, """  setup_->step = PrivateSyncSetupStep::kChoosingVault;
  busy_ = false;
  NotifyStatusChanged();
}
""", """  setup_->step = PrivateSyncSetupStep::kChoosingVault;
  busy_ = false;
  NotifyStatusChanged();

  // Slick: an account has one vault, locked with the account's own key.
  if (setup_->provider_id == kSlickAccountProviderId) {
    if (setup_->vaults.empty()) {
      CreateVault("Slick");
      UseProviderKey(true);
    } else {
      ConnectVault(std::string(setup_->vaults.front()->uuid));
    }
  }
}

void PrivateSyncCoordinator::FollowSlickAccount() {
  if (busy_ || providers_->GetProviderState(kSlickAccountProviderId) !=
                   ProviderState::kReady) {
    return;
  }

  if (!private_sync_prefs::IsConfigured(*prefs_)) {
    // Also starts over after a setup that failed halfway.
    SelectProvider(kSlickAccountProviderId);
  } else {
    // The extension just started or signed in, so it has yet to hear.
    told_slick_.clear();
    TellSlickAccount();
  }
}

void PrivateSyncCoordinator::TellSlickAccount() {
  std::optional<private_sync_prefs::Configuration> configuration =
      private_sync_prefs::ReadConfiguration(*prefs_);
  if (setup_ || !configuration ||
      configuration->provider_id != kSlickAccountProviderId ||
      providers_->GetProviderState(kSlickAccountProviderId) !=
          ProviderState::kReady) {
    return;
  }

  const mojom::PrivateSyncStatusPtr status = BuildStatus();
  std::string now = status->blocked ? "blocked"
                    : status->state == mojom::PrivateSyncState::kActive
                        ? "active"
                    : status->state == mojom::PrivateSyncState::kStarting
                        ? "starting"
                        : "paused";
  if (now == told_slick_) {
    return;
  }

  told_slick_ = now;
  providers_->ReadObject(kSlickAccountProviderId, configuration->vault_uuid,
                         kSlickStatusObject + now, 1, base::DoNothing());
}
""")
    edit(cc, """    TriggerRefresh();
  }

  UpdateBackend();
  NotifyStatusChanged();
}
""", """    TriggerRefresh();
  }

  UpdateBackend();
  NotifyStatusChanged();
  FollowSlickAccount();
}
""")
    edit(cc, """void PrivateSyncCoordinator::NotifyStatusChanged() {
""", """void PrivateSyncCoordinator::NotifyStatusChanged() {
  TellSlickAccount();
""")
    edit(cc, """                                            const std::string& vault_uuid) {
  std::optional<private_sync_prefs::Configuration> configuration =
      private_sync_prefs::ReadConfiguration(*prefs_);
""", """                                            const std::string& vault_uuid) {
  // Slick: something for Quick Shift, not for sync.
  if (provider_id == kSlickAccountProviderId && vault_uuid == kSlickShiftVault) {
    slick::flow::FlowService::GetInstance()->OnAccountNews(
        providers_->GetWeakPtr());
    return;
  }
  // Slick: the switch for saved passwords on the account's page.
  if (provider_id == kSlickAccountProviderId &&
      (vault_uuid == kSlickPasswordsOn || vault_uuid == kSlickPasswordsOff)) {
    // It counts for the Slick account only, never for another place to sync to.
    const auto current = private_sync_prefs::ReadConfiguration(*prefs_);
    prefs_->SetBoolean(
        syncer::kSlickSyncPasswords,
        vault_uuid == kSlickPasswordsOn &&
            (!current || current->provider_id == kSlickAccountProviderId));
    return;
  }

  std::optional<private_sync_prefs::Configuration> configuration =
      private_sync_prefs::ReadConfiguration(*prefs_);
  // Slick: only the person signing in to another account does this. A server
  // that merely claims to hold another vault can't, because letting go also
  // forgets what protects against old data being passed off as new.
  if (provider_id == kSlickAccountProviderId && vault_uuid == kSlickStartOver) {
    ResetSetup(PrivateSyncError::kNone);
    prefs_->SetBoolean(syncer::kSlickSyncPasswords, false);
    if (configuration && configuration->provider_id == provider_id) {
      Disconnect();
    }
    return;
  }

""")
    edit(cc, "  private_sync_prefs::WriteConfiguration(\n", """  if (setup_->provider_id != kSlickAccountProviderId) {
    // Slick: the switch for saved passwords was for the Slick account only.
    prefs_->SetBoolean(syncer::kSlickSyncPasswords, false);
  }
  private_sync_prefs::WriteConfiguration(
""")
    edit(cc, '#include "components/sync/engine/sync_vault/sync_vault_cryptographer.h"\n',
         '#include "components/sync/engine/sync_vault/sync_vault_cryptographer.h"\n#include "components/sync/service/sync_prefs.h"\n')
    edit(cc, '#include "base/functional/bind.h"\n', '#include "base/functional/bind.h"\n#include "base/functional/callback_helpers.h"\n')


def layer_macos(repo):
    assets = repo / 'resources' / 'assets'
    for name in ('Assets.car', 'app.icns', 'legacy.png', 'legacy_crop.png'):
        if not (assets / name).exists():
            sys.exit(f'layer: helium-macos no longer has resources/assets/{name}')
        shutil.copy(SLICK / 'resources' / 'macos' / name, assets / name)
    sign = repo / 'sign_and_package_app.sh'
    text = sign.read_text()
    if 'Helium' not in text:
        sys.exit('layer: sign_and_package_app.sh no longer names the app')
    sign.write_text(text.replace('Helium', 'Slick'))
    dev = repo / 'dev.sh'
    edit(dev, 'Helium.app/Contents/MacOS/Helium', 'Slick.app/Contents/MacOS/Slick')
    dmg = repo / 'resources' / 'dmg.json'
    edit(dmg, '"title": "Helium"', '"title": "Slick"')
    edit(dmg, 'Helium.app', 'Slick.app', count=2)
    # Cloud builds: Helium's packaging script assumes its own signing certificate and update
    # feed. Slick has neither yet, so the app is ad-hoc signed and no update deltas are made.
    art = repo / '.github' / 'scripts' / 'github_prepare_artifacts.sh'
    edit(art, 'out/Default/Helium.app', 'out/Default/Slick.app')
    edit(art, '_file_name="helium_${', '_file_name="slick_${')
    edit(art, '  echo $MACOS_CERTIFICATE | base64',
         '  if [ -n "${MACOS_CERTIFICATE:-}" ]; then\n  echo $MACOS_CERTIFICATE | base64')
    edit(art, 'codesign: -s -k "$MACOS_CI_KEYCHAIN_PWD" build.keychain\n',
         'codesign: -s -k "$MACOS_CI_KEYCHAIN_PWD" build.keychain\n  fi\n')
    edit(art, '  PATH="$_src_dir/out/Default:$PATH" python3', '  true || python3')
    # The build tool compares exact file times. macOS tar drops fractions of a second by default,
    # which made every six-hour slice start the build over.
    edit(art, 'tar -C build -c -f - src', 'tar --format=pax -C build -c -f - src')
    changes.append('macOS packaging renamed to Slick.app')


# Windows install identity. These ids are Slick's own, so Slick and Helium can be installed side
# by side without sharing registry keys, COM classes or profile folders. Never change them after
# a release: Windows finds an existing install by them.
WIN_GUID = '{5C1B7E42-9A3D-4F60-B2E8-7D41C0A9E361}'
WIN_IDS = (('0xE9852F6C', '0x51C7A3D9'),   # toast activator
           ('0x140DE20F', '0x2B9E64F1'),   # elevation service class
           ('0xC89A04FF', '0x7A40D5C3'),   # elevation service interface
           ('{C89A04FF-', '{7A40D5C3-'))
HELIUM_WIN_GUID = '{FB68A146-637A-48C2-A0C4-1565DE45FEBD}'


def layer_windows(repo, helium):
    """Install paths, registry names, file associations and the installer. The archive names
    inside the installer (helium.7z, Helium-bin) are never seen and stay as they are, because
    Helium's packaging scripts and the mini installer must agree on them."""
    b = helium / 'patches' / 'helium' / 'windows' / 'change-branding.patch'
    edit(b, 'kCompanyPathName[] = L"imput"', 'kCompanyPathName[] = L"Redline"')
    edit(b, 'kProductPathName[] = L"Helium"', 'kProductPathName[] = L"Slick"')
    edit(b, 'kSafeBrowsingName[] = "helium"', 'kSafeBrowsingName[] = "slick"')
    edit(b, '.base_app_name = L"Helium",', '.base_app_name = L"Slick",')
    edit(b, '.base_app_id = L"Helium",', '.base_app_id = L"Slick",')
    edit(b, 'L"HeliumHTM"', 'L"SlickHTM"')
    edit(b, 'L"HeliumPDF"', 'L"SlickPDF"')
    edit(b, 'L"Helium HTML Document"', 'L"Slick HTML Document"')
    edit(b, 'L"Helium PDF Document"', 'L"Slick PDF Document"')
    edit(b, '.direct_launch_url_scheme = "helium"', '.direct_launch_url_scheme = "slick"')
    edit(b, HELIUM_WIN_GUID, WIN_GUID, count=2)
    for old, new in WIN_IDS:
        edit(b, old, new)
    edit(b, 'L"SOFTWARE\\\\Policies\\\\Helium"', 'L"SOFTWARE\\\\Policies\\\\Slick"')
    edit(b, "'SOFTWARE\\\\\\\\Policies\\\\\\\\Helium'", "'SOFTWARE\\\\\\\\Policies\\\\\\\\Slick'")
    edit(b, "Software\\\\Policies\\\\Helium", "Software\\\\Policies\\\\Slick", count=2)
    edit(b, "'app_name': 'Helium'", "'app_name': 'Slick'")
    edit(b, "'chromium': 'Helium'", "'chromium': 'Slick'")
    edit(b, "'Helium - {doc_recommended}'", "'Slick - {doc_recommended}'")
    edit(b, 'helium_installer.log', 'slick_installer.log')

    nsi = repo / 'installer' / 'helium.nsi'
    edit(nsi, '!define PRODUCT_NAME "Helium"', '!define PRODUCT_NAME "Slick"')
    edit(nsi, '!define PRODUCT_PUBLISHER "imput"', '!define PRODUCT_PUBLISHER "Redline Development"')
    edit(nsi, '!define PRODUCT_COMPANY_PATH "imput"', '!define PRODUCT_COMPANY_PATH "Redline"')
    edit(nsi, HELIUM_WIN_GUID, WIN_GUID)
    edit(nsi, '$TEMP\\helium_install', '$TEMP\\slick_install', count=6)

    inst = repo / 'scripts' / 'installer.py'
    edit(inst, "f'helium_{version}_{target_cpu}-", "f'slick_{version}_{target_cpu}-", count=3)
    dev = repo / 'dev.py'
    edit(dev, "'net.imput.helium.dev'", "'dev.redline.slick.dev'")
    # Fixes to WinSparkle itself: a server could choose where a download landed.
    for patch in sorted((SLICK / 'patches' / 'windows').glob('*.patch')):
        shutil.copy(patch, repo / 'patches' / patch.name)
        series = repo / 'patches' / 'series'
        series.write_text(series.read_text().rstrip('\n') + f'\n{patch.name}\n')
    changes.append('Windows install identity and installer renamed to Slick')


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--platform-repo', type=Path, required=True, help='helium-macos or helium-windows checkout')
    ap.add_argument('--helium', type=Path, help='helium checkout (default: <platform-repo>/helium-chromium)')
    a = ap.parse_args()
    helium = a.helium or a.platform_repo / 'helium-chromium'
    if not (helium / 'patches' / 'series').exists():
        sys.exit(f'layer: {helium} is not a Helium checkout (did you clone with --recurse-submodules?)')
    layer_helium(helium)
    if (a.platform_repo / 'sign_and_package_app.sh').exists():
        layer_macos(a.platform_repo)
        layer_updates(a.platform_repo, 'flags.macos.gn', 'sparkle')
        compile_ours_first(a.platform_repo, 'macos')
    elif (a.platform_repo / 'installer' / 'helium.nsi').exists():
        layer_windows(a.platform_repo, helium)
        layer_updates(a.platform_repo, 'flags.windows.gn', 'winsparkle')
        compile_ours_first(a.platform_repo, 'windows')
    else:
        sys.exit(f'layer: {a.platform_repo} is neither helium-macos nor helium-windows')
    print(f'layer: Slick layer applied ({len(changes)} edits)')
    for c in changes:
        print('  ', c)


if __name__ == '__main__':
    main()
