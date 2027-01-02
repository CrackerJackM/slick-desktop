// Signs updates. The private key lives only in this Mac's keychain, never in a file or in git.
//   node sign_update.mjs new-key          makes the key once and prints the public half
//   node sign_update.mjs public           prints the public half
//   node sign_update.mjs sign <file>      prints the file's signature and size
//   node sign_update.mjs feed <mac|win> <version> <address> <file>   prints the feed for it
import crypto from 'crypto'; import fs from 'fs'; import {execFileSync} from 'child_process';
const SERVICE = 'Slick update signing key', ACCOUNT = 'slick-updates';
const PREFIX = Buffer.from('302e020100300506032b657004220420', 'hex');  // an Ed25519 key's fixed header
const stored = () => { try { return execFileSync('security', ['find-generic-password', '-a', ACCOUNT, '-s', SERVICE, '-w'], {stdio: ['ignore', 'pipe', 'ignore']}).toString().trim(); } catch { return ''; } };
const key = () => { const s = stored(); if (!s) { console.error('there is no signing key on this Mac'); process.exit(1); }
  return crypto.createPrivateKey({key: Buffer.concat([PREFIX, Buffer.from(s, 'base64')]), format: 'der', type: 'pkcs8'}); };
const pub = k => crypto.createPublicKey(k).export({format: 'der', type: 'spki'}).subarray(-32).toString('base64');
const sign = f => { const d = fs.readFileSync(f), k = key(), s = crypto.sign(null, d, k);
  if (!crypto.verify(null, d, crypto.createPublicKey(k), s)) throw Error('signature does not verify');
  return {signature: s.toString('base64'), length: d.length}; };
const ours = () => { if (pub(key()) != fs.readFileSync(new URL('../UPDATE_KEY.pub', import.meta.url), 'utf8').trim()) throw Error('this is not the key in UPDATE_KEY.pub'); };
const [what, ...a] = process.argv.slice(2);
if (what == 'new-key') {
  if (stored()) { console.error('there is already a key; replacing it would strand every installed Slick'); process.exit(1); }
  const seed = crypto.generateKeyPairSync('ed25519').privateKey.export({format: 'der', type: 'pkcs8'}).subarray(-32).toString('base64');
  execFileSync('security', ['-i'], {input: `add-generic-password -a ${ACCOUNT} -s "${SERVICE}" -w ${seed}\n`, stdio: ['pipe', 'ignore', 'inherit']});
  console.log(pub(key()));
} else if (what == 'public') console.log(pub(key()));
else if (what == 'sign') { ours(); console.log(JSON.stringify(sign(a[0]))); }
else if (what == 'feed') {
  ours();
  const [os, version, url, file] = a, {signature, length} = sign(file);
  if (!/^\d+(\.\d+){3}$/.test(version) || !/^https:\/\/[^"<>&\s]+$/.test(url)) throw Error('bad version or address');
  console.log(`<?xml version="1.0" encoding="utf-8"?>
<rss version="2.0" xmlns:sparkle="http://www.andymatuschak.org/xml-namespaces/sparkle">
 <channel><title>Slick</title>
  <item><title>Slick ${version}</title>
   <sparkle:version>${version}</sparkle:version><sparkle:shortVersionString>${version}</sparkle:shortVersionString>${os == 'mac' ? '\n   <sparkle:minimumSystemVersion>13.0</sparkle:minimumSystemVersion>' : ''}
   <enclosure url="${url}" length="${length}" type="application/octet-stream"${os == 'win' ? ' sparkle:os="windows-x64"' : ''} sparkle:edSignature="${signature}"/>
  </item>
 </channel>
</rss>`);
} else { console.error('new-key | public | sign <file> | feed <mac|win> <version> <address> <file>'); process.exit(1); }
