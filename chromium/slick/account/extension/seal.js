// Copyright 2026 Redline Development
// Use of this source code is governed by the GPL-3.0 license that can be
// found in the LICENSE file.

// Everything that turns a name and password into keys, and seals things with
// them. The server sees only what this file hands out. server/PROTOCOL.md says
// the same in words; the two must agree, and any change needs a new version.

const text = new TextEncoder();
const V = 'Slick account v1 ';
export const ROUNDS = 1000000;
export const SHORTEST = 12;

export const b64 = bytes => btoa(Array.from(new Uint8Array(bytes), c => String.fromCharCode(c)).join(''));
export const unb64 = s => Uint8Array.from(atob(s), c => c.charCodeAt(0));
const hex = bytes => Array.from(new Uint8Array(bytes), c => c.toString(16).padStart(2, '0')).join('');
const sha = s => crypto.subtle.digest('SHA-256', text.encode(s));

export const cleanName = name => name.normalize('NFKC').trim().toLowerCase();
export const nameFits = name => /^[\p{L}\p{N}][\p{L}\p{N}._@+-]{2,63}$/u.test(cleanName(name));

// The server knows an account by this, not by its name.
export const userId = async name => hex(await sha(V + 'user|' + cleanName(name)));

async function expand(secret, purpose) {
  const key = await crypto.subtle.importKey('raw', secret, 'HKDF', false, ['deriveBits']);
  return new Uint8Array(await crypto.subtle.deriveBits(
      {name: 'HKDF', hash: 'SHA-256', salt: new Uint8Array(0), info: text.encode(V + purpose)}, key, 256));
}

// What the password gives: a proof for the server, and the key that opens the
// account key. Neither can be worked out from the other.
export async function fromPassword(name, password) {
  const key = await crypto.subtle.importKey('raw', text.encode(password.normalize('NFKC')), 'PBKDF2', false, ['deriveBits']);
  const root = await crypto.subtle.deriveBits(
      {name: 'PBKDF2', hash: 'SHA-256', salt: await sha(V + 'salt|' + cleanName(name)), iterations: ROUNDS}, key, 256);
  return {proof: hex(await expand(root, 'password proof')), wrap: await expand(root, 'password wrap')};
}

// The recovery code is 160 random bits, so it needs no slowing down.
const ABC = 'ABCDEFGHJKMNPQRSTVWXYZ0123456789';
export function newRecoveryCode() {
  return Array.from(crypto.getRandomValues(new Uint8Array(32)), b => ABC[b & 31]).join('').match(/.{4}/g).join('-');
}
export function cleanCode(code) {
  const c = code.toUpperCase().replace(/[^A-Z0-9]/g, '').replace(/O/g, '0').replace(/[IL]/g, '1');
  return c.length === 32 && [...c].every(x => ABC.includes(x)) ? c : null;
}
export async function fromCode(name, code) {
  const secret = text.encode(cleanCode(code) + '|' + cleanName(name));
  return {proof: hex(await expand(secret, 'recovery proof')), wrap: await expand(secret, 'recovery wrap')};
}

export const newKey = () => crypto.getRandomValues(new Uint8Array(32));

// AES-256-GCM: 12 random bytes, then the sealed bytes with their tag. `about`
// ties the result to its use, so the server can't pass one thing off as another.
export async function seal(key, about, bytes) {
  const k = await crypto.subtle.importKey('raw', key, 'AES-GCM', false, ['encrypt']);
  const iv = crypto.getRandomValues(new Uint8Array(12));
  const ct = await crypto.subtle.encrypt({name: 'AES-GCM', iv, additionalData: text.encode(V + about)}, k, bytes);
  const out = new Uint8Array(12 + ct.byteLength);
  out.set(iv); out.set(new Uint8Array(ct), 12);
  return out;
}
export async function unseal(key, about, bytes) {
  const all = new Uint8Array(bytes);
  const k = await crypto.subtle.importKey('raw', key, 'AES-GCM', false, ['decrypt']);
  return new Uint8Array(await crypto.subtle.decrypt(
      {name: 'AES-GCM', iv: all.slice(0, 12), additionalData: text.encode(V + about)}, k, all.slice(12)));
}

// Separate keys for separate jobs, all from the account key.
export const vaultKey = account => expand(account, 'vault');
export const deviceKey = account => expand(account, 'devices');
export const system = () => /Mac/.test(navigator.userAgent) ? 'Mac' : /Windows/.test(navigator.userAgent) ? 'Windows PC' : 'Computer';
// A computer as the others see it: its name, its system, and once it has one, its
// card for Quick Shift, with the server's id for it and when it was written. Padded, so the length says nothing about the name.
export const sealDevice = (key, about) => sealText(key, 'device', JSON.stringify(about).padEnd(1536));
export const openDevice = async (key, sealed) => JSON.parse(await unsealText(key, 'device', sealed));
// Tells one account key from another without giving it away.
export const mark = async account => b64(await expand(account, 'mark'));
export const sealText = async (key, about, s) => b64(await seal(key, about, text.encode(s)));
export const unsealText = async (key, about, s) => new TextDecoder().decode(await unseal(key, about, unb64(s)));
