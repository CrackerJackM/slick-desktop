// Copyright 2026 Redline Development
// Use of this source code is governed by the GPL-3.0 license that can be
// found in the LICENSE file.

// The Flow page. The browser calls flowChanged(state) whenever something is
// different; the page draws that and sends back what the person does.
'use strict';

const $ = id => document.getElementById(id);
const tell = (name, ...args) => chrome.send(name, args);
let state = null;
// Item ids drawn before, so only new ones move in.
let drawn = null;
// Whether the person is looking at the linking dialog.
let linking = false;
let expected = false;

function make(tag, className, text) {
  const e = document.createElement(tag);
  if (className) e.className = className;
  if (text !== undefined) e.textContent = text;
  return e;
}
function button(text, className, act) {
  const b = make('button', className, text);
  b.type = 'button';
  b.addEventListener('click', act);
  return b;
}
function show(id, on) {
  $(id).hidden = !on;
}

function webAddress(text) {
  if (/\s/.test(text)) return null;
  try {
    const url = new URL(text);
    return url.protocol === 'http:' || url.protocol === 'https:' ? url : null;
  } catch {
    return null;
  }
}
function sizeText(bytes) {
  if (bytes < 1000) return `${bytes} bytes`;
  if (bytes < 1e6) return `${Math.round(bytes / 1000)} KB`;
  return `${(bytes / 1e6).toFixed(1)} MB`;
}
function when(seconds) {
  const date = new Date(seconds * 1000);
  const today = new Date().toDateString() === date.toDateString();
  return date.toLocaleString(undefined, today ? {timeStyle: 'short'} : {dateStyle: 'medium', timeStyle: 'short'});
}

function ask(title, text, yes, act) {
  $('sure-title').textContent = title;
  $('sure-text').textContent = text;
  $('sure-yes').textContent = yes;
  $('sure-yes').onclick = () => { $('sure').close(); act(); };
  $('sure').showModal();
}

// ---- Drawing ----

function drawDevices() {
  $('devices').replaceChildren(...state.peers.map(p => {
    const d = make('div', p.online || p.account ? 'device online' : 'device');
    d.append(make('span', 'dot'), make('span', '', p.name), make('span', 'hint', p.account ? 'On your Slick account' : p.online ? 'Connected' : 'Not nearby'));
    // Signing it out, on the account page, is what removes one of those.
    if (!p.account) d.append(button('Remove', 'ghost', () => ask(`Remove ${p.name}?`,
        'Nothing more is sent to it or taken from it, and items still waiting for it are dropped. What it already has stays there.',
        'Remove', () => tell('flowRemove', p.id))));
    return d;
  }));
  const before = $('to').value;
  $('to').replaceChildren(...state.peers.map(p => new Option(p.name, p.id)));
  if (state.peers.some(p => p.id === before)) $('to').value = before;
}

function drawItem(item) {
  const key = `${item.id}${item.peer}${item.mine}`;
  const card = make('article', drawn && !drawn.has(key) ? 'item new' : 'item');
  const body = make('div', 'body');
  const isFile = item.kind === 'file' || item.kind === 'image';
  const url = isFile ? null : webAddress(item.text);
  if (url) {
    const a = make('a', '', item.text);
    a.href = url.href;
    a.target = '_blank';
    a.rel = 'noopener noreferrer';
    body.append(a);
  } else {
    body.textContent = item.text;
  }
  const who = item.from || 'a removed device';
  const facts = [];
  if (item.mine) facts.push(item.account ? `${item.delivered ? 'Sent' : 'Sending'} to ${who}` : item.delivered ? `Delivered to ${who}` : `Waiting for ${who}`);
  else facts.push(`From ${who}`);
  if (isFile) facts.push(sizeText(item.size));
  facts.push(when(item.date));
  const row = make('div', 'row');
  row.append(make('span', 'hint', facts.join(' · ')), make('span', 'space'));
  const id = [item.id, item.peer, item.mine];
  if (!isFile) row.append(button('Copy', 'ghost', () => tell('flowCopy', ...id)));
  if (isFile && !item.mine) row.append(button('Show in folder', 'ghost', () => tell('flowShow', ...id)));
  row.append(button(item.mine && !item.delivered ? 'Don\'t send' : 'Remove', 'ghost', () => tell('flowForget', ...id)));
  card.append(body, row);
  return [key, card];
}

function drawItems() {
  const cards = state.items.map(drawItem);
  drawn = new Set(cards.map(c => c[0]));
  $('items').replaceChildren(...cards.map(c => c[1]));
}

function drawCode(offer) {
  const n = offer.size, ns = 'http://www.w3.org/2000/svg';
  // Four empty dots all round, as the standard asks.
  let path = '';
  for (let y = 0; y < n; ++y) {
    for (let x = 0; x < n; ++x) {
      if (offer.dots[y * n + x] !== '1') continue;
      let run = 1;
      while (x + run < n && offer.dots[y * n + x + run] === '1') ++run;
      path += `M${x + 4} ${y + 4}h${run}v1h-${run}z`;
      x += run - 1;
    }
  }
  const svg = document.createElementNS(ns, 'svg');
  svg.setAttribute('viewBox', `0 0 ${n + 8} ${n + 8}`);
  svg.setAttribute('shape-rendering', 'crispEdges');
  const p = document.createElementNS(ns, 'path');
  p.setAttribute('d', path);
  p.setAttribute('fill', '#000');
  svg.append(p);
  $('qr').replaceChildren(svg);
}

let shownCode = '';
function drawLinking() {
  const dialog = $('linking');
  if (state.asking) linking = true;
  if (!linking) {
    if (dialog.open) dialog.close();
    return;
  }
  // The code comes a moment after it is asked for.
  if (state.offer || state.asking || state.cannotListen) expected = false;
  else if (expected) return;
  show('compare', !!state.asking);
  show('scan', !state.asking && !!state.offer);
  show('offline', !state.asking && !state.offer && state.cannotListen);
  show('expired', !state.asking && !state.offer && !state.cannotListen);
  if (state.asking) {
    $('same').textContent = `Does ${state.asking.name} show the same number?`;
    $('digits').textContent = `${state.asking.code.slice(0, 3)} ${state.asking.code.slice(3)}`;
  } else if (state.offer && state.offer.code !== shownCode) {
    shownCode = state.offer.code;
    $('copy-code').textContent = 'Copy code as text';
    drawCode(state.offer);
    drawTime();
  }
  if (!dialog.open) dialog.showModal();
}
function drawTime() {
  if (!state?.offer) return;
  const s = Math.max(0, Math.round(state.offer.expires - Date.now() / 1000));
  $('left').textContent = `${Math.floor(s / 60)}:${String(s % 60).padStart(2, '0')} left`;
}
setInterval(drawTime, 1000);

window.flowChanged = next => {
  state = next;
  const has = state.peers.length > 0;
  show('broken', !state.usable);
  show('link', state.usable);
  $('link').className = has ? '' : 'primary';
  show('empty', state.usable && !has && !state.items.length);
  show('send', state.usable && has);
  show('to-label', state.peers.length > 1);
  drawDevices();
  drawItems();
  drawLinking();
  $('flow').hidden = false;
};

// ---- What the person does ----

function startLinking() {
  linking = true;
  expected = true;
  tell('flowLink');
}
function stopLinking() {
  linking = false;
  expected = false;
  if ($('linking').open) $('linking').close();
  tell('flowCancel');
}

$('link').addEventListener('click', startLinking);
$('again').addEventListener('click', startLinking);
$('retry').addEventListener('click', startLinking);
for (const b of document.querySelectorAll('.stop')) b.addEventListener('click', stopLinking);
$('linking').addEventListener('cancel', e => { e.preventDefault(); stopLinking(); });
$('yes').addEventListener('click', () => {
  linking = false;
  $('linking').close();
  tell('flowConfirm');
});
$('copy-code').addEventListener('click', async () => {
  await navigator.clipboard.writeText(state.offer.code);
  $('copy-code').textContent = 'Copied';
});
$('sure-no').addEventListener('click', () => $('sure').close());
$('reset').addEventListener('click', () => ask('Start over?',
  'This computer forgets its linked devices and Quick Shift items. You then link your phone again.', 'Start over', () => tell('flowReset')));

function sendText() {
  const text = $('text').value.trim();
  if (!text) return;
  tell('flowSend', $('to').value, webAddress(text) ? 'link' : 'text', text);
  $('text').value = '';
  $('go').disabled = true;
}
$('text').addEventListener('input', () => { $('go').disabled = !$('text').value.trim(); });
$('text').addEventListener('keydown', e => {
  if (e.key === 'Enter' && !e.shiftKey && !e.isComposing) {
    e.preventDefault();
    sendText();
  }
});
$('send').addEventListener('submit', e => { e.preventDefault(); sendText(); });
$('files').addEventListener('click', () => tell('flowSendFiles', $('to').value));

tell('flowReady');
