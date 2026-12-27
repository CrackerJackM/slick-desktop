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
import {b64, seal, sealText, unb64, unseal, vaultKey} from './seal.js';

const api = (globalThis.browser ?? chrome).syncVaultProvider;
const local = chrome.storage.local, memory = chrome.storage.session;
const PAGE = 'account.html';
// Tells the browser to let go of the vault it had, because the person signed in
// to another account. Also in account_id.h.
const START_OVER = '00000000-0000-4000-8000-736c69636b00';
const STATUS = 'slick-status-';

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
      if (!(e instanceof ServerError && (e.code === 404 || e.code === 409))) await note({last: outcome(e)}, account?.token);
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

// ---- Hearing about other computers, and finishing a setup that broke off ----
async function look() {
  const account = await saved();
  // `fresh` first needs hello() to tell the browser to start over.
  if (!account?.token || account.fresh) return;
  try {
    const {change} = await call('GET', `news?change=${account.change || 0}`, {token: account.token});
    const {done, vault, last} = await saved() || {};
    // Not finished: the browser starts over from the beginning.
    if (!done) await api.notifyProviderStateChanged({state: 'READY'});
    if (change !== (account.change || 0) && await note({change}, account.token) && vault) {
      await api.notifyVaultChanged({vaultUuid: vault});
    }
    if (last === 'offline') await note({last: 'ok'}, account.token);
  } catch (e) {
    if (e instanceof ServerError && e.code === 401) await signedOut(account.token);
    await note({last: outcome(e)}, account.token);
  }
}
chrome.alarms.onAlarm.addListener(async () => { if ((await saved())?.fresh) await hello(); await look(); });
// Asked for again each time the worker starts; the same name replaces the old one.
chrome.alarms.get('look').then(a => a || chrome.alarms.create('look', {periodInMinutes: 0.5}));
async function hello() {
  const account = await saved();
  if (account?.token && account.fresh) {
    await api.notifyVaultChanged({vaultUuid: START_OVER});
    await note({fresh: false}, account.token);
  }
  if (account) await api.notifyProviderStateChanged({state: account.token ? 'READY' : 'AUTH_REQUIRED'});
}
chrome.runtime.onStartup.addListener(() => { hello(); look(); });

// The page signs in and out by itself and only says that something changed.
chrome.runtime.onMessage.addListener((message, sender, reply) => {
  if (sender.id !== chrome.runtime.id || !sender.url?.startsWith(chrome.runtime.getURL(PAGE))) return;
  if (message === 'changed') hello().then(look).then(() => reply(true), () => reply(false));
  else return;
  return true;
});
