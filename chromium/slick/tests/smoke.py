"""Drives a built Slick on a throwaway machine and saves screenshots.
usage: smoke.py <path to the browser> <output folder>
Never run it against a browser profile you care about; it makes its own."""
import json, os, re, subprocess, sys, tempfile, time, traceback, urllib.request
import mss, mss.tools, psutil
from playwright.sync_api import sync_playwright

exe, out = sys.argv[1], sys.argv[2]
os.makedirs(out, exist_ok=True)
profile = tempfile.mkdtemp(prefix='slick-smoke-')
MAC = sys.platform == 'darwin'
EXT = 'eimadpbcbfnmbkopoojfekhnkhdbieeh'  # Dark Reader, a common store extension
UBO = 'blockjmkbacgjkknlgpkjjiijinjdanf'  # the built-in uBlock Origin
results = {}

def shot(name):
    with mss.mss() as s:
        img = s.grab(s.monitors[1])
        mss.tools.to_png(img.rgb, img.size, output=os.path.join(out, name + '.png'))

def step(name):
    def wrap(fn):
        if not re.search(os.environ.get('ONLY') or '.', name): return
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
                         '--window-size=1600,1000', '--window-position=0,0', '--no-default-browser-check'])
for _ in range(60):
    try:
        version = json.load(urllib.request.urlopen('http://127.0.0.1:9333/json/version')); break
    except Exception: time.sleep(1)
else:
    shot('no_start'); sys.exit('Slick did not start')
print(version)
time.sleep(8); shot('00_untouched')  # before the test tool attaches

with sync_playwright() as p:
    b = p.chromium.connect_over_cdp('http://127.0.0.1:9333')
    ctx = b.contexts[0]
    # Playwright makes every page report a light device. Undo that, or dark mode looks broken.
    for pg in ctx.pages: pg.emulate_media(color_scheme='null')
    time.sleep(6)

    def tab(url, wait=4):
        pg = ctx.new_page(); pg.emulate_media(color_scheme='null'); pg.goto(url, timeout=60000); pg.bring_to_front(); time.sleep(wait); return pg

    def set_pref(pg, key, value):
        return pg.evaluate("([k,v]) => new Promise(r => chrome.settingsPrivate.setPref(k, v, '', r))", [key, value])

    @step('01_first_window')
    def _(): return [pg.url for pg in ctx.pages]

    @step('02_new_tab')
    def _(): return tab('chrome://newtab/').evaluate("""async () => {
      const c = document.querySelector('ntp-app').shadowRoot.querySelector('#backgroundImageContainer');
      const cs = getComputedStyle(c), url = 'chrome://new-tab-page/slick_background_2.jpg';
      const img = await new Promise(r => { const i = new Image(); i.onload = () => r(i.naturalWidth); i.onerror = () => r('error'); i.src = url; });
      const chain = []; for (let e = c.parentNode; e; e = e.parentNode || e.host) if (e.nodeType == 1) { const s = getComputedStyle(e);
        chain.push([e.tagName, e.id, s.backgroundColor, s.zIndex, s.position, s.isolation, s.display, s.transform, s.containerType].join(' ')); }
      const b = c.getBoundingClientRect();
      return { dark: matchMedia('(prefers-color-scheme: dark)').matches, bg: cs.backgroundImage, display: cs.display, visibility: cs.visibility,
        opacity: cs.opacity, z: cs.zIndex, hidden: c.hidden, box: [b.x, b.y, b.width, b.height], img, chain };
    }""")

    @step('03_settings_appearance')
    def _():
        pg = tab('chrome://settings/appearance')
        for k in ('slick.ntp_background', 'webkit.webprefs.force_dark_mode_enabled', 'slick.memory_limit_mb', 'slick.tab_size'):
            got = pg.evaluate("k => new Promise(r => chrome.settingsPrivate.getPref(k, x => r(x && x.value)))", k)
            print(k, got)
            assert got is not None, k + ' is missing'

    @step('03b_tab_size_choice')
    def _():
        pg = tab('chrome://settings/appearance', 2)
        pg.locator('#slickTabSize').scroll_into_view_if_needed()
        assert not pg.locator('#slickTabSizeRestart').is_visible()
        assert set_pref(pg, 'slick.tab_size', 2); time.sleep(1)
        assert pg.locator('#slickTabSizeRestart').is_visible(), 'no Restart button'
        shot('03b_restart_offered')
        assert set_pref(pg, 'slick.tab_size', 1); time.sleep(1)
        assert not pg.locator('#slickTabSizeRestart').is_visible()

    @step('04_backgrounds')
    def _():
        pg = tab('chrome://settings/appearance', 1)
        for i in range(0, 5):
            assert set_pref(pg, 'slick.ntp_background', i)
            nt = tab('chrome://newtab/', 2)
            if os.environ.get('SEE_THROUGH'):  # preview the fix on a build made before it
                nt.evaluate("document.querySelector('ntp-app').shadowRoot.querySelector('#rhsContent').style.backgroundColor = 'transparent'")
            time.sleep(1); shot('04_background_%d' % i); nt.close()
        set_pref(pg, 'slick.ntp_background', 2)

    @step('05_settings_performance')
    def _(): tab('chrome://settings/performance')

    @step('06_article_before')
    def _(): tab('https://www.nasa.gov/history/')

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

    @step('10_ad_block')
    def _():
        pg = tab('https://adblock.turtlecute.org/', 25)
        score = re.findall(r'\d+ (?:not )?blocked', pg.locator('body').inner_text())
        # That page's score misleads: the ad blocker answers many requests with harmless stand-ins,
        # which it counts as "not blocked". So also ask for ad scripts from an ordinary page.
        pg = tab('https://www.nasa.gov/history/', 6)
        got = pg.evaluate("""async () => { const out = {};
          for (const u of ['https://static.criteo.net/js/ld/ld.js', 'https://cdn.taboola.com/libtrc/loader.js',
              'https://ib.adnxs.com/ttj?id=1', 'https://ads.pubmatic.com/AdServer/js/pwt/1/1/pwt.js', 'https://www.nasa.gov/wp-includes/js/jquery/jquery.min.js'])
            out[new URL(u).host] = await new Promise(r => { const s = document.createElement('script'); s.src = u;
              s.onload = () => r('loaded'); s.onerror = () => r('blocked'); document.head.append(s); setTimeout(() => r('no answer'), 10000); });
          return out }""")
        news = tab('https://www.speedtest.net/', 10); shot('10_ad_heavy_page'); news.close()
        assert got.pop('www.nasa.gov') == 'loaded', 'the ordinary script did not load, so this proves nothing'
        assert set(got.values()) == {'blocked'}, got
        return {'ad scripts': got, 'test page says': score}

    @step('11_ad_lists')
    def _():
        # Count what really reached an ad company, whatever the test page makes of it.
        pg = ctx.new_page(); out = set(); asked = set()
        host = lambda r: r.url.split('/')[2]
        pg.on('request', lambda r: r.url.endswith('/fakepage.html') and asked.add(host(r)))
        def answered(r):
            try:
                if r.url.endswith('/fakepage.html') and r.server_addr(): out.add(host(r))
            except Exception: pass  # answered inside the browser: blocked
        pg.on('response', answered)
        pg.goto('https://adblock.turtlecute.org/', timeout=60000); pg.bring_to_front(); time.sleep(30)
        shot('11_ad_test_page')
        score = re.findall(r'\d+ (?:not )?blocked', pg.locator('body').inner_text())
        # On its own the ad blocker refreshes one list every two minutes; its button does the same work at once.
        pg = tab('chrome-extension://%s/3p-filters.html' % UBO, 5)
        pg.click('#buttonUpdate')
        for _ in range(24):
            time.sleep(5)
            if pg.locator('.listEntry.cached[data-key="slick-filters"]').count() and pg.locator('.listEntry.cached[data-key="easylist"]').count(): break
        fresh = pg.evaluate("[...document.querySelectorAll('.listEntry.cached[data-key]')].map(e => e.dataset.key)")
        got = {'asked': len(asked), 'got through': sorted(out), 'test page says': score, 'lists refreshed': fresh}
        print(got)
        assert len(asked) > 100 and len(out) < 10, got
        assert 'slick-filters' in fresh and 'easylist' in fresh, got
        return got

    @step('12_version')
    def _(): return tab('chrome://version/', 2).locator('body').inner_text()[:400]

    @step('14_quick_shift')
    def _():
        # Opened the way a person does, by its address. Builds before the rename used "flow".
        for host in ('quick-shift', 'flow'):
            try: pg = tab('chrome://%s/' % host, 3); break
            except Exception as e: print(host, 'did not open:', str(e)[:100])
        shot('14_quick_shift_empty')
        pg.click('#link')
        pg.wait_for_function("document.querySelector('#qr svg') || !document.getElementById('offline').hidden", timeout=15000)
        time.sleep(1); shot('14_quick_shift_code')
        assert pg.is_visible('#scan'), 'no code: ' + pg.locator('#linking').inner_text()[:200]
        # The code must stay valid and open a port that something on the network can reach.
        ports = {c.laddr.port: c.laddr.ip for c in psutil.Process(proc.pid).net_connections('tcp') if c.status == 'LISTEN' and c.laddr.port != 9333}
        left = pg.locator('#left').inner_text()
        pg.click('#scan .stop'); time.sleep(2)
        after = {c.laddr.port for c in psutil.Process(proc.pid).net_connections('tcp') if c.status == 'LISTEN' and c.laddr.port != 9333}
        assert ports, 'nothing is listening while the code shows'
        assert not after & set(ports), 'still listening after Cancel'
        return {'title': pg.title(), 'left': left, 'listening': ports}

    @step('14b_quick_shift_from_start_page')
    def _():
        pg = tab('chrome://newtab/', 4); row = pg.locator('#slickShift')
        said = row.inner_text(); box = row.bounding_box(); shot('14b_start_page')
        assert 'Quick Shift' in said, said
        # Nothing else of the page may sit under it or over it.
        on_top = pg.evaluate("([x, y]) => { let e = document.elementFromPoint(x, y); while (e && e.shadowRoot) { const d = e.shadowRoot.elementFromPoint(x, y); if (!d || d == e) break; e = d; } return e && (e.closest('#slickShift') ? 'row' : e.tagName + '#' + e.id); }", [box['x'] + box['width'] / 2, box['y'] + box['height'] / 2])
        assert on_top == 'row', 'covered by ' + on_top
        row.click(); pg.wait_for_url('**://quick-shift/**', timeout=10000)
        return {'said': said, 'box': box}

    @step('18_search_suggestions')
    def _():
        import pyautogui
        pg = tab('chrome://settings/search', 2)
        assert pg.evaluate("() => new Promise(r => chrome.settingsPrivate.getPref('search.suggest_enabled', x => r(x.value)))") is True, 'off'
        pg = tab('chrome://newtab/', 3); pyautogui.hotkey('command' if MAC else 'ctrl', 'l'); time.sleep(1)
        pyautogui.write('weather in chi', interval=0.15); time.sleep(4); shot('18_suggestions'); pyautogui.press('esc')

    @step('19_store_link')
    def _():
        pg = tab('chrome://extensions/', 3); link = pg.locator('#moreExtensions'); assert link.is_visible(); shot('19_extensions')
        with ctx.expect_page() as opened: link.click()
        time.sleep(4); assert 'chromewebstore.google.com' in opened.value.url, opened.value.url
        return opened.value.url

    @step('20_saved_addresses')
    def _():
        pg = tab('chrome://settings/autofill', 3); shot('20_autofill')
        assert pg.locator('#addressesManagerButton').is_visible() and pg.locator('#paymentManagerButton').is_visible()
        pg.locator('#paymentManagerButton').click(); time.sleep(2); shot('20_payments'); assert pg.url.endswith('/payments'), pg.url
        pg.go_back(); time.sleep(1); pg.locator('#addressesManagerButton').click(); time.sleep(2); assert pg.url.endswith('/contactInfo'), pg.url
        kept = pg.evaluate("""async () => { const a = chrome.autofillPrivate;
          a.saveAddress({fields: [{type: 'NAME_FULL', value: 'Made Up'}, {type: 'ADDRESS_HOME_STREET_ADDRESS', value: '1 Test Street'},
            {type: 'ADDRESS_HOME_CITY', value: 'Testville'}, {type: 'ADDRESS_HOME_COUNTRY', value: 'US'}]});
          for (let i = 0; i < 20; i++) { const l = await a.getAddressList(); if (l.length) return l.length; await new Promise(r => setTimeout(r, 250)); } return 0; }""")
        assert kept == 1, kept

    @step('21_download_limit')
    def _():
        import functools, http.server, threading
        d = tempfile.mkdtemp(); open(os.path.join(d, 'big.bin'), 'wb').write(os.urandom(6_000_000)); open(os.path.join(d, 'index.html'), 'w').write('<title>speed</title>')
        server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), functools.partial(http.server.SimpleHTTPRequestHandler, directory=d))
        threading.Thread(target=server.serve_forever, daemon=True).start()
        s = tab('chrome://settings/performance', 2); s.locator('#slickNetworkLimit').scroll_into_view_if_needed(); shot('21_limit_setting')
        pg = tab('http://127.0.0.1:%d/' % server.server_port, 1)
        took = lambda: pg.evaluate("async () => { const t = performance.now(); await (await fetch('big.bin?' + Math.random())).arrayBuffer(); return (performance.now() - t) / 1000; }")
        free = took(); assert set_pref(s, 'slick.network_limit_mbps', 10); time.sleep(1)
        limited = took(); assert set_pref(s, 'slick.network_limit_mbps', 0); time.sleep(1); after = took()
        assert free < 2 and after < 2 and 3.5 < limited < 8, (free, limited, after)  # 6 MB at 10 Mbps is 4.8 s
        return {'off': free, '10 Mbps': limited, 'off again': after}

    @step('22_protected_video')
    def _():
        ask = """() => Promise.race([navigator.requestMediaKeySystemAccess('com.widevine.alpha', [{initDataTypes: ['cenc'],
          videoCapabilities: [{contentType: 'video/mp4; codecs="avc1.42E01E"'}]}]).then(a => a.createMediaKeys()).then(() => 'plays', String),
          new Promise(r => setTimeout(() => r('no answer'), 45000))])"""
        pg = tab('https://example.com/', 2); first = pg.evaluate('() => { window.asked = (%s)(); }' % ask); time.sleep(6); shot('22_what_the_user_sees')
        import pyautogui  # the Allow button, where the two machines draw it
        pyautogui.click(*((370, 554) if MAC else (309, 486))); time.sleep(35); shot('22_allowed')
        c = tab('chrome://components/', 3); before = c.locator('body').inner_text()
        for _i in range(c.locator('.button-check-update').count()): c.locator('.button-check-update').nth(_i).click()
        time.sleep(30); shot('22_components'); listed = c.locator('body').inner_text()
        pg = tab('https://example.com/', 2); return {'before': before[:300], 'after': listed[:400], 'answer': pg.evaluate(ask)}

    @step('23_translate')
    def _():
        import pyautogui
        pg = tab('https://example.com/', 3)
        pyautogui.rightClick(40, 640); time.sleep(2); shot('23_menu')
        pyautogui.write('translate' if MAC else 't', interval=0.05); time.sleep(.5)
        if MAC: pyautogui.press('enter')
        time.sleep(8); assert 'translate.goo' in pg.url or 'translate.goog' in pg.url, pg.url
        return pg.url

    @step('24_update_switch_in_about')
    def _():
        pg = tab('chrome://settings/privacy', 3); assert pg.locator('#heliumServicesLinkRow').count() == 0; shot('24_privacy')
        pg = tab('chrome://settings/help', 3); assert pg.locator('#slickUpdates').is_visible()

    @step('15_report')
    def _():
        if not MAC:
            import pyautogui
            tab('https://www.nasa.gov/history/', 6); pyautogui.hotkey('alt', 'f'); time.sleep(2); shot('15_menu')
            pyautogui.press('esc'); time.sleep(1)
        pg = tab('chrome://report/?site=slick-test.example&path=%2F', 3)
        assert not pg.is_enabled('#send-report'), 'can send before choosing what is wrong'
        pg.click('input[value=notBlocked]'); pg.fill('#note', 'Automatic test of a new build')
        shot('15_report')
        pg.click('#send-report')
        pg.locator('#sent:visible, #outcome:not(:empty)').first.wait_for(timeout=30000)  # the page forbids eval, so no wait_for_function
        shot('15_report_sent')
        assert pg.is_visible('#sent'), pg.locator('#outcome').inner_text()
        return 'sent'

    spot = {}
    @step('09_store_page')
    def _():
        pg = tab('https://chromewebstore.google.com/detail/dark-reader/' + EXT, 8)
        # Google's "use Chrome" popup covers the button, so clear it away first.
        pg.evaluate("document.querySelectorAll('iframe[name=callout]').forEach(f => (f.parentElement || f).remove())")
        add = pg.get_by_role('button', name='Add to').first; box = add.bounding_box()
        o = pg.evaluate("() => [screenX + (outerWidth - innerWidth) / 2, screenY + outerHeight - innerHeight - (outerWidth - innerWidth) / 2, devicePixelRatio]")
        spot['add'] = ((o[0] + box['x'] + box['width'] / 2) * o[2], (o[1] + box['y'] + box['height'] / 2) * o[2])
        names = pg.evaluate("""async () => { const out = [];
          for (const e of performance.getEntriesByType('resource')) { try { const t = await (await fetch(e.name)).text(), i = t.indexOf('Helium');
            if (i >= 0) out.push([e.name.slice(0, 120), t.slice(Math.max(0, i - 250), i + 250)]) } catch (x) {} } return out }""")
        return {'button': add.inner_text(), 'at': spot['add'], 'scripts naming Helium': names}
    b.close()  # let go completely: the test tool redirects downloads and keeps tabs awake

@step('09_store_extension')
def _():
    import pyautogui
    home = os.path.join(profile, 'Default', 'Extensions', EXT)
    pyautogui.click(*spot['add']); time.sleep(8); shot('09_store_prompt')
    if MAC:  # Mac buttons ignore the keyboard by default; the prompt is centred over the window
        pyautogui.click(656, 428)
    else:  # the prompt focuses Cancel, so move to the Add button
        pyautogui.press('tab'); time.sleep(1); pyautogui.press('enter')
    for _ in range(30):
        if os.path.isdir(home) and os.listdir(home): break
        time.sleep(1)
    shot('09_after_accept')
    pyautogui.hotkey(*(('option', 'command', 'l') if MAC else ('ctrl', 'j'))); time.sleep(4); shot('09_downloads')
    temp = [os.path.join(d, f) for d, _, fs in os.walk(profile) for f in fs if f.endswith(('.crx', '.crdownload', '.tmp')) or 'Webstore' in d]
    assert os.path.isdir(home), 'not installed; leftovers: %s' % temp[:10]
    return {'installed': os.listdir(home)}

with sync_playwright() as p:
    b = p.chromium.connect_over_cdp('http://127.0.0.1:9333')
    pg = b.contexts[0].new_page(); pg.goto('chrome://settings/performance'); time.sleep(1)
    set_pref(pg, 'slick.memory_limit_mb', 300)
    b.close()

@step('13_memory_limit')
def _():
    def use():
        ps = [q for q in psutil.Process(proc.pid).children(recursive=True) if q.is_running()] + [psutil.Process(proc.pid)]
        return {'processes': len(ps), 'mb': sum(getattr(q.memory_info(), 'private', q.memory_info().rss) for q in ps) // 2**20}
    for u in ('https://www.bbc.com/', 'https://github.com/', 'https://www.nasa.gov/'):
        subprocess.Popen([exe, '--user-data-dir=' + profile, u]); time.sleep(4)
    before = use(); shot('13_before'); time.sleep(150)
    after = use()
    assert after['processes'] < before['processes'], '%s -> %s' % (before, after)
    return {'before': before, 'after': after}

@step('16_tab_sizes_and_wheel')
def _():
    # The size is read at startup, so each one gets its own browser. Two of them also get their own Wrap.
    heights = []
    for size, color in ((0, None), (1, 0xFF1A73E8 - 2**32), (2, 0xFF2E8B57 - 2**32)):
        home = tempfile.mkdtemp(prefix='slick-tabs-'); os.mkdir(os.path.join(home, 'Default'))
        json.dump({'slick': {'tab_size': size}}, open(os.path.join(home, 'Local State'), 'w'))
        if color:
            json.dump({'browser': {'theme': {'user_color2': color, 'color_variant2': 1}},
                       'extensions': {'theme': {'id': 'user_color_theme_id'}}}, open(os.path.join(home, 'Default', 'Preferences'), 'w'))
        q = subprocess.Popen([exe, '--remote-debugging-port=9335', '--user-data-dir=' + home, '--window-size=1200,800', '--window-position=0,0',
                              '--no-first-run', '--no-default-browser-check', 'chrome://newtab', 'chrome://newtab', 'https://example.com'])
        try:
            time.sleep(12)
            with sync_playwright() as p:
                b = p.chromium.connect_over_cdp('http://127.0.0.1:9335')
                pg = next(x for x in b.contexts[0].pages if 'example.com' in x.url)
                heights.append(pg.evaluate('outerHeight - innerHeight')); b.close()
            shot('16_tabs_%d' % size)
        finally:
            q.terminate(); q.wait(30)
    assert heights[0] < heights[1] < heights[2], heights
    return heights

@step('17_import')
def _():
    home = tempfile.mkdtemp(prefix='slick-home-'); data = tempfile.mkdtemp(prefix='slick-import-')
    subprocess.run([sys.executable, os.path.join(os.path.dirname(os.path.abspath(__file__)), 'made_up_browsers.py'), home], check=True)
    q = subprocess.Popen([exe, '--remote-debugging-port=9336', '--user-data-dir=' + data, '--use-mock-keychain', '--window-size=1200,900',
                          '--window-position=0,0', '--no-first-run', '--no-default-browser-check'],
                         env={**os.environ, **({'CFFIXED_USER_HOME': home, 'HOME': home} if MAC else {})})
    try:
        time.sleep(10)
        with sync_playwright() as p:
            b = p.chromium.connect_over_cdp('http://127.0.0.1:9336')
            pg = b.contexts[0].new_page(); pg.emulate_media(color_scheme='null')
            pg.goto('chrome://settings/importData'); time.sleep(4); shot('17_import_choices')
            names = pg.locator('#browserSelect cr-radio-button').evaluate_all('l => l.map(r => r.label)')
            print('import offers', names)
            for want in ('Google Chrome - Made up', 'Brave - Person 1', 'Microsoft Edge', 'Opera', 'Opera GX', 'Vivaldi', 'Firefox') + (('Safari',) if MAC else ()):
                assert any(n == want or (want in n and 'Opera' not in want) for n in names), '%s is not offered: %s' % (want, names)
            assert not any('Explorer' in n for n in names), names
            pg.locator('#browserSelect cr-radio-button').nth(names.index('Opera GX')).click(); time.sleep(1)
            pg.locator('settings-import-data-dialog #import').click()
            pg.locator('settings-import-data-dialog #done').wait_for(state='visible', timeout=30000); shot('17_imported')
            pg.goto('chrome://bookmarks/'); time.sleep(8)
            tree = pg.evaluate("() => new Promise(r => chrome.bookmarks.getTree(t => r(JSON.stringify(t))))"); b.close()
        assert 'OperaGX Default bookmark' in tree or 'Opera GX Stable Default bookmark' in tree, tree[:600]
        return names
    finally:
        q.terminate(); q.wait(30)

json.dump(results, open(os.path.join(out, 'results.json'), 'w'), indent=1)
print(json.dumps(results, indent=1))
print('still running:', proc.poll() is None)
proc.terminate()
sys.exit(any(str(v).startswith('FAILED') for v in results.values()))
