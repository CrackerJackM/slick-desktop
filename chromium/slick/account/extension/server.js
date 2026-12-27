// Copyright 2026 Redline Development
// Use of this source code is governed by the GPL-3.0 license that can be
// found in the LICENSE file.

// Talks to the account server.

const BASE = 'https://slick.scrambl.duckdns.org/account/v1/';

export class ServerError extends Error {
  constructor(code, why) { super(why || String(code)); this.code = code; this.why = why; }
}

// `code` 0 means the server could not be reached.
export async function call(method, where, {token, json, bytes, signal} = {}) {
  const headers = {};
  if (token) headers.Authorization = 'Bearer ' + token;
  if (json !== undefined) headers['Content-Type'] = 'application/json';
  let r;
  try {
    r = await fetch(BASE + where, {method, headers, signal, body: bytes ?? (json === undefined ? undefined : JSON.stringify(json)),
      cache: 'no-store', credentials: 'omit', redirect: 'error', referrerPolicy: 'no-referrer'});
  } catch { throw new ServerError(0); }
  if (!r.ok) {
    let why; try { why = (await r.json()).why; } catch {}
    throw new ServerError(r.status, why);
  }
  try {
    if (r.status === 204) return null;
    if (r.headers.get('content-type') === 'application/json') return await r.json();
    return {bytes: await r.arrayBuffer(), headers: r.headers};
  } catch { throw new ServerError(0); }
}
