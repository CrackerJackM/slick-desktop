"""Two copies of a built Slick, one account, a throwaway account server on this machine.
usage: sync_smoke.py <path to the browser> <output folder>"""
import faulthandler, json, os, subprocess, sys, tempfile, time, traceback, urllib.request
from pathlib import Path
import mss, mss.tools
from playwright.sync_api import sync_playwright

exe, out = sys.argv[1], Path(sys.argv[2]); out.mkdir(exist_ok=True)
here = Path(__file__).resolve().parent
work = Path(tempfile.mkdtemp(prefix='slick-sync-'))
PAGE = 'chrome-extension://bmlkhidmjepedlocpbcloekncoaodioo/account.html'
FLOW = 'chrome://quick-shift/'
NAME, PASSWORD = 'test.driver', 'violet ladder tuna 42'
env = {**os.environ, 'MSYS_NO_PATHCONV': '1'}
subprocess.run(['openssl', 'req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-days', '2', '-subj', '/CN=slick-test',
                '-keyout', str(work / 'key.pem'), '-out', str(work / 'cert.pem')], check=True, env=env, capture_output=True)
data = work / 'server'
server = subprocess.Popen(['node', str(here / 'tls.js'), str(data), str(work / 'key.pem'), str(work / 'cert.pem')], stdout=subprocess.PIPE, text=True)
assert server.stdout.readline().strip() == 'ready', 'no server'
results, failed = {}, False
faulthandler.dump_traceback_later(720, exit=True)  # says where it hung

def shot(name):
    with mss.mss() as s:
        img = s.grab(s.monitors[1]); mss.tools.to_png(img.rgb, img.size, output=str(out / f'{name}.png'))

class Computer:
    def __init__(self, p, n):
        self.p, self.n, self.profile = p, n, work / f'profile{n}'
        self.start()
    def start(self):
        port = 9340 + self.n
        self.proc = subprocess.Popen([exe, f'--remote-debugging-port={port}', f'--user-data-dir={self.profile}', '--window-size=1200,900',
            f'--window-position={self.n * 60},0', '--no-default-browser-check', '--enable-logging', '--v=1', '--vmodule=*private_sync*=2,*sync_vault*=2,*slick*=2', '--use-mock-keychain', '--ignore-certificate-errors',
            '--host-resolver-rules=MAP slick.scrambl.duckdns.org:443 127.0.0.1:8443'])
        for _ in range(60):
            try: json.load(urllib.request.urlopen(f'http://127.0.0.1:{port}/json/version')); break
            except Exception: time.sleep(1)
        else:
            dumps = [str(d.relative_to(self.profile)) for d in self.profile.rglob('*.dmp')]
            for d in self.profile.rglob('*.dmp'): (out / d.name).write_bytes(d.read_bytes())
            code = self.proc.poll()
            raise AssertionError(f'browser {self.n} never answered. Exit code {code if code is None else hex(code & 0xffffffff)}, crashes {dumps}')
        time.sleep(5)
        self.b = self.p.chromium.connect_over_cdp(f'http://127.0.0.1:{port}')
        self.ctx = self.b.contexts[0]
        self.marks = self.tab('chrome://bookmarks/')
    def tab(self, url):
        pg = self.ctx.new_page(); pg.emulate_media(color_scheme='null'); pg.goto(url, timeout=60000); time.sleep(2); return pg
    def stop(self):
        self.b.new_browser_cdp_session().send('Browser.close'); self.proc.wait(30)
    def add(self, title):
        self.marks.evaluate("t => chrome.bookmarks.create({parentId: '1', title: t, url: 'https://example.com/' + t})", title)
    def has(self, title):
        return self.marks.evaluate("async t => (await chrome.bookmarks.search({title: t})).length", title)
    def wait(self, title, count=1, seconds=100):
        t = time.time()
        while time.time() - t < seconds:
            if self.has(title) == count: return round(time.time() - t)
            time.sleep(1)
        pg = self.tab('chrome://sync-internals/'); time.sleep(2)
        (out / f'sync-internals-{self.n}-{title}.txt').write_text(pg.locator('body').inner_text(), encoding='utf-8')
        acc = self.tab(PAGE); raise AssertionError(f'computer {self.n} has {self.has(title)} of {title}, wanted {count}. Page: ' + acc.locator('main').inner_text()[:300])

def explain(c):
    """What a failure needs, in the output folder. Only test data is in here."""
    n = c.n
    try: (out / f'why-{n}-browser-log.txt').write_bytes((c.profile / 'chrome_debug.log').read_bytes()[-400000:])
    except Exception as e: print('log:', e)
    print('explaining', n, flush=True)
    if c.proc.poll() is not None: return
    try: (out / f'why-{n}-stored.json').write_text(json.dumps(c.tab(PAGE).evaluate("async () => ({local: await chrome.storage.local.get(), session: Object.keys(await chrome.storage.session.get())})"), indent=1))
    except Exception as e: print('stored:', e)
    for name, url in (('sync', 'chrome://sync-internals/'), ('settings', 'chrome://settings/syncSetup')):
        try: pg = c.tab(url); time.sleep(2); (out / f'why-{n}-{name}.txt').write_text(pg.locator('body').inner_text(), encoding='utf-8'); shot(f'why-{n}-{name}')
        except Exception as e: print(name, e)

def in_step(pg, seconds=120):  # the page's own rules forbid wait_for_function
    status = pg.locator('#status')
    for _ in range(seconds):
        if 'In step' in (status.text_content() or ''): return
        time.sleep(1)
    raise AssertionError('never in step. Page: ' + pg.locator('main').inner_text()[:400])

def step(name):
    def wrap(fn):
        global failed
        if failed: return
        try: results[name] = fn() or 'ok'
        except Exception as e:
            traceback.print_exc(); results[name] = 'FAILED: ' + str(e)[:600]; failed = True
        try: shot(name)
        except Exception: pass
        print(name, '->', results[name], flush=True)
        (out / 'results.json').write_text(json.dumps(results, indent=2))
        if failed:
            log = Path(str(data) + '-log.txt')
            if log.exists(): (out / 'why-server.txt').write_text(log.read_text())
            for c in (one, two): c and explain(c)
    return wrap

with sync_playwright() as p:
    one, two = Computer(p, 1), None

    @step('1_create_account')
    def _():
        one.add('from-one')
        pg = one.tab(PAGE); shot('0_sign_in')
        pg.click('#to-create'); pg.fill('#name', NAME); pg.fill('#password', PASSWORD); pg.fill('#again', PASSWORD)
        pg.fill('#invite', (data / 'invite.txt').read_text()); pg.fill('#device', 'Computer one'); shot('1_form')
        pg.click('#go'); pg.wait_for_selector('#saving:not([hidden])', timeout=60000)
        shot('1_code'); pg.click('#saved-it')
        in_step(pg)
        return pg.locator('#account').inner_text()[:300]

    @step('2_second_computer')
    def _():
        global two
        two = Computer(p, 2); two.stop(); time.sleep(5); two.start()  # closes and opens before it has an account
        two.add('from-two')
        pg = two.tab(PAGE); pg.fill('#name', ' Test.Driver '); pg.fill('#password', PASSWORD); pg.fill('#device', 'Computer two'); pg.click('#go')
        in_step(pg)
        return {'one to two, seconds': two.wait('from-one'), 'two to one, seconds': one.wait('from-two')}

    @step('3_later_change')
    def _():
        one.add('later'); return {'seconds': two.wait('later')}

    @step('4_after_restart')
    def _():
        two.stop()
        for f in two.profile.rglob('Preferences'):  # sync must not switch on Google's collection of visited addresses
            assert not json.loads(f.read_text(encoding='utf-8')).get('url_keyed_anonymized_data_collection', {}).get('enabled'), 'visited addresses may be collected'
        one.add('while-off'); time.sleep(5); two.start()
        s = two.wait('while-off'); two.add('after-restart')
        return {'caught up, seconds': s, 'and back, seconds': one.wait('after-restart')}

    @step('4b_quick_shift')
    def _():
        def until(what, seconds=90):
            t = time.time()
            while time.time() - t < seconds:
                if what(): return round(time.time() - t, 1)
                time.sleep(0.5)
            raise AssertionError('Quick Shift page: ' + ' | '.join(c.flow.locator('main').inner_text()[:300] for c in (one, two)))
        def open_page(c): c.flow = c.tab(FLOW)
        def sees(c, text): return lambda: text in c.flow.locator('#items').inner_text()
        def send(c, text): c.flow.fill('#text', text); c.flow.click('#go')
        open_page(one); open_page(two); r = {}
        r['find each other, seconds'] = until(lambda: 'Computer two' in one.flow.locator('#devices').inner_text() and 'Computer one' in two.flow.locator('#devices').inner_text())
        shot('4b_devices')
        send(one, 'https://example.com/shifted'); r['one to two, seconds'] = until(sees(two, 'example.com/shifted'))
        send(two, 'text from two'); r['two to one, seconds'] = until(sees(one, 'text from two'))
        # Big enough to go to the server in one large piece, and sent as the page would.
        one.flow.evaluate("() => chrome.send('flowSend', [document.getElementById('to').value, 'text', 'long one ' + 'x'.repeat(900000)])")
        r['900 KB, seconds'] = until(sees(two, 'long one'))
        until(lambda: 'Sending' not in one.flow.locator('#items').inner_text())
        shot('4b_items')
        # A file larger than one message, picked in the system's own window.
        import pyautogui
        sent = work / 'shift-photo.bin'; sent.write_bytes(os.urandom(5_000_000))
        saved = Path.home() / 'Downloads' / sent.name; saved.unlink(missing_ok=True)
        one.flow.bring_to_front(); one.flow.click('#files')
        if sys.platform == 'win32':  # a busy machine can take a while to open it
            import ctypes
            for _ in range(60):
                if ctypes.windll.user32.FindWindowW(None, 'Open'): break
                time.sleep(1)
        time.sleep(4); shot('4b_picker')
        if sys.platform == 'darwin':  # two Slicks are open, so click the file window before typing into it
            pyautogui.click(356, 400); time.sleep(1); pyautogui.hotkey('command', 'shift', 'g', interval=0.1); time.sleep(3)
        pyautogui.write(str(sent), interval=0.05); time.sleep(2); shot('4b_typed'); pyautogui.press('enter'); time.sleep(3)
        if sys.platform == 'darwin': shot('4b_chosen'); pyautogui.press('enter')
        r['5 MB file, seconds'] = until(lambda: saved.exists() and saved.stat().st_size == 5_000_000 and saved.read_bytes() == sent.read_bytes())
        until(sees(two, sent.name)); shot('4b_file')
        two.stop(); send(one, 'sent while two was closed'); until(lambda: 'Sending' not in one.flow.locator('#items').inner_text())
        two.start(); open_page(two); r['after opening two, seconds'] = until(sees(two, 'sent while two was closed'))
        assert two.flow.locator('#items').inner_text().count('example.com/shifted') == 1, 'something arrived twice'
        return r

    @step('5_removal')
    def _():
        one.marks.evaluate("async () => { for (const b of await chrome.bookmarks.search({title: 'later'})) await chrome.bookmarks.remove(b.id); }")
        return {'seconds': two.wait('later', 0)}

    @step('6_signed_out')
    def _():
        pg = one.tab(PAGE); pg.wait_for_selector('#list button'); shot('6_computers')
        pg.click('#list button'); time.sleep(3)
        one.add('secret-after'); time.sleep(75)
        assert not two.has('secret-after'), 'a signed-out computer still gets changes'
        other = two.tab(PAGE); assert other.is_visible('#enter'), 'does not say it is signed out'
        return other.locator('#enter-about').inner_text()

    @step('7_server_saw_nothing')
    def _():
        blob = b''.join(f.read_bytes() for f in data.iterdir() if f.name != 'invite.txt')
        found = [w for w in (b'example.com', b'from-one', b'text from two', b'long one', b'test.driver', b'Computer one', PASSWORD.encode()) if w in blob]
        assert not found, found
        return f'{len(blob)} bytes, nothing readable'

    for c in (one, two):
        try: c and c.stop()
        except Exception: pass
server.kill()
(out / 'results.json').write_text(json.dumps(results, indent=2))
sys.exit(1 if failed else 0)
