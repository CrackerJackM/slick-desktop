"""Drives a built Slick on a throwaway machine and saves screenshots.
usage: smoke.py <path to the browser> <output folder>
Never run it against a browser profile you care about; it makes its own."""
import json, os, subprocess, sys, tempfile, time, traceback, urllib.request
import mss, mss.tools
from playwright.sync_api import sync_playwright

exe, out = sys.argv[1], sys.argv[2]
os.makedirs(out, exist_ok=True)
profile = tempfile.mkdtemp(prefix='slick-smoke-')
MAC = sys.platform == 'darwin'
EXT = 'eimadpbcbfnmbkopoojfekhnkhdbieeh'  # Dark Reader, a common store extension
results = {}

def shot(name):
    with mss.mss() as s:
        img = s.grab(s.monitors[1])
        mss.tools.to_png(img.rgb, img.size, output=os.path.join(out, name + '.png'))

def step(name):
    def wrap(fn):
        try:
            results[name] = fn() or 'ok'
        except Exception as e:
            traceback.print_exc()
            results[name] = 'FAILED: ' + str(e)[:400]
        try: shot(name)
        except Exception as e: print('screenshot failed', e)
        print(name, '->', results[name], flush=True)
    return wrap

proc = subprocess.Popen([exe, '--remote-debugging-port=9333', '--user-data-dir=' + profile,
                         '--window-size=1280,800', '--window-position=0,0', '--no-default-browser-check'])
for _ in range(60):
    try:
        version = json.load(urllib.request.urlopen('http://127.0.0.1:9333/json/version')); break
    except Exception: time.sleep(1)
else:
    shot('no_start'); sys.exit('Slick did not start')
print(version)

with sync_playwright() as p:
    b = p.chromium.connect_over_cdp('http://127.0.0.1:9333')
    ctx = b.contexts[0]
    time.sleep(6)

    def tab(url, wait=4):
        pg = ctx.new_page(); pg.goto(url, timeout=60000); pg.bring_to_front(); time.sleep(wait); return pg

    def set_pref(pg, key, value):
        return pg.evaluate("([k,v]) => new Promise(r => chrome.settingsPrivate.setPref(k, v, '', r))", [key, value])

    @step('01_first_window')
    def _(): return [pg.url for pg in ctx.pages]

    @step('02_new_tab')
    def _(): tab('chrome://newtab/')

    @step('03_settings_appearance')
    def _():
        pg = tab('chrome://settings/appearance')
        for k in ('slick.ntp_background', 'webkit.webprefs.force_dark_mode_enabled', 'slick.memory_limit_mb'):
            got = pg.evaluate("k => new Promise(r => chrome.settingsPrivate.getPref(k, x => r(x && x.value)))", k)
            print(k, got)
            assert got is not None, k + ' is missing'

    @step('04_backgrounds')
    def _():
        pg = tab('chrome://settings/appearance', 1)
        for i in range(0, 5):
            assert set_pref(pg, 'slick.ntp_background', i)
            nt = tab('chrome://newtab/', 3); shot('04_background_%d' % i); nt.close()
        set_pref(pg, 'slick.ntp_background', 2)

    @step('05_settings_performance')
    def _(): tab('chrome://settings/performance')

    @step('06_article_before')
    def _(): tab('https://en.wikipedia.org/wiki/Checkered_flag')

    @step('07_reader_view')
    def _():
        import pyautogui
        before = len(ctx.pages)
        pyautogui.hotkey(*(('option', 'command', 'r') if MAC else ('alt', 'shift', 'r')))
        time.sleep(5)
        pg = ctx.pages[-1]
        return {'url': pg.url, 'title': pg.title(), 'headings': pg.locator('h1').all_inner_texts()[:2], 'new_tabs': len(ctx.pages) - before}

    @step('08_force_dark')
    def _():
        s = tab('chrome://settings/appearance', 1)
        assert set_pref(s, 'webkit.webprefs.force_dark_mode_enabled', True)
        pg = tab('https://example.com/')
        shot('08_force_dark_on')
        set_pref(s, 'webkit.webprefs.force_dark_mode_enabled', False); time.sleep(2)
        pg.bring_to_front(); time.sleep(1)

    @step('09_store_extension')
    def _():
        import pyautogui
        pg = tab('https://chromewebstore.google.com/detail/dark-reader/' + EXT, 8)
        shot('09_store_page')
        pg.get_by_role('button', name='Add to').first.click(timeout=15000)
        time.sleep(8); shot('09_store_prompt')
        # The prompt focuses Cancel, so move to the Add button.
        pyautogui.press('left' if MAC else 'tab'); time.sleep(1); shot('09_store_prompt_focus')
        pyautogui.press('enter'); time.sleep(15); shot('09_after_accept')
        x = tab('chrome://extensions/', 3)
        items = x.evaluate("() => new Promise(r => chrome.developerPrivate.getExtensionsInfo({}, l => r(l.map(e => [e.id, e.name, e.state]))))")
        assert any(i[0] == EXT for i in items), 'not installed: %s' % items
        return items

    @step('10_ad_block')
    def _():
        pg = tab('https://example.com/', 1)
        return pg.evaluate("""async () => { const r = {};
          for (const u of ['https://pagead2.googlesyndication.com/pagead/js/adsbygoogle.js','https://securepubads.g.doubleclick.net/tag/js/gpt.js','https://example.com/'])
            { try { await fetch(u, {mode:'no-cors'}); r[u] = 'loaded' } catch (e) { r[u] = 'blocked' } } return r }""")

    @step('11_memory_limit')
    def _():
        s = tab('chrome://settings/performance', 1)
        # Below the smallest choice on the menu so it triggers quickly.
        assert set_pref(s, 'slick.memory_limit_mb', 300)
        for u in ('https://www.bbc.com/', 'https://github.com/', 'https://www.nasa.gov/'):
            try: tab(u, 2)
            except Exception as e: print(u, e)
        def asleep():
            targets = json.load(urllib.request.urlopen('http://127.0.0.1:9333/json/list'))
            return len([t for t in targets if t['type'] == 'page'])
        d = tab('chrome://discards/', 3)
        before = d.locator('body').inner_text().count('discarded'); time.sleep(75)
        after = d.locator('body').inner_text(); shot('11_discards')
        open(os.path.join(out, 'discards.txt'), 'w', encoding='utf-8').write(after)
        set_pref(s, 'slick.memory_limit_mb', 0) if not s.is_closed() else None
        return {'before': before, 'after': after.count('discarded'), 'pages': asleep()}

    @step('12_version')
    def _(): return tab('chrome://version/', 2).locator('body').inner_text()[:400]

json.dump(results, open(os.path.join(out, 'results.json'), 'w'), indent=1)
print(json.dumps(results, indent=1))
print('still running:', proc.poll() is None)
proc.terminate()
sys.exit(any(str(v).startswith('FAILED') for v in results.values()))
