// Slick accounts. Stores what a person's own devices have already encrypted, and hands it back to them.
//
// What this program never gets: the person's name for the account, the password, or any key that opens
// their data. A device sends a proof made from the password (see PROTOCOL.md); only a hash of it is kept.
// It keeps no addresses and writes no log. Nothing to install: Node's own SQLite holds everything.
//
// Listens on this machine only; Caddy puts it on the web.
//   node accounts.js serve  <folder> [port]
//   node accounts.js invite <folder> [how many]    prints one-time codes for making an account
//   node accounts.js stats  <folder>
'use strict';
const http = require('http'), fs = require('fs'), path = require('path'), crypto = require('crypto');
const { DatabaseSync } = require('node:sqlite');

const LIMITS = {
  json: 16 * 1024,
  object: 16 * 1024 * 1024 + 64,       // the largest piece the browser's sync engine writes
  sealed: 2 * 1024 * 1024 + 4096,      // one Quick Shift message
  account: 1024 * 1024 * 1024,         // everything one account may store
  total: 50 * 1024 * 1024 * 1024,      // everything this server may store
  accounts: 25,
  devices: 20,
  objects: 20000,
  shifting: 256 * 1024 * 1024,         // Quick Shift's part of that, so it can't crowd out sync
  waiting: 2000,                       // Quick Shift messages waiting for one device
  uploads: 8, uploadsEach: 2,          // large requests read into memory at the same time, in all and per account
  downloads: 16, downloadsEach: 4,     // the same for large answers
  strangers: 60, strangersEach: 6,     // requests being read from people who haven't proved who they are
};
const DAY = 86400;
const SHIFT_LIFE = 30 * DAY;           // same as Quick Shift between devices
const DEVICE_LIFE = 180 * DAY;         // a device unseen this long must sign in again
const INVITE_LIFE = 14 * DAY;
const STALL = Number(process.env.SLICK_STALL_MS || 30000);
const WAIT = Number(process.env.SLICK_WAIT_MS || 25000);

const now = () => Math.floor(Date.now() / 1000);
const sha = b => crypto.createHash('sha256').update(b).digest();
const HEX64 = /^[0-9a-f]{64}$/, HEX32 = /^[0-9a-f]{32}$/;
const UUID = /^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$/;
const OBJECT = /^[A-Za-z0-9][A-Za-z0-9._-]{0,63}$/;
const B64 = /^[A-Za-z0-9+/]+={0,2}$/;

class Refuse extends Error { constructor(code, why) { super(why); this.code = code; this.why = why; } }
const refuse = (code, why) => { throw new Refuse(code, why); };

// ---- Storage ----
function open(folder) {
  fs.mkdirSync(folder, { recursive: true });
  const db = new DatabaseSync(path.join(folder, 'accounts.db'));
  db.exec(`
    PRAGMA journal_mode = WAL; PRAGMA synchronous = FULL; PRAGMA foreign_keys = ON;
    PRAGMA busy_timeout = 5000; PRAGMA secure_delete = ON;
    CREATE TABLE IF NOT EXISTS account (
      id INTEGER PRIMARY KEY AUTOINCREMENT, user TEXT UNIQUE NOT NULL,
      auth BLOB NOT NULL, box BLOB NOT NULL, rauth BLOB NOT NULL, rbox BLOB NOT NULL,
      made INTEGER NOT NULL, used INTEGER NOT NULL DEFAULT 0) STRICT;
    CREATE TABLE IF NOT EXISTS device (
      id TEXT PRIMARY KEY, account INTEGER NOT NULL REFERENCES account(id) ON DELETE CASCADE,
      token BLOB UNIQUE NOT NULL, sealed BLOB NOT NULL, made INTEGER NOT NULL, seen INTEGER NOT NULL) STRICT;
    CREATE TABLE IF NOT EXISTS vault (
      account INTEGER PRIMARY KEY REFERENCES account(id) ON DELETE CASCADE,
      uuid TEXT NOT NULL, name BLOB NOT NULL, change INTEGER NOT NULL DEFAULT 0) STRICT;
    CREATE TABLE IF NOT EXISTS object (
      account INTEGER NOT NULL REFERENCES account(id) ON DELETE CASCADE,
      id TEXT NOT NULL, rev TEXT NOT NULL, epoch INTEGER, data BLOB NOT NULL,
      PRIMARY KEY (account, id)) STRICT;
    CREATE TABLE IF NOT EXISTS shift (
      n INTEGER PRIMARY KEY AUTOINCREMENT,
      account INTEGER NOT NULL REFERENCES account(id) ON DELETE CASCADE,
      sender TEXT NOT NULL, target TEXT NOT NULL REFERENCES device(id) ON DELETE CASCADE,
      made INTEGER NOT NULL, data BLOB NOT NULL) STRICT;
    CREATE INDEX IF NOT EXISTS shift_target ON shift(target, n);
    CREATE TABLE IF NOT EXISTS invite (code BLOB PRIMARY KEY, until INTEGER NOT NULL) STRICT;
  `);
  return db;
}

function makeInvites(db, count) {
  const out = [];
  for (let i = 0; i < count; i++) {
    // 20 characters without look-alikes: about 98 bits.
    const abc = 'ABCDEFGHJKMNPQRSTVWXYZ23456789';
    const code = Array.from({ length: 20 }, () => abc[crypto.randomInt(abc.length)]).join('');
    db.prepare('INSERT INTO invite VALUES (?, ?)').run(sha(code), now() + INVITE_LIFE);
    out.push(code.match(/.{5}/g).join('-'));
  }
  return out;
}

// ---- Slowing down guesses. In memory only, scrambled, and forgotten every hour. ----
class Brakes {
  constructor() { this.fresh(); }
  fresh() { this.salt = crypto.randomBytes(16); this.kinds = new Map(); }
  of(kind) { return this.kinds.get(kind) || this.kinds.set(kind, new Map()).get(kind); }
  key(who) { return crypto.createHmac('sha256', this.salt).update(who).digest('base64'); }
  // Counts one and says whether it is still within `most` this hour. A table
  // that is full stops newcomers instead of letting them go uncounted.
  take(kind, who, most) {
    const counts = this.of(kind), k = this.key(who), n = (counts.get(k) || 0) + 1;
    if (counts.size >= 100000 && n === 1) return false;
    counts.set(k, n);
    return n <= most;
  }
  full(kind, who, most) {
    const counts = this.of(kind), n = counts.get(this.key(who));
    return n === undefined ? counts.size >= 100000 : n >= most;
  }
}
// How many of something are going on, in all and for one sender or account.
class Slots {
  constructor(all, each) { this.all = all; this.each = each; this.open = 0; this.by = new Map(); }
  // Returns what gives the place back; calling it twice does nothing.
  take(who) {
    const n = this.by.get(who) || 0;
    if (this.open >= this.all || n >= this.each) refuse(503, 'busy');
    this.open++; this.by.set(who, n + 1);
    let held = true;
    return () => {
      if (!held) return;
      held = false; this.open--;
      const left = this.by.get(who) - 1;
      if (left) this.by.set(who, left); else this.by.delete(who);
    };
  }
}
// One home or phone often has a whole IPv6 /64, so that counts as one sender.
function network(ip) {
  if (!ip.includes(':') || ip.startsWith('::ffff:')) return ip;
  const [head, tail] = ip.split('::'), a = head ? head.split(':') : [], b = tail ? tail.split(':') : [];
  const all = tail === undefined ? a : [...a, ...Array(Math.max(0, 8 - a.length - b.length)).fill('0'), ...b];
  return all.slice(0, 4).map(x => parseInt(x || '0', 16).toString(16)).join(':');
}

function serve(folder, port, ready) {
  const db = open(folder), brakes = new Brakes();
  const q = {};
  const sql = text => q[text] || (q[text] = db.prepare(text));
  const tx = work => {
    db.exec('BEGIN IMMEDIATE');
    try { const r = work(); db.exec('COMMIT'); return r; } catch (e) { db.exec('ROLLBACK'); throw e; }
  };
  const uploads = new Slots(LIMITS.uploads, LIMITS.uploadsEach), downloads = new Slots(LIMITS.downloads, LIMITS.downloadsEach),
    strangers = new Slots(LIMITS.strangers, LIMITS.strangersEach);
  // Bytes stored are counted once at the start and then kept up to date.
  const usedBy = new Map();
  const count = id => sql(`SELECT (SELECT COALESCE(SUM(LENGTH(data)),0) FROM object WHERE account = ?1)
    + (SELECT COALESCE(SUM(LENGTH(data)),0) FROM shift WHERE account = ?1) AS n`).get(id).n;
  for (const { id } of sql('SELECT id FROM account').all()) usedBy.set(id, count(id));
  const room = (id, more) => {
    if ((usedBy.get(id) || 0) + more > LIMITS.account) refuse(507, 'full');
    let all = more; for (const n of usedBy.values()) all += n;
    if (all > LIMITS.total) refuse(507, 'full');
  };
  const recount = id => { if (sql('SELECT 1 FROM account WHERE id = ?').get(id)) usedBy.set(id, count(id)); else usedBy.delete(id); };

  // Changes when a computer joins, leaves or writes something about itself.
  const directory = account => {
    const h = crypto.createHash('sha256');
    for (const r of sql('SELECT id, sealed FROM device WHERE account = ? ORDER BY id').all(account)) h.update(r.id).update(sha(r.sealed));
    return h.digest('hex').slice(0, 32);
  };

  // Requests that wait for news, by account.
  const waiting = new Map();
  const wake = account => { for (const f of [...(waiting.get(account) || [])]) f(); };

  function tidy() {
    const t = now();
    const touched = sql('SELECT DISTINCT account FROM shift WHERE made < ?').all(t - SHIFT_LIFE).map(r => r.account);
    sql('DELETE FROM shift WHERE made < ?').run(t - SHIFT_LIFE);
    for (const r of sql('SELECT DISTINCT account FROM device WHERE seen < ?').all(t - DEVICE_LIFE)) touched.push(r.account);
    sql('DELETE FROM device WHERE seen < ?').run(t - DEVICE_LIFE);
    sql('DELETE FROM invite WHERE until < ?').run(t);
    for (const id of new Set(touched)) recount(id);
  }
  tidy();
  const timers = [setInterval(() => brakes.fresh(), 3600e3), setInterval(() => { try { tidy(); } catch {} }, 6 * 3600e3)];
  timers.forEach(t => t.unref());

  // ---- Reading what was sent ----
  function body(req, most) {
    const said = Number(req.headers['content-length']);
    if (!Number.isInteger(said) || said < 0) refuse(411, 'length');
    if (said > most) refuse(413, 'size');
    return new Promise((ok, no) => {
      const parts = []; let size = 0;
      // Someone who stops sending gives up their place.
      const idle = setTimeout(() => req.destroy(), STALL);
      req.on('close', () => clearTimeout(idle));
      req.on('data', c => { idle.refresh(); size += c.length; if (size > most) { no(new Refuse(413, 'size')); req.destroy(); } else parts.push(c); });
      req.on('end', () => ok(Buffer.concat(parts)));
      req.on('error', () => no(new Refuse(400, 'cut')));
      req.on('close', () => no(new Refuse(400, 'cut')));
    });
  }
  async function big(req, most, account) {
    const done = uploads.take(account);
    try { return await body(req, most); } finally { done(); }
  }
  // Holds a place until the answer is out, and drops whoever stops taking it.
  function large(res, account, data) {
    if (data.length > 65536) { res.on('close', downloads.take(account)); res.setTimeout(STALL, () => res.destroy()); }
    return data;
  }
  async function json(req) {
    // Large uploads may take minutes on a slow line; these few bytes may not.
    const late = setTimeout(() => req.destroy(), 15e3);
    let v; try { v = JSON.parse((await body(req, LIMITS.json)).toString('utf8')); } catch (e) { if (e instanceof Refuse) throw e; } finally { clearTimeout(late); }
    if (!v || typeof v !== 'object' || Array.isArray(v)) refuse(400, 'json');
    return v;
  }
  const hex = v => typeof v === 'string' && HEX64.test(v) ? v : refuse(400, 'field');
  const proof = v => sha(Buffer.from(hex(v), 'hex'));
  const b64 = (v, least, most) => {
    if (typeof v !== 'string' || v.length > most * 2 || !B64.test(v)) refuse(400, 'field');
    const b = Buffer.from(v, 'base64');
    return b.length >= least && b.length <= most ? b : refuse(400, 'field');
  };
  // A 32-byte key sealed with AES-256-GCM: 12 + 32 + 16.
  const box = v => b64(v, 60, 60);

  // ---- Who is asking ----
  const from = req => network(String(req.headers['x-forwarded-for'] || '').split(',').pop().trim() || req.socket.remoteAddress);
  function device(req) {
    const m = /^Bearer ([A-Za-z0-9_-]{43})$/.exec(req.headers.authorization || '');
    const d = m && sql('SELECT id, account, seen FROM device WHERE token = ?').get(sha(m[1]));
    if (!d) {
      if (!brakes.take('token', from(req), 300)) refuse(429, 'slow');
      refuse(401, 'signin');
    }
    if (now() - d.seen > 3600) sql('UPDATE device SET seen = ? WHERE id = ?').run(now(), d.id);
    return d;
  }
  const same = (a, b) => a.length === b.length && crypto.timingSafeEqual(a, b);
  const NOBODY = crypto.randomBytes(32);
  // `what` is 'auth' (from the password) or 'rauth' (from the recovery code).
  function check(req, user, given, what) {
    const who = from(req);
    if (brakes.full('bad', who, 20) || what === 'auth' && brakes.full('bad user', user, 600)) refuse(429, 'slow');
    const a = sql('SELECT * FROM account WHERE user = ?').get(user);
    const right = same(given, Buffer.from(a ? a[what] : NOBODY));
    if (!a || !right) {
      brakes.take('bad', who, 0);
      // Counted per account only where there is one. The limit is high, so that a
      // stranger who knows a name can't easily keep its owner out, and the
      // recovery code, which can't be guessed, has none.
      if (a && what === 'auth') brakes.take('bad user', user, 0);
      refuse(403, 'wrong');
    }
    return a;
  }
  function addDevice(account, sealed) {
    if (sql('SELECT COUNT(*) AS n FROM device WHERE account = ?').get(account).n >= LIMITS.devices) refuse(409, 'devices');
    const id = crypto.randomBytes(16).toString('hex'), token = crypto.randomBytes(32).toString('base64url');
    sql('INSERT INTO device VALUES (?, ?, ?, ?, ?, ?)').run(id, account, sha(token), sealed, now(), now());
    return { device: id, token };
  }
  const sealedDevice = v => b64(v, 29, 4096);

  const routes = {
    // ---- The account itself ----
    'POST signup': async (req) => {
      if (!brakes.take('signup', from(req), 20)) refuse(429, 'slow');
      const v = await json(req);
      const user = hex(v.user), auth = proof(v.auth), rauth = proof(v.rauth), b = box(v.box), rb = box(v.rbox);
      const sealed = sealedDevice(v.device);
      const invite = sha(String(v.invite || '').toUpperCase().replace(/[^A-Z0-9]/g, '').slice(0, 40));
      const out = tx(() => {
        if (!sql('SELECT 1 FROM invite WHERE code = ? AND until >= ?').get(invite, now())) refuse(403, 'invite');
        if (sql('SELECT 1 FROM account WHERE user = ?').get(user)) refuse(409, 'taken');
        if (sql('SELECT COUNT(*) AS n FROM account').get().n >= LIMITS.accounts) refuse(507, 'full');
        sql('DELETE FROM invite WHERE code = ?').run(invite);
        const id = Number(sql('INSERT INTO account (user, auth, box, rauth, rbox, made) VALUES (?, ?, ?, ?, ?, ?)')
          .run(user, auth, b, rauth, rb, now()).lastInsertRowid);
        usedBy.set(id, 0);
        return addDevice(id, sealed);
      });
      return out;
    },
    'POST signin': async (req) => {
      const v = await json(req), user = hex(v.user), given = proof(v.auth), sealed = v.device === undefined ? null : sealedDevice(v.device);
      const a = check(req, user, given, 'auth');
      // Without a device this only hands back the sealed key, so that the device can seal its own name first.
      const added = sealed ? addDevice(a.id, sealed) : {};
      if (sealed) wake(a.id);
      return { box: Buffer.from(a.box).toString('base64'), ...added };
    },
    'POST recover': async (req) => {
      const v = await json(req);
      const a = check(req, hex(v.user), proof(v.rauth), 'rauth');
      return { rbox: Buffer.from(a.rbox).toString('base64') };
    },
    // A new password, proved with the old one or with the recovery code. Every device is signed out.
    'POST password': async (req) => {
      const v = await json(req), user = hex(v.user);
      const auth = proof(v.newAuth), b = box(v.newBox), rauth = proof(v.newRauth), rb = box(v.newRbox);
      const a = v.auth !== undefined ? check(req, user, proof(v.auth), 'auth') : check(req, user, proof(v.rauth), 'rauth');
      const sealed = sealedDevice(v.device);
      const out = tx(() => {
        sql('UPDATE account SET auth = ?, box = ?, rauth = ?, rbox = ? WHERE id = ?').run(auth, b, rauth, rb, a.id);
        sql('DELETE FROM device WHERE account = ?').run(a.id);
        return addDevice(a.id, sealed);
      });
      recount(a.id); wake(a.id);
      return out;
    },
    'POST delete': async (req) => {
      const v = await json(req);
      const a = check(req, hex(v.user), proof(v.auth), 'auth');
      sql('DELETE FROM account WHERE id = ?').run(a.id);
      usedBy.delete(a.id); wake(a.id);
    },

    // ---- Devices ----
    'GET devices': async (req) => {
      const d = device(req);
      return { me: d.id, devices: sql('SELECT id, sealed, made, seen FROM device WHERE account = ? ORDER BY made').all(d.account)
        .map(r => ({ id: r.id, sealed: Buffer.from(r.sealed).toString('base64'), made: r.made, seen: r.seen })) };
    },
    'POST device': async (req) => {
      const d = device(req), v = await json(req);
      sql('UPDATE device SET sealed = ? WHERE id = ?').run(sealedDevice(v.device), d.id);
      wake(d.account);
    },
    // Signs a device out: this one, or another of the same account.
    'POST signout': async (req) => {
      const d = device(req), v = await json(req);
      const id = v.device === undefined ? d.id : typeof v.device === 'string' && HEX32.test(v.device) ? v.device : refuse(400, 'field');
      if (!sql('DELETE FROM device WHERE id = ? AND account = ?').run(id, d.account).changes) refuse(404, 'none');
      recount(d.account); wake(d.account);
    },

    // ---- The browser's encrypted sync data ----
    'GET vault': async (req) => {
      const d = device(req), v = sql('SELECT uuid, name, change FROM vault WHERE account = ?').get(d.account);
      return { vault: v ? { uuid: v.uuid, name: Buffer.from(v.name).toString('base64'), change: v.change } : null };
    },
    'POST vault': async (req) => {
      const d = device(req), v = await json(req);
      if (typeof v.uuid !== 'string' || !UUID.test(v.uuid)) refuse(400, 'field');
      const name = b64(v.name, 29, 1024);
      return tx(() => {
        const old = sql('SELECT uuid FROM vault WHERE account = ?').get(d.account);
        if (old && old.uuid !== v.uuid) refuse(409, 'exists');
        if (!old) sql('INSERT INTO vault (account, uuid, name) VALUES (?, ?, ?)').run(d.account, v.uuid, name);
        return {};
      });
    },
    'GET object': async (req, url, res) => {
      const d = device(req), id = objectId(url, d);
      const o = sql('SELECT rev, data FROM object WHERE account = ? AND id = ?').get(d.account, id);
      if (!o) refuse(404, 'none');
      res.setHeader('X-Revision', o.rev);
      return large(res, d.account, Buffer.from(o.data));
    },
    // ?if=<revision> replaces that revision only; without it the object must not exist yet.
    'PUT object': async (req, url) => {
      const d = device(req), id = objectId(url, d), expected = url.searchParams.get('if'), e = url.searchParams.get('epoch');
      const epoch = e === null ? null : /^\d{1,10}$/.test(e) ? Number(e) : refuse(400, 'field');
      const data = await big(req, LIMITS.object, d.account);
      if (!data.length) refuse(400, 'empty');
      const rev = crypto.randomBytes(16).toString('hex');
      tx(() => {
        device(req); objectId(url, d);  // still signed in after the upload
        const old = sql('SELECT rev, LENGTH(data) AS n FROM object WHERE account = ? AND id = ?').get(d.account, id);
        if (expected === null ? old : !old || old.rev !== expected) refuse(409, 'changed');
        if (!old && sql('SELECT COUNT(*) AS n FROM object WHERE account = ?').get(d.account).n >= LIMITS.objects) refuse(507, 'full');
        room(d.account, data.length - (old ? old.n : 0));
        sql('INSERT OR REPLACE INTO object VALUES (?, ?, ?, ?, ?)').run(d.account, id, rev, epoch, data);
        // Only the head can be replaced; everything else is written once. A new head is news for the others.
        if (epoch === null) sql('UPDATE vault SET change = change + 1 WHERE account = ?').run(d.account);
        usedBy.set(d.account, (usedBy.get(d.account) || 0) + data.length - (old ? old.n : 0));
      });
      if (epoch === null) wake(d.account);
      return { rev };
    },
    'POST collect': async (req) => {
      const d = device(req), v = await json(req);
      if (!Number.isInteger(v.before) || v.before < 0) refuse(400, 'field');
      const vault = sql('SELECT uuid FROM vault WHERE account = ?').get(d.account);
      if (!vault || vault.uuid !== v.uuid) refuse(404, 'none');
      sql('DELETE FROM object WHERE account = ? AND epoch IS NOT NULL AND epoch < ?').run(d.account, v.before);
      recount(d.account);
    },

    // ---- Quick Shift: messages already sealed for one device ----
    'POST shift': async (req, url) => {
      const d = device(req), to = url.searchParams.get('to') || '';
      const known = () => HEX32.test(to) && to !== d.id && sql('SELECT 1 FROM device WHERE id = ? AND account = ?').get(to, d.account) || refuse(404, 'none');
      known();
      const data = await big(req, LIMITS.sealed, d.account);
      if (!data.length) refuse(400, 'empty');
      const n = tx(() => {
        device(req); known();
        if (sql('SELECT COUNT(*) AS n FROM shift WHERE target = ?').get(to).n >= LIMITS.waiting ||
            sql('SELECT COALESCE(SUM(LENGTH(data)),0) AS n FROM shift WHERE account = ?').get(d.account).n + data.length > LIMITS.shifting) refuse(507, 'full');
        room(d.account, data.length);
        const n = Number(sql('INSERT INTO shift (account, sender, target, made, data) VALUES (?, ?, ?, ?, ?)')
          .run(d.account, d.id, to, now(), data).lastInsertRowid);
        usedBy.set(d.account, (usedBy.get(d.account) || 0) + data.length);
        return n;
      });
      wake(d.account);
      return { n };
    },
    // The oldest message waiting for this device after number `after`.
    'GET shift': async (req, url, res) => {
      const d = device(req), after = Number(url.searchParams.get('after') || 0);
      if (!Number.isSafeInteger(after) || after < 0) refuse(400, 'field');
      const m = sql('SELECT n, sender, data FROM shift WHERE target = ? AND n > ? ORDER BY n LIMIT 1').get(d.id, after);
      if (!m) return undefined;
      res.setHeader('X-Number', String(m.n)); res.setHeader('X-Sender', m.sender);
      return large(res, d.account, Buffer.from(m.data));
    },
    'POST shift-done': async (req) => {
      const d = device(req), v = await json(req);
      if (!Number.isSafeInteger(v.n)) refuse(400, 'field');
      sql('DELETE FROM shift WHERE target = ? AND n = ?').run(d.id, v.n);
      recount(d.account);
    },
    // Answers when something is new, or after WAIT. `change`, `shift` and `devices` are what the device already has.
    'GET news': async (req, url, res) => {
      const d = device(req), had = Number(url.searchParams.get('change') || 0), n = Number(url.searchParams.get('shift') || 0), known = url.searchParams.get('devices');
      if (!Number.isSafeInteger(had) || !Number.isSafeInteger(n)) refuse(400, 'field');
      const look = () => ({
        change: (sql('SELECT change FROM vault WHERE account = ?').get(d.account) || { change: 0 }).change,
        shift: (sql('SELECT MAX(n) AS n FROM shift WHERE target = ?').get(d.id).n) || 0,
        devices: directory(d.account),
      });
      let v = look();
      // Others on the account wake this too, so it goes on waiting until there is something for this device.
      const until = Date.now() + WAIT;
      while (url.searchParams.get('wait') === '1' && !res.destroyed && Date.now() < until
          && v.change === had && v.shift <= n && (known === null || v.devices === known)) {
        const mine = waiting.get(d.account) || waiting.set(d.account, new Set()).get(d.account);
        if (mine.size >= LIMITS.devices * 2) refuse(429, 'slow');
        await new Promise(done => {
          const end = () => { clearTimeout(timer); res.off('close', end); mine.delete(end); if (!mine.size && waiting.get(d.account) === mine) waiting.delete(d.account); done(); };
          const timer = setTimeout(end, Math.max(1, until - Date.now()));
          mine.add(end); res.once('close', end);
        });
        device(req);
        v = look();
      }
      return v;
    },
  };
  function objectId(url, d) {
    const id = url.searchParams.get('id') || '', uuid = url.searchParams.get('vault') || '';
    if (!OBJECT.test(id)) refuse(400, 'field');
    const v = sql('SELECT uuid FROM vault WHERE account = ?').get(d.account);
    if (!v || v.uuid !== uuid) refuse(404, 'vault');
    return id;
  }

  // Requests without a token.
  const OPEN = new Set(['signup', 'signin', 'recover', 'password', 'delete']);
  const server = http.createServer(async (req, res) => {
    res.setHeader('Cache-Control', 'no-store'); res.setHeader('X-Content-Type-Options', 'nosniff');
    const send = (code, type, data) => {
      if (res.headersSent || res.destroyed) return;
      const b = data === undefined ? Buffer.alloc(0) : data;
      if (type) res.setHeader('Content-Type', type);
      // Whoever got an answer before finishing the question is done here.
      if (!req.complete) res.setHeader('Connection', 'close');
      res.writeHead(code, { 'Content-Length': b.length });
      if (b.length <= 65536) return void res.end(b);
      // In pieces, or Windows takes the whole answer into its own memory at once
      // and the place in the queue is given back before anyone has read it.
      let at = 0;
      const more = () => {
        while (at < b.length) if (!res.write(b.subarray(at, at += 65536))) return;
        res.off('drain', more); res.end();
      };
      res.on('drain', more); more();
    };
    try {
      const url = new URL(req.url, 'http://x');
      if (req.method === 'GET' && url.pathname === '/account/health') return send(204);
      const route = url.pathname.startsWith('/account/v1/') && Object.hasOwn(routes, `${req.method} ${url.pathname.slice(12)}`)
        && routes[`${req.method} ${url.pathname.slice(12)}`];
      if (!route) return send(404);
      const open = OPEN.has(url.pathname.slice(12)) ? strangers.take(from(req)) : null;
      let out;
      try { out = await route(req, url, res); } finally { if (open) open(); }
      if (out === undefined) send(204);
      else if (Buffer.isBuffer(out)) send(200, 'application/octet-stream', out);
      else send(200, 'application/json', Buffer.from(JSON.stringify(out)));
    } catch (e) {
      if (e instanceof Refuse) send(e.code, 'application/json', Buffer.from(JSON.stringify({ why: e.why })));
      else send(500, 'application/json', Buffer.from('{"why":"server"}'));
    }
  });
  server.headersTimeout = 10e3; server.requestTimeout = 600e3; server.keepAliveTimeout = 30e3; server.maxConnections = 800;
  server.on('close', () => { timers.forEach(clearInterval); db.close(); });
  server.listen(port, '127.0.0.1', () => ready && ready(server.address().port));
  return server;
}

module.exports = { open, makeInvites, serve, network, LIMITS };

if (require.main === module) {
  const [what, folder, extra] = process.argv.slice(2);
  if (!folder || !['serve', 'invite', 'stats'].includes(what)) {
    console.error('usage: node accounts.js serve|invite|stats <folder> [port or count]'); process.exit(1);
  }
  if (what === 'serve') serve(folder, Number(extra || 47821));
  else {
    const db = open(folder);
    if (what === 'invite') console.log(makeInvites(db, Math.min(Number(extra || 1), 20)).join('\n'));
    else console.log(db.prepare(`SELECT (SELECT COUNT(*) FROM account) AS accounts, (SELECT COUNT(*) FROM device) AS devices,
      (SELECT COALESCE(SUM(LENGTH(data)),0) FROM object) AS synced, (SELECT COALESCE(SUM(LENGTH(data)),0) FROM shift) AS shifting`).get());
    db.close();
  }
}
