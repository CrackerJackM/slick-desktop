# Slick accounts, version 1

One account keeps a person's computers in step, and lets Quick Shift reach their iPhone ("computer" below means either). The server stores it without being able to read it. This file is the
full description; `chromium/slick/account/extension/seal.js` and `accounts.js` follow it.

## Keys

All text is UTF-8. `V` is `"Slick account v1 "`. Only standard parts are used: SHA-256, PBKDF2, HKDF and AES-256-GCM,
from the platform's own library.

- **Name:** Unicode NFKC, trimmed, lower case. The server gets `user = hex(SHA-256(V + "user|" + name))`, never the name.
- **Password:** NFKC. `root = PBKDF2-HMAC-SHA256(password, salt = SHA-256(V + "salt|" + name), 1,000,000 rounds, 32 bytes)`.
  The rounds are fixed by the version, so a server can't ask for fewer.
- **From the root:** `HKDF-SHA256(root, no salt, V + purpose, 32 bytes)` with purpose `password proof` and `password wrap`.
- **Recovery code:** 32 characters from `ABCDEFGHJKMNPQRSTVWXYZ0123456789`, 160 random bits. The secret is
  `code + "|" + name`, with purposes `recovery proof` and `recovery wrap`.
- **Account key:** 32 random bytes made on the first computer. It never changes and never leaves a computer unsealed.
- **Sealing:** `12 random bytes || AES-256-GCM(key, bytes, additional data = V + about)`, tag at the end. The account key is
  sealed twice: with the password wrap (`key by password`) and the recovery wrap (`key by code`).
- **From the account key:** HKDF with purpose `vault` (locks the sync engine's own key, about `vault key|<uuid>`, and the
  vault's name, about `vault name|<uuid>`), `devices` (computers' names, about `device`) and `mark` (kept on the
  computer only, to notice that another account signed in).

The browser's sync engine encrypts everything with its own random 256-bit vault key before the account code sees it.
Saved passwords travel the same way. A computer adds its own, and keeps the others' among its saved passwords, only where
the person switched that on. All computers of an account share one key, though, so a signed-in computer with the switch off
could still open what the others added. Vaults the server
names `00000000-0000-4000-8000-…` are refused, because the browser reads such names as messages from the extension.
Its chain of commits lets a computer notice a server that rolls back or forks the data. Syncing then stops until the
person signs out and in again.

## What the server has

It stores the hashed name, SHA-256 of the two proofs, the two sealed keys, sealed computer names, SHA-256 of each
computer's sign-in token, and encrypted pieces. It can see how many computers there are, how much is stored and when it
changes. It keeps no addresses and no request log.

## What this does not protect against

- **A weak password.** Whoever copies the server's database can try passwords at 1,000,000 rounds each. The page asks for
  at least 12 characters.
- **A server that lies about who is on the account.** It can't add a computer or change what one says about itself, but it can hide
  one, or keep showing one that was signed out. Quick Shift would still offer that one, and seal for it.
- **A computer that was already in.** Signing it out stops it from fetching anything new. It keeps what it had. Changing
  the password signs out all others but doesn't change the account key.
- **A signed-in device that turns hostile.** It can't pose as another: a Quick Shift id whose keys change is refused. It can
  put another device's own card in its entry, though, and what is sent to that device then goes to it instead. It can't
  open any of it, but the sender is told it was sent. Closing this needs the card's key to sign the server's id.
- **A server that deletes or withholds data.** The browsers keep their own copies.
- **Malware on a signed-in computer.**

## Requests

HTTPS, under `/account/v1/`. Except for the first five, `Authorization: Bearer <token>`. Errors are `{"why": …}`.

| Request | What it does |
| --- | --- |
| `POST signup` | invite, user, auth, rauth, box, rbox, device → device, token |
| `POST signin` | user, auth → box; with device also → device, token |
| `POST recover` | user, rauth → rbox |
| `POST password` | user, auth or rauth, newAuth, newBox, newRauth, newRbox, device → device, token. Signs out all others |
| `POST delete` | user, auth. Deletes everything |
| `GET devices`, `POST device`, `POST signout` | list, rename this one, sign out this or another |
| `GET vault`, `POST vault` | the one vault of the account |
| `GET object`, `PUT object`, `POST collect` | encrypted pieces. A write names the revision it replaces, or fails with 409 |
| `GET news` | whether something changed: sync data, the list of computers, or a waiting message; `wait=1` holds the answer until it does |
| `POST shift`, `GET shift`, `POST shift-done` | Quick Shift messages, already sealed for one device; kept 30 days at most |

## Quick Shift between the account's computers

Each computer makes its own Quick Shift keys, as it does for linking a phone. Its public half, the card, goes into its own
sealed entry in the list of computers, along with the server's id for that computer, so that entries can't be swapped. So only the account's computers can read cards or add one. A message is sealed for one
computer and signed by the sender, exactly as between linked devices, and only then handed to the server. The receiver
takes it only from a computer on the list, with a number higher than the last, and tells the server it is done once it is kept.
The server sees which computer sends to which, when, and how much.

Accounts need a one-time invite code (`node accounts.js invite <folder>`), so strangers can't fill the server.
Wrong passwords are limited per sender and, much more loosely, per account each hour. Large and unfinished requests are
limited per sender or account, and dropped when they stall.
