// Copyright 2026 Redline Development
// Use of this source code is governed by the GPL-3.0 license that can be
// found in the LICENSE file.

// Carries the browser's sync data to the account server and back. The browser
// has already encrypted it with a key this file sees only twice: when it is
// first locked with the account key, and when another computer unlocks it.
//
// On disk (storage.local): the sign-in token, the account's name and what the
// last sync said. In memory only (storage.session): the account key, and only
// until setup is finished.

import {ServerError, call} from './server.js';
import {b64, openDevice, seal, sealDevice, sealText, system, unb64, unseal, vaultKey} from './seal.js';

const api = (globalThis.browser ?? chrome).syncVaultProvider;
const local = chrome.storage.local, memory = chrome.storage.session;
const PAGE = 'account.html';
// Tells the browser to let go of the vault it had, because the person signed in
// to another account. Also in account_id.h.
const START_OVER = '00000000-0000-4000-8000-736c69636b00';
// Whether saved passwords sync from this computer. Also in account_id.h.
const PASSWORDS_ON = '00000000-0000-4000-8000-736c69636b02', PASSWORDS_OFF = '00000000-0000-4000-8000-736c69636b03';
// All of these mean something to the browser, so the server may not name a vault so.
const OURS = /^00000000-0000-4000-8000-/i;
const STATUS = 'slick-status-';
// Quick Shift between the account's computers. Also in account_id.h.
const SHIFT = 'slick-shift-', SHIFT_VAULT = '00000000-0000-4000-8000-736c69636b01';
const tellShift = () => api.notifyVaultChanged({vaultUuid: SHIFT_VAULT}).catch(() => {});

const saved = async () => (await local.get('account')).account || null;
// The page takes the same lock when it signs in or out, so neither undoes the
// other. With `token`, only while that sign-in is still the current one.
const note = (change, token, forgetKey) => navigator.locks.request('account', async () => {
  const account = await saved();
  if (!account || token && account.token !== token) return false;
  if (forgetKey) await memory.remove('key');
  await local.set({account: {...account, ...change}});
  return true;
});

const NAMES = {0: 'NETWORK_ERROR', 401: 'AUTH_REQUIRED', 403: 'ACCESS_DENIED', 404: 'NOT_FOUND', 409: 'CONFLICT', 413: 'INVALID_DATA', 507: 'QUOTA_EXCEEDED'};
async function failure(e, token) {
  if (!(e instanceof ServerError)) return {error: 'INVALID_DATA'};
  if (e.code === 401) await signedOut(token);
  return {error: NAMES[e.code] || 'TEMPORARY_ERROR'};
}
async function signedOut(token) {
  if (token && !await note({token: null}, token)) return;
  tellShift();
  await api.notifyProviderStateChanged({state: 'AUTH_REQUIRED'}).catch(() => {});
}
const outcome = e => e instanceof ServerError ? (e.code === 0 ? 'offline' : e.code === 401 ? 'signedOut' : e.code === 507 ? 'full' : 'trouble') : 'trouble';

// Answers one kind of request from the browser. `work` gets the request and a
// signed-in account, and returns the success fields.
const running = new Map();
function answer(event, work) {
  event.addListener(async request => {
    const stop = new AbortController();
    running.set(request.requestId, stop);
    let response, account;
    try {
      account = await saved();
      if (!account?.token) throw new ServerError(401);
      response = {success: await work(request, account, stop.signal) || {}};
    } catch (e) {
      response = {failure: await failure(e, account?.token)};
      // A missing or changed object is an ordinary answer, not trouble.
      if (!(e instanceof ServerError && (e.code === 404 || e.code === 409)) && !request.objectId?.startsWith(SHIFT)) await note({last: outcome(e)}, account?.token);
    }
    running.delete(request.requestId);
    // Fails when the browser stopped waiting. Nothing to do about that.
    api.respond({requestId: request.requestId, ...response}).catch(() => {});
  });
}
api.onCancelRequested.addListener(({requestId}) => { running.get(requestId)?.abort(); running.delete(requestId); });

const object = (r, more = '') => `object?vault=${encodeURIComponent(r.vaultUuid)}&id=${encodeURIComponent(r.objectId)}${more}`;
async function accountKey() {
  const {key} = await memory.get('key');
  if (!key) {
    // The browser was closed before setup finished. The person has to type
    // the password once more.
    throw new ServerError(401);
  }
  return unb64(key);
}

answer(api.onConfigureRequested, async () => ({configurationState: 'READY'}));

answer(api.onListVaultsRequested, async (r, {token}, signal) => {
  const {vault} = await call('GET', 'vault', {token, signal});
  if (vault && OURS.test(vault.uuid)) throw new Error('bad vault');
  await note({vault: vault?.uuid || null}, token);
  return {vaults: vault ? [{vaultUuid: vault.uuid, displayName: 'Slick'}] : []};
});

answer(api.onCreateVaultRequested, async (r, {token}, signal) => {
  const name = await sealText(await vaultKey(await accountKey()), 'vault name|' + r.vaultUuid, 'Slick');
  await call('POST', 'vault', {token, signal, json: {uuid: r.vaultUuid, name}});
  await note({vault: r.vaultUuid}, token);
});

const worked = token => note({last: 'ok', when: Date.now()}, token);

answer(api.onReadObjectRequested, async (r, {token}, signal) => {
  if (r.objectId.startsWith(SHIFT)) return readShift(r.objectId.slice(SHIFT.length), r.maxBytes, token, signal);
  if (r.objectId.startsWith(STATUS)) {
    // Not an object: the browser saying how sync is doing. It only does so once
    // setup is saved, so the account key isn't needed here any more.
    await note({done: true, vault: r.vaultUuid, sync: r.objectId.slice(STATUS.length)}, token, true);
    throw new ServerError(404);
  }
  const {bytes, headers} = await call('GET', object(r), {token, signal});
  const revision = headers.get('x-revision');
  if (!revision || bytes.byteLength > r.maxBytes) throw new Error('bad object');
  await worked(token);
  return {data: bytes, revision};
});

answer(api.onWriteObjectRequested, async (r, {token}, signal) => {
  if (r.objectId.startsWith(SHIFT)) return writeShift(r.objectId.slice(SHIFT.length), r.data, token, signal);
  const more = (r.expectedRevision == null ? '' : '&if=' + encodeURIComponent(r.expectedRevision)) +
      (r.retentionEpoch == null ? '' : '&epoch=' + r.retentionEpoch);
  const {rev} = await call('PUT', object(r, more), {token, signal, bytes: r.data});
  await worked(token);
  return {revision: rev};
});

answer(api.onCollectEpochsRequested, async (r, {token}, signal) => {
  await call('POST', 'collect', {token, signal, json: {uuid: r.vaultUuid, before: r.minimumRetainedEpoch}});
});

answer(api.onWrapKeyRequested, async r => {
  const sealed = await seal(await vaultKey(await accountKey()), 'vault key|' + r.vaultUuid, r.vaultKey);
  return {keyEnvelope: sealed.buffer};
});

answer(api.onUnwrapKeyRequested, async r => {
  const key = await unseal(await vaultKey(await accountKey()), 'vault key|' + r.vaultUuid, r.keyEnvelope);
  return {vaultKey: key.buffer};
});

// ---- Quick Shift: what flow_account.cc asks for ----
async function namesKey() {
  const {names} = await local.get('names');
  if (!names) throw new Error('no key for names');
  return unb64(names);
}
// The list goes on as lines of text, so nothing from the server gets in unchecked.
const ID = /^[0-9a-f]{32}$/;
const wide = s => b64(new TextEncoder().encode(s));
async function readShift(what, most, token, signal) {
  if (what === 'devices') {
    const [{me, devices}, key] = [await call('GET', 'devices', {token, signal}), await namesKey()];
    const found = [];
    for (const {id, sealed} of devices) {
      if (!ID.test(id)) throw new Error('bad list');
      let about = {};
      try { about = await openDevice(key, sealed); } catch {}
      // A card counts only for the computer that wrote it.
      const card = about.id === id && /^[A-Za-z0-9+/]+=*$/.test(about.card) ? about.card : '-';
      found.push({at: Number(about.at) || 0, line: [id === me ? 'me' : 'other', id, wide(String(about.name || 'Computer')), card].join(' ')});
    }
    // One computer can be there twice, after signing out without a connection.
    // The one that wrote its card last counts, and comes last.
    found.sort((a, b) => a.at - b.at);
    return {data: new TextEncoder().encode(found.map(f => f.line).join('\n')).buffer, revision: 'list'};
  }
  const after = /^next-(\d{1,16})$/.exec(what)?.[1];
  if (!after) throw new ServerError(404);
  const got = await call('GET', 'shift?after=' + after, {token, signal});
  if (!got) throw new ServerError(404);
  if (got.bytes.byteLength > most) throw new Error('bad message');
  return {data: got.bytes, revision: `${got.headers.get('x-number')}.${got.headers.get('x-sender')}`};
}
async function writeShift(what, data, token, signal) {
  let m;
  if (what === 'card') {
    // This computer's keys for Quick Shift, for the others to read.
    const account = await saved();
    if (account?.token !== token) throw new ServerError(401);
    const about = {name: account.device, system: system(), id: account.id, at: Date.now(), card: b64(data)};
    await call('POST', 'device', {token, signal, json: {device: await sealDevice(await namesKey(), about)}});
  } else if ((m = /^to-([0-9a-f]{32})$/.exec(what))) {
    await call('POST', 'shift?to=' + m[1], {token, signal, bytes: data});
  } else if ((m = /^done-(\d{1,16})$/.exec(what))) {
    await call('POST', 'shift-done', {token, signal, json: {n: Number(m[1])}});
  } else throw new ServerError(404);
  return {revision: 'done'};
}

// ---- Hearing about other computers, and finishing a setup that broke off ----
let told = false;
// Says whether to ask again at once. With `wait`, the server holds the answer until
// something is, or for half a minute.
async function look(wait) {
  const account = await saved();
  // `fresh` first needs hello() to tell the browser to start over.
  if (!account?.token || account.fresh) return false;
  // Quick Shift hears of a worker that just started, as after opening the browser.
  if (!told) { told = true; tellShift(); }
  try {
    const had = account.shift || 0, asked = Date.now();
    const {change, shift, devices} = await call('GET', `news?change=${account.change || 0}&shift=${had}&devices=${account.devices || 'none'}${wait ? '&wait=1' : ''}`, {token: account.token});
    const {done, vault, last} = await saved() || {};
    // Not finished: the browser starts over from the beginning.
    if (!done) await api.notifyProviderStateChanged({state: 'READY'});
    if (change !== (account.change || 0) && await note({change}, account.token) && vault) {
      await api.notifyVaultChanged({vaultUuid: vault});
    }
    if (last === 'offline') await note({last: 'ok'}, account.token);
    const passed = shift > had || devices !== account.devices;
    if (passed && await note({shift: Math.max(shift, had), devices}, account.token)) tellShift();
    // Held to the end without news also counts: ask again right away.
    return passed || change !== (account.change || 0) || Date.now() - asked > 5000;
  } catch (e) {
    if (e instanceof ServerError && e.code === 401) await signedOut(account.token);
    await note({last: outcome(e)}, account.token);
    return false;
  }
}
// Something is always waiting for news while signed in, so what another
// computer sends arrives at once. The alarm starts it again if it ended.
let listening = null, more = false;
async function listen() {
  do { more = false; } while (await look(true) || more);
}
chrome.alarms.onAlarm.addListener(async () => {
  if ((await saved())?.fresh) await hello();
  more = true;
  await (listening ??= listen().finally(() => { listening = null; }));
});
// Asked for again each time the worker starts; the same name replaces the old one.
chrome.alarms.get('look').then(a => a || chrome.alarms.create('look', {periodInMinutes: 0.5}));
// A profile that never signed in keeps quiet, unless its account just went.
async function hello(just) {
  const account = await saved();
  if (account?.token && account.fresh) {
    await api.notifyVaultChanged({vaultUuid: START_OVER});
    await note({fresh: false}, account.token);
  }
  if (account?.token) await api.notifyVaultChanged({vaultUuid: account.passwords === true ? PASSWORDS_ON : PASSWORDS_OFF});
  if (account) await api.notifyProviderStateChanged({state: account.token ? 'READY' : 'AUTH_REQUIRED'});
  if (account || just) tellShift();
}
chrome.runtime.onStartup.addListener(() => { hello(); look(); });

// The page signs in and out by itself and only says that something changed.
chrome.runtime.onMessage.addListener((message, sender, reply) => {
  if (sender.id !== chrome.runtime.id || !sender.url?.startsWith(chrome.runtime.getURL(PAGE))) return;
  // The answer doesn't wait for the server, which could hold it back.
  if (message === 'changed') hello(true).then(() => { reply(true); look(); }, () => reply(false));
  else return;
  return true;
});
