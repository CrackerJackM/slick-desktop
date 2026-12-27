// For tests only: an account server on https://127.0.0.1:8443. node tls.js <folder> <key.pem> <cert.pem>
const https = require('https'), http = require('http'), fs = require('fs'), path = require('path');
const { open, makeInvites, serve } = require('../../../server/accounts.js');
const [dir, key, cert] = process.argv.slice(2);
const db = open(dir); fs.writeFileSync(path.join(dir, 'invite.txt'), makeInvites(db, 1)[0]); db.close();
serve(dir, 47821);
https.createServer({ key: fs.readFileSync(key), cert: fs.readFileSync(cert) }, (q, s) => {
  const p = http.request({ port: 47821, path: q.url, method: q.method, headers: q.headers }, r => { fs.appendFileSync(dir + '-log.txt', `${new Date().toISOString().slice(14, 23)} ${q.method} ${q.url} ${r.statusCode}\n`); s.writeHead(r.statusCode, r.headers); r.pipe(s); });
  p.on('error', () => s.destroy()); q.pipe(p);
}).listen(8443, '127.0.0.1', () => console.log('ready'));
