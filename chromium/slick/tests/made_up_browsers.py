"""Made-up profiles of other browsers, so Import can be tested without touching real ones.
usage: made_up_browsers.py <an empty folder to use as the home folder>   (on Windows it writes to the real
user folder, so it only runs on GitHub's throwaway machines)"""
import json, os, sqlite3, sys, time
home, style = sys.argv[1], ('mac' if sys.platform == 'darwin' else 'win')
if style == 'win' and not os.environ.get('GITHUB_ACTIONS'): sys.exit('only on a throwaway machine')
if os.path.realpath(home) == os.path.realpath(os.path.expanduser('~')) and style == 'mac': sys.exit('give it an empty folder')
M = os.path.join(home, 'Library/Application Support')
def chromium(root, profiles, cache=True):
    os.makedirs(root, exist_ok=True)
    ls = {'profile': {'info_cache': {d: {'name': n} for d, n in profiles}}} if cache else {'profile': {}}
    json.dump(ls, open(os.path.join(root, 'Local State'), 'w'))
    for d, n in profiles:
        p = os.path.join(root, d); os.makedirs(p, exist_ok=True); who = os.path.basename(root) + ' ' + n
        bm = lambda i, name, url: {'type': 'url', 'id': str(i), 'name': name, 'url': url, 'date_added': '13370000000000000'}
        f = lambda i, name, c: {'type': 'folder', 'id': str(i), 'name': name, 'children': c, 'date_added': '13370000000000000', 'date_modified': '0'}
        json.dump({'version': 1, 'roots': {'bookmark_bar': f(1, 'Bookmarks bar', [bm(5, who + ' bookmark', 'https://example.com/' + who.replace(' ', '-'))]),
            'other': f(2, 'Other bookmarks', []), 'synced': f(3, 'Mobile bookmarks', [])}}, open(os.path.join(p, 'Bookmarks'), 'w'))
        db = os.path.join(p, 'History')
        if os.path.exists(db): os.remove(db)
        c = sqlite3.connect(db); t = int((time.time() + 11644473600) * 1e6)
        c.executescript('''CREATE TABLE meta(key LONGVARCHAR NOT NULL UNIQUE PRIMARY KEY, value LONGVARCHAR);
          CREATE TABLE urls(id INTEGER PRIMARY KEY AUTOINCREMENT,url LONGVARCHAR,title LONGVARCHAR,visit_count INTEGER DEFAULT 0 NOT NULL,typed_count INTEGER DEFAULT 0 NOT NULL,last_visit_time INTEGER NOT NULL,hidden INTEGER DEFAULT 0 NOT NULL);
          CREATE TABLE visits(id INTEGER PRIMARY KEY,url INTEGER NOT NULL,visit_time INTEGER NOT NULL,from_visit INTEGER,transition INTEGER DEFAULT 0 NOT NULL,segment_id INTEGER,visit_duration INTEGER DEFAULT 0 NOT NULL);''')
        c.execute("INSERT INTO meta VALUES('version','70')")
        c.execute('INSERT INTO urls VALUES(1,?,?,2,1,?,0)', ('https://example.org/visited-' + who.replace(' ', '-'), who + ' visit', t))
        c.execute('INSERT INTO visits VALUES(1,1,?,0,805306369,0,0)', (t,)); c.commit(); c.close()
if style == 'mac':
    A = lambda *x: os.path.join(M, *x)
    opera, gx, firefox = A('com.operasoftware.Opera'), A('com.operasoftware.OperaGX'), A('Firefox')
    chrome, brave, edge, vivaldi = A('Google/Chrome'), A('BraveSoftware/Brave-Browser'), A('Microsoft Edge'), A('Vivaldi')
else:
    L, R = os.environ['LOCALAPPDATA'], os.environ['APPDATA']
    opera, gx, firefox = (os.path.join(R, *x) for x in (('Opera Software', 'Opera Stable'), ('Opera Software', 'Opera GX Stable'), ('Mozilla', 'Firefox')))
    chrome, brave, edge, vivaldi = (os.path.join(L, *x, 'User Data') for x in (('Google', 'Chrome'), ('BraveSoftware', 'Brave-Browser'), ('Microsoft', 'Edge'), ('Vivaldi',)))
chromium(chrome, [('Default', 'Person 1'), ('Profile 1', 'Made up')]); chromium(brave, [('Default', 'Person 1')])
chromium(edge, [('Default', 'Profile 1')]); chromium(vivaldi, [('Default', 'Person 1')])
chromium(opera, [('Default', 'Default')], cache=False); chromium(gx, [('Default', 'Default')], cache=False)
p = os.path.join(firefox, 'Profiles', 'abcd1234.default-release'); os.makedirs(p, exist_ok=True)
open(os.path.join(firefox, 'profiles.ini'), 'w').write('[Profile0]\nName=default-release\nIsRelative=1\nPath=Profiles/abcd1234.default-release\n\n[General]\nStartWithLastProfile=1\nVersion=2\n')
open(os.path.join(p, 'compatibility.ini'), 'w').write('[Compatibility]\nLastVersion=146.0_20261201000000/20261201000000\nLastPlatformDir=/Applications/Firefox.app/Contents/Resources\n')
db = os.path.join(p, 'places.sqlite')
if os.path.exists(db): os.remove(db)
c = sqlite3.connect(db); t = int(time.time() * 1e6)
c.executescript('''CREATE TABLE moz_places(id INTEGER PRIMARY KEY,url LONGVARCHAR,title LONGVARCHAR,rev_host LONGVARCHAR,visit_count INTEGER DEFAULT 0,hidden INTEGER DEFAULT 0 NOT NULL,typed INTEGER DEFAULT 0 NOT NULL,favicon_id INTEGER,frecency INTEGER DEFAULT -1 NOT NULL,last_visit_date INTEGER,guid TEXT);
  CREATE TABLE moz_historyvisits(id INTEGER PRIMARY KEY,from_visit INTEGER,place_id INTEGER,visit_date INTEGER,visit_type INTEGER,session INTEGER);
  CREATE TABLE moz_bookmarks(id INTEGER PRIMARY KEY,type INTEGER,fk INTEGER DEFAULT NULL,parent INTEGER,position INTEGER,title LONGVARCHAR,keyword_id INTEGER,folder_type TEXT,dateAdded INTEGER,lastModified INTEGER,guid TEXT);
  CREATE TABLE moz_keywords(id INTEGER PRIMARY KEY AUTOINCREMENT,keyword TEXT UNIQUE,place_id INTEGER,post_data TEXT);
  CREATE TABLE moz_items_annos(id INTEGER PRIMARY KEY,item_id INTEGER,anno_attribute_id INTEGER,content LONGVARCHAR);
  CREATE TABLE moz_anno_attributes(id INTEGER PRIMARY KEY,name VARCHAR(32));''')
c.execute('INSERT INTO moz_places VALUES(1,?,?,?,1,0,1,NULL,100,?,?)', ('https://example.com/firefox', 'Firefox bookmark', 'moc.elpmaxe.', t, 'a' * 12))
c.execute('INSERT INTO moz_historyvisits VALUES(1,0,1,?,1,0)', (t,))
for r in ((1, 2, None, 0, 0, '', 'root________'), (2, 2, None, 1, 0, 'menu', 'menu________'), (3, 2, None, 1, 1, 'toolbar', 'toolbar_____'), (4, 2, None, 1, 2, 'unfiled', 'unfiled_____'), (5, 1, 1, 3, 0, 'Firefox bookmark', 'bbbbbbbbbbbb')):
    c.execute('INSERT INTO moz_bookmarks VALUES(?,?,?,?,?,?,NULL,NULL,?,?,?)', r[:6] + (t, t, r[6]))
c.commit(); c.close()
if style == 'mac':  # Safari
    import plistlib
    d = os.path.join(home, 'Library/Safari'); os.makedirs(d, exist_ok=True)
    plistlib.dump({'Title': '', 'WebBookmarkType': 'WebBookmarkTypeList', 'Children': [{'Title': 'BookmarksBar', 'WebBookmarkType': 'WebBookmarkTypeList',
        'Children': [{'WebBookmarkType': 'WebBookmarkTypeLeaf', 'URLString': 'https://example.com/safari', 'URIDictionary': {'title': 'Safari bookmark'}}]}]}, open(os.path.join(d, 'Bookmarks.plist'), 'wb'))
