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
            f'--window-position={self.n * 60},0', '--no-default-browser-check', '--enable-logging', '--disable-features=PriceInsights', '--v=1', '--vmodule=*private_sync*=2,*sync_vault*=2,*slick*=2', '--use-mock-keychain', '--ignore-certificate-errors',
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

    @step('4_look')
    def _():
        ID = PAGE.split('/')[2]; found = []
        def prefs(when):
            for n in ('Preferences', 'Secure Preferences'):
                f = two.profile / 'Default' / n
                if not f.exists(): continue
                e = json.loads(f.read_text(encoding='utf-8')).get('extensions', {}).get('settings', {}).get(ID)
                if e: e.pop('manifest', None); found.append([when, n, e])
        def ask(when):
            pg = two.tab(PAGE)
            found.append([when, 'message', pg.evaluate("Promise.race([chrome.runtime.sendMessage('changed').then(r => 'reply ' + r, e => 'error ' + e), new Promise(r => setTimeout(() => r('silence'), 8000))])")])
            found.append([when, 'alarms', pg.evaluate("chrome.alarms.getAll()")]); found.append([when, 'state', pg.evaluate("chrome.storage.local.get('account')")]); pg.close()
        prefs('running, signed in')
        for i in range(3):
            two.stop(); time.sleep(3); prefs(f'closed {i}')
            (out / f'log-{i}.txt').write_bytes((two.profile / 'chrome_debug.log').read_bytes())
            two.start(); time.sleep(5); prefs(f'opened {i}'); ask(f'opened {i}'); time.sleep(35)
        (out / 'look.json').write_text(json.dumps(found, indent=1))
        return 'see look.json'

    for c in (one, two):
        try: c and c.stop()
        except Exception: pass
server.kill()
(out / 'results.json').write_text(json.dumps(results, indent=2))
sys.exit(1 if failed else 0)
