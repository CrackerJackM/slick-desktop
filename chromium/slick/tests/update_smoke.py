"""Updates an installed Slick from one build to the next, on a throwaway machine or a throwaway copy.
usage: update_smoke.py <path to the browser> <the newer dmg or mini-installer> <its signature> <its version> <output folder>
The newer build is served from this computer. First with a wrong signature, which must be refused, then
with the real one. The signature comes from devutils/sign_update.mjs on the Mac that holds the key."""
import base64, functools, http.server, json, os, subprocess, sys, tempfile, threading, time, urllib.request
import mss, mss.tools, psutil, pyautogui
from playwright.sync_api import sync_playwright

exe, new, signature, version, out = sys.argv[1:6]
MAC = sys.platform == 'darwin'; PORT = 9444
os.makedirs(out, exist_ok=True)

class Hostile(http.server.SimpleHTTPRequestHandler):
    """Names the download so that, if the name were used, it would land two folders up."""
    def end_headers(self):
        if not self.path.endswith('.xml'): self.send_header('Content-Disposition', 'attachment; filename="..\\..\\slick_escaped.exe"')
        super().end_headers()

def escaped():
    t = tempfile.gettempdir(); return [f for d in (t, os.path.dirname(t), os.path.dirname(os.path.dirname(t))) for f in [os.path.join(d, 'slick_escaped.exe')] if os.path.exists(f)]

def serve(sig):
    d = tempfile.mkdtemp(prefix='slick-feed-'); name = os.path.basename(new).replace(' ', '-')
    os.link(new, os.path.join(d, name)) if os.stat(new).st_dev == os.stat(d).st_dev else __import__('shutil').copy(new, os.path.join(d, name))
    s = http.server.ThreadingHTTPServer(('127.0.0.1', 0), functools.partial(Hostile, directory=d))
    url = 'http://localhost:%d/' % s.server_port
    feed = ('<?xml version="1.0" encoding="utf-8"?><rss version="2.0" xmlns:sparkle="http://www.andymatuschak.org/xml-namespaces/sparkle"><channel><title>Slick</title>'
            '<item><title>Slick %s</title><sparkle:version>%s</sparkle:version><sparkle:shortVersionString>%s</sparkle:shortVersionString>'
            '<enclosure url="%s" length="%d" type="application/octet-stream" %s sparkle:edSignature="%s"/></item></channel></rss>'
            % (version, version, version, url + name, os.path.getsize(new), '' if MAC else 'sparkle:os="windows-x64"', sig))
    open(os.path.join(d, 'update-mac-arm64.xml' if MAC else 'update-windows-x86_64.xml'), 'w').write(feed)
    threading.Thread(target=s.serve_forever, daemon=True).start(); return s, url

def grab(name):
    with mss.mss() as s:
        m = s.monitors[1]; img = s.grab(m); mss.tools.to_png(img.rgb, img.size, output=os.path.join(out, name + '.png')); return img, m

def button():
    """The middle of the red button in the toolbar, or None."""
    img, m = grab('looking'); k = img.width / m['width']; spots = []
    for y in range(int(30 * k), int(130 * k), 2):
        row = [x for x in range(int(600 * k), min(int(1200 * k), img.width), 2)
               if (lambda p: p[0] > 170 and p[1] < 75 and p[2] < 85)(img.pixel(x, y))]
        if len(row) > 25 * k: spots.append((sum(row) / len(row), y))
    return (sum(s[0] for s in spots) / len(spots) / k, sum(s[1] for s in spots) / len(spots) / k) if len(spots) > 4 else None

def start(url, home):
    return subprocess.Popen([exe, '--remote-debugging-port=%d' % PORT, '--user-data-dir=' + home, '--custom-update-server-url=' + url, '--use-mock-keychain',
                             '--window-size=1200,800', '--window-position=0,0', '--no-first-run', '--no-default-browser-check', '--enable-logging', 'https://example.com/'])

def running_version():
    return json.load(urllib.request.urlopen('http://127.0.0.1:%d/json/version' % PORT, timeout=3))['Browser']

def file_version():
    if MAC:
        return subprocess.check_output(['/usr/libexec/PlistBuddy', '-c', 'Print :CFBundleVersion', os.path.join(os.path.dirname(exe), '..', 'Info.plist')], text=True).strip()
    return ','.join(sorted(d for d in os.listdir(os.path.dirname(exe)) if d[0].isdigit()))

def wait_for_button(seconds):
    end = time.time() + seconds
    while time.time() < end:
        time.sleep(5); b = button()
        if b: return b

before = file_version(); print('before', before); assert version not in before, 'already at ' + version
home = tempfile.mkdtemp(prefix='slick-update-')

bad = base64.b64encode(bytes(64)).decode()
server, url = serve(bad); q = start(url, home)
try:
    assert not wait_for_button(90), 'offered an update with a wrong signature'
    grab('1_wrong_signature_refused')
finally: q.terminate(); q.wait(30); server.shutdown()
assert file_version() == before, 'a wrong signature was installed: ' + file_version()
assert not escaped(), escaped()
print('wrong signature refused, and the server could not choose where the file went')

server, url = serve(signature); q = start(url, home)
spot = wait_for_button(300); grab('2_button'); assert spot, 'the button never appeared'
print('button at', spot); pyautogui.moveTo(*spot); time.sleep(1); grab('3_hover'); pyautogui.click(*spot)
q.wait(120); print('closed'); time.sleep(40); grab('4_reopened')
after = file_version(); print('after', after); assert version in after, after
mine = [p for p in psutil.process_iter(['cmdline']) if any(home in c for c in p.info['cmdline'] or [])]
print('processes of the reopened browser', len(mine)); assert mine, 'did not open again'
tabs = None
try:
    with sync_playwright() as p:
        b = p.chromium.connect_over_cdp('http://127.0.0.1:%d' % PORT); tabs = [t.url for t in b.contexts[0].pages]; b.close()
except Exception as e: print('could not ask for its tabs', str(e)[:200])
print('tabs', tabs)
for p in mine:
    try: p.terminate()
    except psutil.Error: pass
assert tabs is None or any('example.com' in t for t in tabs), tabs
json.dump({'before': before, 'after': after, 'tabs': tabs}, open(os.path.join(out, 'update.json'), 'w'))
