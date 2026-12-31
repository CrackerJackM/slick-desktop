// Runs worker.js for two pretend computers against a real account server, with
// a stand-in for the browser's side. Usage: node sync-test.mjs
import {createRequire} from 'node:module';
import fs from 'node:fs'; import os from 'node:os'; import path from 'node:path';
const require = createRequire(import.meta.url);
process.env.SLICK_WAIT_MS = '60';
const {open, makeInvites, serve} = require('../../../server/accounts.js');
const s = await import('./extension/seal.js'), {call} = await import('./extension/server.js');
const dir = fs.mkdtempSync(path.join(os.tmpdir(), 'slick-sync-'));
let bad = 0;
const is = (name, got, want) => { const ok = JSON.stringify(got) === JSON.stringify(want); if (!ok) bad++; console.log(ok ? 'ok  ' : 'FAIL', name, ok ? '' : `got ${JSON.stringify(got)}, wanted ${JSON.stringify(want)}`); };

const db = open(dir), [invite] = makeInvites(db, 1); db.close();
const server = await new Promise(ok => { const x = serve(dir, 0, () => ok(x)); });
const real = fetch; let down = false;
globalThis.fetch = (u, o) => down ? Promise.reject(new TypeError('offline')) : real(u.replace('https://slick.scrambl.duckdns.org', `http://127.0.0.1:${server.address().port}`), o);

const event = () => { const l = []; return {addListener: f => l.push(f), fire: (...a) => l.map(f => f(...a))}; };
const area = () => { let v = {}; return {get: async k => structuredClone(k in v ? {[k]: v[k]} : {}), set: async o => { Object.assign(v, structuredClone(o)); }, remove: async k => { delete v[k]; }, all: () => v}; };
async function computer(n) {
  const c = {local: area(), memory: area(), states: [], changed: [], alarm: event(), message: event(), waiting: new Map(), next: 1};
  const vault = {respond: async r => { const f = c.waiting.get(r.requestId); if (!f) throw Error('expired'); c.waiting.delete(r.requestId); f(r); },
    notifyVaultChanged: async v => { c.changed.push(v.vaultUuid); }, notifyProviderStateChanged: async v => { c.states.push(v.state); }};
  for (const e of ['Configure', 'ListVaults', 'CreateVault', 'ReadObject', 'WriteObject', 'CollectEpochs', 'WrapKey', 'UnwrapKey', 'Cancel']) vault[`on${e}Requested`] = event();
  vault.onCancelRequested = event();
  globalThis.chrome = {syncVaultProvider: vault, storage: {local: c.local, session: c.memory},
    alarms: {onAlarm: c.alarm, get: async () => null, create() {}}, runtime: {onStartup: event(), onMessage: c.message, id: 'me', getURL: p => 'x://me/' + p}};
  await import(`./extension/worker.js?${n}`);
  c.ask = (what, r = {}) => new Promise(ok => { const requestId = c.next++; c.waiting.set(requestId, ok); vault[`on${what}Requested`].fire({requestId, ...r}); });
  c.look = () => Promise.all(c.alarm.fire());
  return c;
}
const buf = t => new TextEncoder().encode(t).buffer, str = b => new TextDecoder().decode(b);

// ---- Sealing ----
is('names are tidied', s.cleanName('  JACK '), 'jack');
is('code survives sloppy typing', s.cleanCode('oil0-' + 'A'.repeat(28)), '0110' + 'A'.repeat(28));
is('fresh codes are valid', Array.from({length: 200}, () => s.cleanCode(s.newRecoveryCode())).includes(null), false);
const p = await s.fromPassword('Jack', 'correct horse battery'), q = await s.fromPassword('jack ', 'correct horse battery');
is('same password, same keys', p.proof === q.proof && s.b64(p.wrap) === s.b64(q.wrap), true);
is('proof is not the key', p.proof === Buffer.from(p.wrap).toString('hex'), false);
is('another name, other keys', (await s.fromPassword('jill', 'correct horse battery')).proof === p.proof, false);
const key = s.newKey(), box = await s.seal(p.wrap, 'key by password', key);
is('a sealed key is 60 bytes', box.length, 60);
is('opens', s.b64(await s.unseal(p.wrap, 'key by password', box)), s.b64(key));
is('not for another use', await s.unseal(p.wrap, 'key by code', box).then(() => 'opened', () => 'refused'), 'refused');

// ---- Computer 1 makes the account and the vault, as the browser would ----
const user = await s.userId('jack'), rec = await s.fromCode('jack', s.newRecoveryCode());
const one = await computer(1), two = await computer(2);
is('signed out, nothing works', (await one.ask('ListVaults')).failure, {error: 'AUTH_REQUIRED'});
const enter = async (c, r) => { await c.memory.set({key: s.b64(key)}); await c.local.set({account: {name: 'jack', token: r.token, id: r.device, device: 'x'}, names: s.b64(await s.deviceKey(key))}); };
const dk = await s.deviceKey(key), device = await s.sealDevice(dk, {name: 'Desk é', system: 'Mac'});
await enter(one, await call('POST', 'signup', {json: {invite, user, auth: p.proof, rauth: rec.proof, box: s.b64(box), rbox: s.b64(await s.seal(rec.wrap, 'key by code', key)), device}}));
is('ready', (await one.ask('Configure')).success, {configurationState: 'READY'});
is('no vault yet', (await one.ask('ListVaults')).success, {vaults: []});
const vaultUuid = crypto.randomUUID(), vk = crypto.getRandomValues(new Uint8Array(32));
is('vault made', (await one.ask('CreateVault', {vaultUuid, displayName: 'Slick'})).success, {});
const env = (await one.ask('WrapKey', {vaultUuid, vaultKey: vk.buffer})).success.keyEnvelope;
is('envelope hides the key', Buffer.from(env).includes(Buffer.from(vk)), false);
const obj = (objectId, more) => ({vaultUuid, objectId, maxBytes: 65536, ...more});
await one.ask('WriteObject', obj('envelope', {data: env}));
is('setup not finished yet', [!!(await one.memory.get('key')).key, !!(await one.local.get('account')).account.done], [true, false]);
is('missing object', (await one.ask('ReadObject', obj('head'))).failure, {error: 'NOT_FOUND'});
const w = (await one.ask('WriteObject', obj('head', {data: buf('first')}))).success;
is('the browser is not finished before it says so', !!(await one.memory.get('key')).key, true);
await one.ask('ReadObject', obj('slick-status-active'));
is('finished, and the account key is gone', [(await one.memory.get('key')).key, (await one.local.get('account')).account.done], [undefined, true]);
is('second first write', (await one.ask('WriteObject', obj('head', {data: buf('x')}))).failure, {error: 'CONFLICT'});

// ---- Computer 2 signs in with the password only ----
const got = await s.unseal((await s.fromPassword('jack', 'correct horse battery')).wrap, 'key by password', s.unb64((await call('POST', 'signin', {json: {user, auth: p.proof}})).box));
is('the password opens the account key', s.b64(got), s.b64(key));
await enter(two, await call('POST', 'signin', {json: {user, auth: p.proof, device}}));
await two.look();
is('an unfinished setup is started again', two.states[0], 'READY');
is('sees the vault', (await two.ask('ListVaults')).success.vaults, [{vaultUuid, displayName: 'Slick'}]);
const e2 = (await two.ask('ReadObject', obj('envelope'))).success.data;
is('unlocks the same key', s.b64((await two.ask('UnwrapKey', {vaultUuid, keyEnvelope: e2})).success.vaultKey), s.b64(vk));
const r2 = (await two.ask('ReadObject', obj('head'))).success;
is('reads what 1 wrote', str(r2.data), 'first');
is('too big for the browser', (await two.ask('ReadObject', obj('head', {maxBytes: 2}))).failure, {error: 'INVALID_DATA'});
await two.ask('ReadObject', obj('slick-status-active'));
await two.look(); two.changed.length = 0; two.states.length = 0;

// ---- Quick Shift between them, as flow_account.cc asks for it ----
const SV = '00000000-0000-4000-8000-736c69636b01';
const get = (c, what, maxBytes = 1e6) => c.ask('ReadObject', {vaultUuid: SV, objectId: 'slick-shift-' + what, maxBytes});
const put = (c, what, data) => c.ask('WriteObject', {vaultUuid: SV, objectId: 'slick-shift-' + what, data});
const list = async c => str((await get(c, 'devices')).success.data).split('\n').map(l => l.split(' '));
const id1 = (await one.local.get('account')).account.id, id2 = (await two.local.get('account')).account.id;
await one.look(); await two.look(); one.changed.length = two.changed.length = 0;
let l = await list(one);
is('the list has both, no cards yet', l.map(x => [x[0], x[1], x[3]]), [['me', id1, '-'], ['other', id2, '-']]);
is('names come through whole', Buffer.from(l[1][2], 'base64').toString(), 'Desk é');
await one.local.set({account: {...(await one.local.get('account')).account, device: 'Desk é'}});
const card = crypto.getRandomValues(new Uint8Array(230));
is('a card is written', (await put(one, 'card', card.buffer)).success, {revision: 'done'});
await two.look(); is('the other hears of it', two.changed.includes(SV), true); two.changed.length = 0;
l = (await list(two)).at(-1); is('and reads it, last in the list, name kept', [l[0], l[3], Buffer.from(l[2], 'base64').toString()], ['other', s.b64(card), 'Desk é']);
const honest = globalThis.fetch;
const lie = edit => { globalThis.fetch = async (u, o) => { const r = await honest(u, o); if (!u.endsWith('/devices')) return r; const v = await r.json(); edit(v); return new Response(JSON.stringify(v), {headers: {'content-type': 'application/json'}}); }; };
lie(v => { v.devices[0].id = `aa ${s.b64(buf('Desk'))} ${s.b64(card)}\nother bb`; });
is('the server cannot slip in a computer', !!(await get(two, 'devices')).failure, true);
lie(v => { v.devices.push({...v.devices.find(d => d.id === id1), id: 'c'.repeat(32)}); });
is('nor give a card to another', (await list(two)).find(x => x[1] === 'c'.repeat(32))[3], '-');
globalThis.fetch = honest;
is('no message yet', (await get(two, 'next-0')).failure, {error: 'NOT_FOUND'});
const big = new Uint8Array(1.2e6).fill(7);
await put(one, 'to-' + id2, buf('sealed a')); await put(one, 'to-' + id2, big.buffer);
await two.look(); is('hears of a message', two.changed.includes(SV), true); two.changed.length = 0;
await two.look(); is('once', two.changed, []);
const m1 = (await get(two, 'next-0')).success, n1 = Number(m1.revision.split('.')[0]);
is('gets it, and who sent it', [str(m1.data), m1.revision.split('.')[1]], ['sealed a', id1]);
const m2 = (await get(two, 'next-' + n1, 4e6)).success; is('a large one', m2.data.byteLength, big.length);
for (const m of [m1, m2]) await put(two, 'done-' + m.revision.split('.')[0], new Uint8Array([1]).buffer);
is('done with both', (await get(two, 'next-0')).failure, {error: 'NOT_FOUND'});
is('nobody by that name', (await put(one, 'to-' + '0'.repeat(32), buf('x'))).failure, {error: 'NOT_FOUND'});
is('nor any other request', [(await get(one, 'next-x')).failure, (await put(one, 'to-..', buf('x'))).failure], [{error: 'NOT_FOUND'}, {error: 'NOT_FOUND'}]);
is('trouble here says nothing about sync', (await one.local.get('account')).account.last, 'ok');
await two.look(); two.changed.length = 0; two.states.length = 0;

// ---- A change on 1 reaches 2 ----
await two.look(); is('no news, no noise', [two.changed, two.states], [[], []]);
await one.ask('WriteObject', obj('head', {data: buf('second'), expectedRevision: w.revision}));
await two.look(); is('2 hears of it', two.changed, [vaultUuid]);
is('and reads it', str((await two.ask('ReadObject', obj('head'))).success.data), 'second');
is('stale write from 2', (await two.ask('WriteObject', obj('head', {data: buf('late'), expectedRevision: r2.revision}))).failure, {error: 'CONFLICT'});

// ---- A new sign-in to the same account still hears of changes ----
const was = (await two.local.get('account')).account; await enter(two, {token: was.token, device: was.id});
await two.ask('ReadObject', obj('slick-status-active')); await two.look(); two.changed.length = 0;
const head = (await one.ask('ReadObject', obj('head'))).success.revision;
await one.ask('WriteObject', obj('head', {data: buf('third'), expectedRevision: head}));
await two.look(); is('2 hears of it after signing in again', two.changed, [vaultUuid]);

// ---- Another account: start over comes before ready ----
await two.local.set({account: {...(await two.local.get('account')).account, fresh: true}});
two.changed.length = 0; two.states.length = 0; await two.look(); await new Promise(r => setTimeout(r, 50));
is('told to start over, then ready', [two.changed[0], two.states[0], (await two.local.get('account')).account.fresh], ['00000000-0000-4000-8000-736c69636b00', 'READY', false]);
is('and passwords stay off', two.changed[1], '00000000-0000-4000-8000-736c69636b03');

// ---- Saved passwords: only the switch on this computer counts ----
await two.local.set({account: {...(await two.local.get('account')).account, passwords: true}});
two.changed.length = 0; two.message.fire('changed', {id: 'me', url: 'x://me/account.html'}, () => {}); await new Promise(r => setTimeout(r, 200));
is('switched on', two.changed[0], '00000000-0000-4000-8000-736c69636b02');
{
  const honest = globalThis.fetch;
  globalThis.fetch = async (u, o) => u.endsWith('/vault') ? new Response(JSON.stringify({vault: {uuid: '00000000-0000-4000-8000-736c69636b02', name: ''}}), {headers: {'content-type': 'application/json'}}) : honest(u, o);
  is('the server cannot switch it on', [!!(await two.ask('ListVaults')).failure, (await two.local.get('account')).account.vault], [true, vaultUuid]);
  globalThis.fetch = () => new Promise(() => {});
  const answer = await Promise.race([new Promise(ok => two.message.fire('changed', {id: 'me', url: 'x://me/account.html'}, ok)), new Promise(ok => setTimeout(ok, 2000, 'held back'))]);
  is('a silent server cannot hold up the switch', answer, true);
  globalThis.fetch = honest;
}

// ---- Trouble ----
down = true;
is('offline', (await two.ask('ReadObject', obj('head'))).failure, {error: 'NETWORK_ERROR'});
is('the page can say so', (await two.local.get('account')).account.last, 'offline');
down = false; await two.look();
is('and that it is over', (await two.local.get('account')).account.last, 'ok');
const {token, id} = (await two.local.get('account')).account;
await call('POST', 'signout', {token: (await one.local.get('account')).account.token, json: {device: id}});
two.states.length = 0; await two.look();
is('signed out from 1', [two.states, (await two.local.get('account')).account.token], [['AUTH_REQUIRED'], null]);
await enter(two, await call('POST', 'signin', {json: {user, auth: p.proof, device}}));
await two.memory.remove('key');
is('key lost before setup finished', (await two.ask('UnwrapKey', {vaultUuid, keyEnvelope: e2})).failure, {error: 'AUTH_REQUIRED'});
is('asks for the password again', (await two.local.get('account')).account.token, null);
const disk = Buffer.concat(fs.readdirSync(dir).map(f => fs.readFileSync(path.join(dir, f))));
is('the server never saw a key', [key, vk, p.wrap].some(k => disk.includes(Buffer.from(k)) || disk.includes(s.b64(k))) || disk.includes('jack'), false);

server.closeAllConnections(); server.close(); fs.rmSync(dir, {recursive: true});
console.log(bad ? `${bad} failed` : 'all passed'); process.exit(bad ? 1 : 0);
