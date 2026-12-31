// Copyright 2026 Redline Development
// Use of this source code is governed by the GPL-3.0 license that can be
// found in the LICENSE file.

// Signing in to a Slick account. The password never leaves this page.

import {ServerError, call} from './server.js';
import * as s from './seal.js';

const $ = id => document.getElementById(id);
const local = chrome.storage.local, memory = chrome.storage.session;
const saved = async () => (await local.get('account')).account || null;
const VIEWS = ['enter', 'saving', 'account', 'change', 'remove'];
let mode = 'signin', busy = false;

function show(view) {
  for (const v of VIEWS) $(v).hidden = v !== view;
}
function say(where, message, bad = true) {
  $(where).textContent = message;
  $(where).classList.toggle('bad', bad);
}

const WHY = {
  wrong: {signin: "That name and password don't match an account.", recover: "That name and recovery code don't match an account.", other: "That isn't your current password."},
  invite: 'That invite code is wrong or was already used.',
  taken: 'That account name is taken. Choose another.',
  slow: 'Too many tries. Wait an hour and try again.',
  devices: 'This account already has 20 computers. Sign one out first.',
  full: 'The server has no room for more accounts right now.',
};
function explain(e, kind) {
  if (!(e instanceof ServerError)) return "That didn't work. Your data wasn't changed.";
  if (e.code === 0) return "Slick's server can't be reached. Check your connection and try again.";
  const why = WHY[e.why];
  return typeof why === 'string' ? why : why ? why[kind] || why.other : 'The server had a problem. Try again in a few minutes.';
}

// Runs one action at a time and keeps its button from being pressed twice.
async function run(button, outcome, kind, doing, work) {
  if (busy) return;
  busy = true; $(button).disabled = true;
  say(outcome, doing, false);
  try { await work(); if ($(outcome).textContent === doing) say(outcome, ''); } catch (e) { say(outcome, typeof e === 'string' ? e : explain(e, kind)); }
  busy = false; $(button).disabled = false;
}

const MODES = {
  signin: {title: 'Sign in to Slick', button: 'Sign in', password: 'Password',
    about: "Keeps this computer in step with your others. Bookmarks and settings already here are added to your account."},
  create: {title: 'Create a Slick account', button: 'Create account', password: 'Password',
    about: 'Use the same name and password on each of your computers to keep them in step.'},
  recover: {title: 'Set a new password', button: 'Set password', password: 'New password',
    about: 'Use the recovery code you saved when you made your account. Your synced data stays.'},
};
function setMode(next) {
  mode = next;
  const m = MODES[mode];
  $('enter-title').textContent = m.title; $('enter-about').textContent = m.about;
  $('go').textContent = m.button; $('password-label').textContent = m.password;
  $('password').autocomplete = mode === 'signin' ? 'current-password' : 'new-password';
  $('code-part').hidden = mode !== 'recover'; $('code').required = mode === 'recover';
  $('again-part').hidden = mode === 'signin'; $('again').required = mode !== 'signin';
  $('invite-part').hidden = mode !== 'create'; $('invite').required = mode === 'create';
  $('enter-hint').textContent = mode === 'signin' ? '' :
      `At least ${s.SHORTEST} characters. A few unrelated words work well, because the password is what keeps your data locked.`;
  $('to-signin').hidden = mode === 'signin'; $('to-create').hidden = mode === 'create'; $('to-recover').hidden = mode === 'recover';
  say('enter-outcome', '');
}

function checkPassword(name, password, again) {
  if (password.length < s.SHORTEST) throw `Use at least ${s.SHORTEST} characters.`;
  if (new Set(password).size < 5 || password.toLowerCase().includes(s.cleanName(name))) throw 'That password is too easy to guess.';
  if (password !== again) throw "The two passwords aren't the same.";
}

const {system} = s;
const sealDevice = async (key, name) => s.sealDevice(await s.deviceKey(key), {name, system: system()});

// `fresh`: whatever this computer synced with before was something else.
async function keep(name, device, key, {token, device: id}) {
  const mark = await s.mark(key);
  await navigator.locks.request('account', async () => {
    const before = await saved();
    const fresh = before?.mark !== mark || before.sync === 'blocked' || !!before.fresh;
    await memory.set({key: s.b64(key)});
    // Computers' names have a key of their own, which stays when the account
    // key goes at the end of setup.
    // Another account starts without passwords, whatever was chosen before.
    const passwords = before?.mark === mark && before.passwords === true;
    await local.set({account: {name, token, id, device, mark, fresh, passwords}, names: s.b64(await s.deviceKey(key))});
  });
  chrome.runtime.sendMessage('changed').catch(() => {});
}

// New password, new recovery code, same account key.
async function freshLocks(name, password, key) {
  const code = s.newRecoveryCode();
  const [p, r] = await Promise.all([s.fromPassword(name, password), s.fromCode(name, code)]);
  return {code, auth: p.proof, rauth: r.proof,
    box: s.b64(await s.seal(p.wrap, 'key by password', key)), rbox: s.b64(await s.seal(r.wrap, 'key by code', key))};
}
async function openWithPassword(name, password) {
  const user = await s.userId(name), p = await s.fromPassword(name, password);
  const {box} = await call('POST', 'signin', {json: {user, auth: p.proof}});
  return {user, auth: p.proof, key: await s.unseal(p.wrap, 'key by password', s.unb64(box))};
}

// The code is shown before it takes effect, so a lost answer can't leave
// someone with a code they never saw. `send` runs once they saved it.
let pending = null;
function showCode(code, send, back) {
  pending = {send, back, tried: false};
  $('recovery').textContent = code.slice(0, 19) + '\n' + code.slice(20);
  say('copy-outcome', '');
  show('saving');
  $('saving').querySelector('h1').focus();
}

$('enter').addEventListener('submit', event => {
  event.preventDefault();
  run('go', 'enter-outcome', mode, mode === 'signin' ? 'Signing in' : 'Working on it', async () => {
    const name = s.cleanName($('name').value), password = $('password').value, device = $('device').value.trim() || system();
    if (!s.nameFits(name)) throw 'Account names are 3 to 64 letters, numbers, dots, dashes or underscores.';
    if (mode === 'signin') {
      const {user, auth, key} = await openWithPassword(name, password);
      await keep(name, device, key, await call('POST', 'signin', {json: {user, auth, device: await sealDevice(key, device)}}));
      clear();
      await home();
    } else if (mode === 'create') {
      checkPassword(name, password, $('again').value);
      const key = s.newKey(), {code, auth, rauth, box, rbox} = await freshLocks(name, password, key);
      const json = {invite: $('invite').value, user: await s.userId(name), auth, rauth, box, rbox, device: await sealDevice(key, device)};
      showCode(code, again => finish('signup', json, again, answer => keep(name, device, key, answer)), 'enter');
    } else {
      const old = s.cleanCode($('code').value);
      if (!old) throw 'A recovery code is 32 letters and numbers.';
      checkPassword(name, password, $('again').value);
      const user = await s.userId(name), r = await s.fromCode(name, old);
      const {rbox} = await call('POST', 'recover', {json: {user, rauth: r.proof}});
      const key = await s.unseal(r.wrap, 'key by code', s.unb64(rbox)), locks = await freshLocks(name, password, key);
      const json = {user, rauth: r.proof, newAuth: locks.auth, newBox: locks.box, newRauth: locks.rauth, newRbox: locks.rbox,
        device: await sealDevice(key, device)};
      showCode(locks.code, again => finish('password', json, again, answer => keep(name, device, key, answer)), 'enter');
    }
  });
});
function clear() {
  for (const id of ['password', 'again', 'code', 'invite']) $(id).value = '';
  $('change').reset(); $('remove').reset();
}
// After an answer that got lost, the request may have gone through already.
// Signing in with the new password tells.
async function finish(where, json, again, use) {
  let answer;
  if (again) {
    try { answer = await call('POST', 'signin', {json: {user: json.user, auth: json.newAuth || json.auth, device: json.device}}); }
    catch (e) { if (e.why !== 'wrong') { e.unknown = true; throw e; } }
  }
  await use(answer || await call('POST', where, {json}));
}
$('to-signin').onclick = () => setMode('signin');
$('to-create').onclick = () => setMode('create');
$('to-recover').onclick = () => setMode('recover');

$('copy').onclick = async () => {
  try { await navigator.clipboard.writeText($('recovery').textContent.replace('\n', '-')); say('copy-outcome', 'Copied', false); }
  catch { say('copy-outcome', 'Select the code and copy it.'); }
};
$('saved-it').onclick = () => run('saved-it', 'copy-outcome', mode, 'Working on it', async () => {
  const {send, back, tried} = pending;
  pending.tried = true;
  try { await send(tried); } catch (e) {
    // Without an answer the same code may be in force, so keep it on screen.
    if (!(e instanceof ServerError) || e.unknown || e.code === 0 || e.code >= 500) throw e;
    pending = null; $('recovery').textContent = '';
    show(back);
    say(back === 'enter' ? 'enter-outcome' : 'change-outcome', explain(e, back === 'enter' ? mode : 'other') + ' That recovery code is not in use.');
    return;
  }
  pending = null; $('recovery').textContent = '';
  clear();
  await home();
});

// ---- Signed in ----
function ago(ms) {
  const minutes = Math.round((Date.now() - ms) / 60000);
  if (minutes < 1) return 'just now';
  const f = new Intl.RelativeTimeFormat('en', {numeric: 'auto'});
  return minutes < 60 ? f.format(-minutes, 'minute') : minutes < 1440 ? f.format(-Math.round(minutes / 60), 'hour') : f.format(-Math.round(minutes / 1440), 'day');
}
const STATUS = {
  offline: "Slick's server can't be reached. Changes wait here and sync later.",
  full: 'Your account is full, so new changes are not syncing.',
  trouble: "Syncing isn't working right now. Slick keeps trying.",
};
function drawStatus(account) {
  $('status').textContent = account.sync === 'blocked' ?
      "Syncing stopped, because the server's copy doesn't match what this computer saw before. Sign out and in again to start over from the server's copy. Nothing on this computer is removed." :
      STATUS[account.last] || (account.sync === 'active' ? `In step. Last synced ${ago(account.when || Date.now())}.` :
      account.sync === 'paused' ? STATUS.trouble : 'Setting up. This can take a minute.');
}

async function home() {
  const account = await saved();
  if (!account?.token) {
    setMode('signin');
    $('name').value = account?.name || '';
    $('device').value = account?.device || system();
    if (account) $('enter-about').textContent = 'You were signed out. Sign in again to keep syncing.';
    show('enter');
    $(account ? 'password' : 'name').focus();
    return;
  }
  $('who').textContent = account.name;
  $('passwords').checked = account.passwords === true;
  drawStatus(account);
  show('account');
  await drawDevices(account);
}

async function drawDevices(account) {
  let answer;
  try { answer = await call('GET', 'devices', {token: account.token}); } catch (e) {
    if (e.code === 401) chrome.runtime.sendMessage('changed').catch(() => {});
    return;
  }
  const {names} = await local.get('names');
  const rows = [];
  for (const d of answer.devices) {
    let about = {name: 'Unknown computer', system: ''};
    try { about = await s.openDevice(s.unb64(names), d.sealed); } catch {}
    const li = document.createElement('li'), text = document.createElement('span'), hint = document.createElement('span');
    text.className = 'about'; text.textContent = about.name;
    hint.className = 'hint'; hint.textContent = d.id === answer.me ? 'This computer' : `${about.system}, last seen ${ago(d.seen * 1000)}`;
    text.append(hint); li.append(text);
    if (d.id !== answer.me) {
      const out = document.createElement('button');
      out.className = 'ghost'; out.textContent = 'Sign out'; out.setAttribute('aria-label', `Sign out ${about.name}`);
      out.onclick = async () => {
        out.disabled = true;
        try { await call('POST', 'signout', {token: account.token, json: {device: d.id}}); } catch {}
        drawDevices(account);
      };
      li.append(out);
    }
    rows.push(li);
  }
  $('list').replaceChildren(...rows);
}

async function forget(everything) {
  await navigator.locks.request('account', async () => {
    const account = await saved();
    await memory.remove('key'); await local.remove('names');
    if (everything || !account) await local.remove('account');
    else await local.set({account: {name: account.name, device: account.device, mark: account.mark, sync: account.sync, fresh: account.fresh, passwords: account.passwords, token: null}});
  });
  chrome.runtime.sendMessage('changed').catch(() => {});
}
$('sign-out').onclick = async () => {
  const account = await saved();
  $('sign-out').disabled = true;
  // Signed out here even if the server can't be told; its copy of this
  // sign-in then runs out by itself, or another computer can end it.
  try { await call('POST', 'signout', {token: account.token, json: {}}); } catch {}
  await forget(false);
  $('sign-out').disabled = false;
  await home();
  $('enter-about').textContent = 'You signed out. What was synced stays on this computer.';
};
$('passwords').onchange = async () => {
  const passwords = $('passwords').checked;
  const choose = passwords => navigator.locks.request('account', async () => {
    const account = await saved();
    if (account?.token) await local.set({account: {...account, passwords}});
  });
  $('passwords').disabled = true;
  say('passwords-outcome', '');
  await choose(passwords);
  if (!await chrome.runtime.sendMessage('changed').catch(() => false)) {
    await choose(!passwords);
    chrome.runtime.sendMessage('changed').catch(() => {});  // The browser may have heard the first one.
    $('passwords').checked = !passwords;
    say('passwords-outcome', "That didn't work. Try again.");
  }
  $('passwords').disabled = false;
};
$('to-change').onclick = () => { show('change'); $('old').focus(); };
$('to-delete').onclick = () => { show('remove'); $('sure').focus(); };
for (const b of document.querySelectorAll('.back')) b.onclick = () => { $('change').reset(); $('remove').reset(); home(); };

$('change').addEventListener('submit', event => {
  event.preventDefault();
  run('do-change', 'change-outcome', 'other', 'Working on it', async () => {
    const {name, device} = await saved();
    checkPassword(name, $('new').value, $('new-again').value);
    const {user, auth, key} = await openWithPassword(name, $('old').value), locks = await freshLocks(name, $('new').value, key);
    const json = {user, auth, newAuth: locks.auth, newBox: locks.box, newRauth: locks.rauth, newRbox: locks.rbox, device: await sealDevice(key, device)};
    showCode(locks.code, again => finish('password', json, again, answer => keep(name, device, key, answer)), 'change');
  });
});
$('remove').addEventListener('submit', event => {
  event.preventDefault();
  run('do-delete', 'remove-outcome', 'other', 'Deleting', async () => {
    const {name} = await saved(), p = await s.fromPassword(name, $('sure').value);
    await call('POST', 'delete', {json: {user: await s.userId(name), auth: p.proof}});
    $('remove').reset();
    await forget(true);
    await home();
    $('enter-about').textContent = 'Your account was deleted.';
  });
});

chrome.storage.onChanged.addListener(async (changes, area) => {
  if (area !== 'local' || !changes.account || $('account').hidden) return;
  const account = await saved();
  if (account?.token) drawStatus(account); else home();
});
home();
// Looks for changes now, not at the next half minute.
saved().then(account => { if (account?.token) chrome.runtime.sendMessage('changed').catch(() => {}); });
