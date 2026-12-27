// Copyright 2026 Redline Development
// Use of this source code is governed by the GPL-3.0 license that can be
// found in the LICENSE file.

// The report form. The browser opens it with the site and path to report, adds
// the versions, sends it, and calls reportDone(outcome).
'use strict';

const $ = id => document.getElementById(id);
const asked = new URLSearchParams(location.search);
const site = asked.get('site') || '', path = asked.get('path') || '';
let sending = false;

const kind = () => document.querySelector('input[name=kind]:checked')?.value;
function refresh() {
  $('send-report').disabled = !kind() || sending;
  $('send-report').textContent = sending ? 'Sending' : 'Send';
  $('page').hidden = !$('with-page').checked;
}

function reportDone(outcome) {
  sending = false;
  refresh();
  if (outcome === 'sent') {
    $('form').hidden = true;
    $('sent').hidden = false;
    $('sent').querySelector('h1').focus();
    return;
  }
  $('outcome').textContent = outcome === 'busy' ?
      'Too many reports right now. Try again in an hour.' :
      "It couldn't be sent. Check your connection and try again.";
}
window.reportDone = reportDone;

$('form').hidden = !site;
$('nothing').hidden = !!site;
$('about').textContent = site;
$('page').textContent = site + path;
$('page-label').hidden = path.length < 2;
$('form').addEventListener('input', refresh);
$('form').addEventListener('submit', event => {
  event.preventDefault();
  if (!kind() || sending) return;
  const report = {site, kind: kind()};
  const note = $('note').value.trim();
  if (note) report.note = note;
  if ($('with-page').checked) report.page = path;
  sending = true;
  $('outcome').textContent = '';
  refresh();
  chrome.send('reportSend', [report]);
});
$('done').addEventListener('click', () => chrome.send('reportClose'));
refresh();
