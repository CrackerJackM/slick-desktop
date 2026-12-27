// Checks accounts.js over real HTTP: node accounts-test.js
'use strict';
process.env.SLICK_WAIT_MS = '300'; process.env.SLICK_STALL_MS = '1500';
const fs = require('fs'), os = require('os'), path = require('path'), crypto = require('crypto'), http = require('http');
const { open, makeInvites, serve, network, LIMITS } = require('./accounts.js');
const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'slick-accounts-'));
let bad = 0, base = '';
const is = (name, got, want) => { const ok = JSON.stringify(got) === JSON.stringify(want); if (!ok) bad++; console.log(ok ? 'ok  ' : 'FAIL', name, ok ? '' : `got ${JSON.stringify(got)}, wanted ${JSON.stringify(want)}`); };
const h = () => crypto.randomBytes(32).toString('hex'), b = n => crypto.randomBytes(n).toString('base64');
let ip = '203.0.113.1';
async function call(method, where, { token, json, raw, from } = {}) {
  const headers = { 'X-Forwarded-For': from || ip };
  if (token) headers.Authorization = 'Bearer ' + token;
  const r = await fetch(base + where, { method, headers, body: raw || (json === undefined ? undefined : JSON.stringify(json)) });
  const buf = Buffer.from(await r.arrayBuffer()); let v; try { v = JSON.parse(buf.toString()); } catch {}
  return { code: r.status, v, buf, h: r.headers };
}
const code = async (...a) => (await call(...a)).code;

(async () => {
  const db = open(dir); const invites = makeInvites(db, 4); db.close();
  const server = serve(dir, 0, async port => { base = `http://127.0.0.1:${port}/account/v1/`; try { await run(server); } catch (e) { console.log('FAIL', e); bad++; }
    server.closeAllConnections(); server.close(() => { fs.rmSync(dir, { recursive: true }); console.log(bad ? `${bad} failed` : 'all passed'); process.exit(bad ? 1 : 0); }); });

  async function run() {
    const make = (over = {}) => ({ invite: invites[0], user: h(), auth: h(), rauth: h(), box: b(60), rbox: b(60), device: b(80), ...over });
    const a = make();
    is('no invite, no account', await code('POST', 'signup', { json: make({ invite: 'AAAAA-AAAAA' }) }), 403);
    is('odd field refused', await code('POST', 'signup', { json: make({ user: 'jack' }) }), 400);
    is('short box refused', await code('POST', 'signup', { json: make({ box: b(20) }) }), 400);
    const up = await call('POST', 'signup', { json: { ...a, invite: a.invite.toLowerCase().replace(/-/g, ' ') } });
    is('signup', up.code, 200); const A1 = up.v.token, a1 = up.v.device;
    is('an invite works once', await code('POST', 'signup', { json: make() }), 403);
    is('name taken', await code('POST', 'signup', { json: make({ invite: invites[1], user: a.user }) }), 409);
    const B = make({ invite: invites[1] }), bt = (await call('POST', 'signup', { json: B })).v;

    is('wrong password', (await call('POST', 'signin', { json: { user: a.user, auth: h() } })).v, { why: 'wrong' });
    is('unknown name looks the same', (await call('POST', 'signin', { json: { user: h(), auth: h() } })).v, { why: 'wrong' });
    is('recovery proof is not a password', await code('POST', 'signin', { json: { user: a.user, auth: a.rauth } }), 403);
    is('sign-in gives the sealed key only', (await call('POST', 'signin', { json: { user: a.user, auth: a.auth } })).v, { box: a.box });
    const in2 = await call('POST', 'signin', { json: { user: a.user, auth: a.auth, device: b(80) } });
    const A2 = in2.v.token, a2 = in2.v.device;
    is('second device', in2.code, 200);
    is('devices of one account only', (await call('GET', 'devices', { token: A1 })).v.devices.map(d => d.id).sort(), [a1, a2].sort());
    is('no token', await code('GET', 'devices'), 401);
    is('made-up token', await code('GET', 'devices', { token: 'x'.repeat(43) }), 401);

    const uuid = crypto.randomUUID(), obj = (id, q = '') => `object?vault=${uuid}&id=${id}${q}`;
    is('no vault yet', (await call('GET', 'vault', { token: A1 })).v, { vault: null });
    is('object without a vault', await code('PUT', obj('head'), { token: A1, raw: 'x' }), 404);
    is('make vault', await code('POST', 'vault', { token: A1, json: { uuid, name: b(40) } }), 200);
    is('again is fine', await code('POST', 'vault', { token: A2, json: { uuid, name: b(40) } }), 200);
    is('a second vault is not', await code('POST', 'vault', { token: A2, json: { uuid: crypto.randomUUID(), name: b(40) } }), 409);
    const w1 = await call('PUT', obj('head'), { token: A1, raw: 'one' });
    is('write if absent', w1.code, 200);
    is('not when present', await code('PUT', obj('head'), { token: A2, raw: 'two' }), 409);
    is('not over another revision', await code('PUT', obj('head', '&if=' + h().slice(0, 32)), { token: A2, raw: 'two' }), 409);
    is('replace needs it to exist', await code('PUT', obj('nothere', '&if=' + w1.v.rev), { token: A2, raw: 'two' }), 409);
    const race = await Promise.all([1, 2, 3, 4, 5].map(i => code('PUT', obj('head', '&if=' + w1.v.rev), { token: i % 2 ? A1 : A2, raw: 'r' + i })));
    is('one of five racing writes wins', race.sort(), [200, 409, 409, 409, 409]);
    const r = await call('GET', obj('head'), { token: A2 });
    is('read back', [r.code, r.buf.toString()[0], /^[0-9a-f]{32}$/.test(r.h.get('x-revision'))], [200, 'r', true]);
    is('missing object', await code('GET', obj('nope'), { token: A2 }), 404);
    is("another account's vault", await code('GET', obj('head'), { token: bt.token }), 404);
    is("writing there", await code('PUT', obj('head'), { token: bt.token, raw: 'x' }), 404);
    is('path tricks', await code('GET', obj('../head'), { token: A1 }), 400);
    const large = crypto.randomBytes(16 * 1024 * 1024);
    is('16 MB piece', await code('PUT', obj('big', '&epoch=1'), { token: A1, raw: large }), 200);
    is('comes back whole', (await call('GET', obj('big'), { token: A2 })).buf.equals(large), true);
    is('too large', await code('PUT', obj('big2', '&epoch=1'), { token: A1, raw: crypto.randomBytes(LIMITS.object + 1) }).catch(() => 413), 413);
    is('later piece', await code('PUT', obj('new', '&epoch=2'), { token: A1, raw: 'n' }), 200);
    is('collect', await code('POST', 'collect', { token: A1, json: { uuid, before: 2 } }), 204);
    is('old gone, new and head kept', [await code('GET', obj('big'), { token: A1 }), await code('GET', obj('new'), { token: A1 }), await code('GET', obj('head'), { token: A1 })], [404, 200, 200]);
    is('the browser names pages in capitals', await code('PUT', obj('A'.repeat(63) + '1', '&epoch=2'), { token: A1, raw: 'x' }), 200);
    is('capitals are their own object', await code('GET', obj('a'.repeat(63) + '1'), { token: A1 }), 404);

    const news = (await call('GET', 'news', { token: A2 })).v;
    is('head writes are counted', news.change, 2);
    const dirs = `news?wait=1&change=${news.change}&devices=${news.devices}`, held = call('GET', dirs, { token: A2 });
    await new Promise(r => setTimeout(r, 100));
    await call('POST', 'device', { token: A2, json: { device: Buffer.alloc(60, 9).toString('base64') } });
    is('a computer that changes is news', (await held).v.devices !== news.devices, true);
    let ended = false;
    const calm = call('GET', `news?wait=1&change=${news.change}`, { token: A2 }).then(() => { ended = true; });
    await new Promise(r => setTimeout(r, 60)); await call('POST', 'device', { token: A2, json: { device: Buffer.alloc(60, 8).toString('base64') } });
    await new Promise(r => setTimeout(r, 60)); is('what is not for it does not end its wait', ended, false); await calm;
    const waits = call('GET', `news?wait=1&change=${news.change}`, { token: A2 });
    const cur = (await call('GET', obj('head'), { token: A1 })).h.get('x-revision');
    await code('PUT', obj('head', '&if=' + cur), { token: A1, raw: 'fresh' });
    is('waiting device hears of it', (await waits).v.change, 3);
    const t = Date.now(); await call('GET', 'news?wait=1&change=3', { token: A2 });
    is('and otherwise waits', Date.now() - t >= 280, true);

    is('shift to a stranger', await code('POST', 'shift?to=' + bt.device, { token: A1, raw: 'hi' }), 404);
    is('shift', await code('POST', 'shift?to=' + a2, { token: A1, raw: 'hi' }), 200);
    await code('POST', 'shift?to=' + a2, { token: A1, raw: 'there' });
    const m = await call('GET', 'shift', { token: A2 }), n = Number(m.h.get('x-number'));
    is('arrives in order, with its sender', [m.buf.toString(), m.h.get('x-sender')], ['hi', a1]);
    is('next one', (await call('GET', 'shift?after=' + n, { token: A2 })).buf.toString(), 'there');
    is("others can't clear it", [await code('POST', 'shift-done', { token: A1, json: { n } }), (await call('GET', 'shift', { token: A2 })).buf.toString()], [204, 'hi']);
    await code('POST', 'shift-done', { token: A2, json: { n } });
    is('done means gone', (await call('GET', 'shift', { token: A2 })).buf.toString(), 'there');

    is("can't sign out a stranger", await code('POST', 'signout', { token: bt.token, json: { device: a2 } }), 404);
    is('sign out another device', await code('POST', 'signout', { token: A1, json: { device: a2 } }), 204);
    is('it is out', await code('GET', 'devices', { token: A2 }), 401);

    const next = { newAuth: h(), newBox: b(60), newRauth: h(), newRbox: b(60), device: b(80) };
    is('recovery hands back its box', (await call('POST', 'recover', { json: { user: a.user, rauth: a.rauth } })).v, { rbox: a.rbox });
    is('new password needs proof', await code('POST', 'password', { json: { user: a.user, auth: h(), ...next } }), 403);
    const p = await call('POST', 'password', { json: { user: a.user, rauth: a.rauth, ...next } });
    is('new password by recovery code', p.code, 200);
    is('old password, code and devices are out', [await code('POST', 'signin', { json: { user: a.user, auth: a.auth } }), await code('POST', 'recover', { json: { user: a.user, rauth: a.rauth } }), await code('GET', 'devices', { token: A1 })], [403, 403, 401]);
    is('synced data is still there', (await call('GET', obj('head'), { token: p.v.token })).buf.toString(), 'fresh');

    ip = '198.51.100.7'; let last;
    for (let i = 0; i < 21; i++) last = await code('POST', 'signin', { json: { user: h(), auth: h() } });
    is('guessing is stopped', last, 429);
    is('also with the right password', await code('POST', 'signin', { json: { user: B.user, auth: B.auth } }), 429);
    is('others go on', await code('POST', 'signin', { from: '198.51.100.8', json: { user: B.user, auth: B.auth } }), 200);
    is('a claimed address is ignored', await code('POST', 'signin', { from: '1.1.1.1, 198.51.100.7', json: { user: B.user, auth: B.auth } }), 429);
    is('one home, one sender', [network('2001:db8:1:2:aaaa::1'), network('2001:db8:1:2::9'), network('1.2.3.4')], ['2001:db8:1:2', '2001:db8:1:2', '1.2.3.4']);

    is('recovery code is not slowed by guesses at the password', await code('POST', 'recover', { from: '198.51.100.9', json: { user: B.user, rauth: B.rauth } }), 200);

    const stall = (where, method, headers) => new Promise(ok => {
      const r = http.request(base + where, { method, headers: { 'Content-Length': 1000, 'X-Forwarded-For': '192.0.2.77', ...headers } });
      r.on('response', x => { x.resume(); ok({ r, code: x.statusCode }); }); r.on('error', () => {}); r.write('{'); setTimeout(() => ok({ r, code: 'open' }), 150);
    });
    const slow = await Promise.all(Array.from({ length: 10 }, () => stall('signin', 'POST')));
    is('one sender holds six requests open', slow.filter(x => x.code === 'open').length, 6);
    is('others still get in', await code('POST', 'signin', { from: '192.0.2.78', json: { user: B.user, auth: B.auth } }), 200);
    await new Promise(r => setTimeout(r, 1800));
    is('stalled ones are dropped', await code('POST', 'signin', { from: '192.0.2.77', json: { user: B.user, auth: B.auth } }), 200);
    const ups = await Promise.all(Array.from({ length: 5 }, () => stall(obj('slow'), 'PUT', { Authorization: 'Bearer ' + p.v.token })));
    is('one account holds two uploads', ups.filter(x => x.code === 'open').length, 2);
    ups.concat(slow).forEach(x => x.r.destroy());
    const heavy = crypto.randomBytes(16 * 1024 * 1024); await new Promise(r => setTimeout(r, 100));
    await code('PUT', obj('heavy', '&epoch=3'), { token: p.v.token, raw: heavy });
    const downs = await Promise.all(Array.from({ length: 10 }, () => new Promise(ok => {
      const r = http.get(base + obj('heavy'), { agent: false, headers: { Authorization: 'Bearer ' + p.v.token } }, x => ok({ x, code: x.statusCode })); r.on('error', () => {}); })));
    is('one account holds four downloads', downs.filter(d => d.code === 200).length, 4);
    downs.forEach(d => { d.x.on('error', () => {}); });
    await new Promise(r => setTimeout(r, 3500));
    is('stalled downloads give way', await code('GET', obj('heavy'), { token: p.v.token }), 200);
    downs.forEach(d => d.x.destroy());

    const early = await new Promise(ok => { const r = http.request(base.replace('v1/', 'health'), { headers: { 'Content-Length': 1000 } }, x => { x.resume(); x.on('close', () => ok(x.headers.connection)); }); r.on('error', () => {}); r.write('x'); });
    is('an answered, unfinished request is closed', early, 'close');

    ip = '192.0.2.5';
    is('delete needs the password', await code('POST', 'delete', { json: { user: B.user, auth: h() } }), 403);
    is('delete', await code('POST', 'delete', { json: { user: B.user, auth: B.auth } }), 204);
    is('all of it is gone', await code('GET', 'devices', { token: bt.token }), 401);
    is('unknown addresses', [await code('GET', 'nothing'), await code('GET', 'signup'), await code('GET', '../v1/constructor')], [404, 404, 404]);
    is('not json', await code('POST', 'signin', { raw: 'hello' }), 400);
    const disk = Buffer.concat(fs.readdirSync(dir).map(f => fs.readFileSync(path.join(dir, f))));
    is('no token or proof is on disk', [A1, p.v.token, next.newAuth].some(s => disk.includes(s) || disk.includes(Buffer.from(s, 'hex')) && s.length === 64), false);
  }
})();
