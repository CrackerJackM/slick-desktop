// Copyright 2026 Redline Development
// Use of this source code is governed by the GPL-3.0 license that can be
// found in the LICENSE file.

#include "chrome/browser/slick/flow/flow_engine.h"

#include <algorithm>
#include <set>
#include <utility>

#include "third_party/boringssl/src/include/openssl/rand.h"

namespace slick::flow {

namespace {

constexpr size_t kMaxStrangers = 16;
constexpr size_t kMaxAccepted = 2000;
constexpr size_t kMaxText = 1024 * 1024;
constexpr uint64_t kGreetSeconds = 10;
constexpr uint64_t kLongestWait = 300;

std::string Hex(const Bytes& b) {
  static constexpr std::string_view kDigits = "0123456789abcdef";
  std::string out;
  for (uint8_t c : b) {
    out += kDigits[c >> 4];
    out += kDigits[c & 15];
  }
  return out;
}

Bytes Raw(std::string_view s) {
  return Bytes(s.begin(), s.end());
}

// Text from another device, safe to store and show even if it isn't UTF-8.
std::string CleanText(const Bytes& body) {
  std::string text(body.begin(), body.end());
  if (!Cbor::Decode(Cbor(text).Encode())) {
    std::ranges::replace_if(
        text, [](char c) { return static_cast<unsigned char>(c) >= 0x80; },
        '?');
  }
  return text;
}

// ---- Reading saved state ----

const Bytes* BytesAt(const Cbor& map, std::string_view key) {
  const Cbor* v = map.Find(key);
  return v ? v->AsBytes() : nullptr;
}
const std::string* TextAt(const Cbor& map, std::string_view key) {
  const Cbor* v = map.Find(key);
  return v ? v->AsText() : nullptr;
}
const uint64_t* UintAt(const Cbor& map, std::string_view key) {
  const Cbor* v = map.Find(key);
  return v ? v->AsUint() : nullptr;
}
const Cbor::Array* ArrayAt(const Cbor& map, std::string_view key) {
  const Cbor* v = map.Find(key);
  return v ? v->AsArray() : nullptr;
}

Cbor Counters(const std::map<Bytes, uint64_t>& counters) {
  Cbor::Array out;
  for (const auto& [id, n] : counters) {
    out.push_back(Cbor(Cbor::Map{{"id", Cbor(id)}, {"n", Cbor(n)}}));
  }
  return Cbor(std::move(out));
}

bool ReadCounters(const Cbor& map,
                  std::string_view key,
                  std::map<Bytes, uint64_t>* out) {
  const Cbor::Array* array = ArrayAt(map, key);
  if (!array) {
    return false;
  }
  for (const Cbor& c : *array) {
    const Bytes* id = BytesAt(c, "id");
    const uint64_t* n = UintAt(c, "n");
    if (!id || !n) {
      return false;
    }
    (*out)[*id] = *n;
  }
  return true;
}

}  // namespace

struct Engine::Link {
  LinkId id = 0;
  bool opened_here = false;
  uint64_t since = 0;
  std::unique_ptr<TlsLink> tls;
  std::unique_ptr<Session> session;
  Bytes buffer;
  std::string found_as;  // the network name it was dialled under
  bool sending = false;
  std::set<std::string> sent;  // sealed files already handed over on it
};

Item::Item() = default;
Item::Item(const Item&) = default;
Item::Item(Item&&) noexcept = default;
Item& Item::operator=(const Item&) = default;
Item& Item::operator=(Item&&) noexcept = default;
Item::~Item() = default;

AccountDevice::AccountDevice() = default;
AccountDevice::AccountDevice(const AccountDevice&) = default;
AccountDevice::AccountDevice(AccountDevice&&) noexcept = default;
AccountDevice& AccountDevice::operator=(const AccountDevice&) = default;
AccountDevice& AccountDevice::operator=(AccountDevice&&) noexcept = default;
AccountDevice::~AccountDevice() = default;

Engine::Waiting::Waiting() = default;
Engine::Waiting::Waiting(const Waiting&) = default;
Engine::Waiting::Waiting(Waiting&&) noexcept = default;
Engine::Waiting& Engine::Waiting::operator=(const Waiting&) = default;
Engine::Waiting& Engine::Waiting::operator=(Waiting&&) noexcept = default;
Engine::Waiting::~Waiting() = default;

Engine::Engine(Host* host, std::string device_name, const Bytes& state)
    : host_(host), name_(std::move(device_name)) {
  if (state.empty()) {
    keys_ = Keys::Generate();
    identity_ = TlsIdentity::Generate(host_->Now());
    usable_ = !identity_.certificate.empty() && Save();
    return;
  }
  usable_ = Load(state);
  if (usable_) {
    Tidy();
  }
}

Engine::~Engine() = default;

// ---- Saving ---------------------------------------------------------------

bool Engine::Load(const Bytes& state) {
  const std::optional<Cbor> map = Cbor::Decode(state);
  if (!map) {
    return false;
  }
  const uint64_t* version = UintAt(*map, "v");
  const Bytes* id = BytesAt(*map, "id");
  const Bytes* agree = BytesAt(*map, "agree");
  const Bytes* sign = BytesAt(*map, "sign");
  const Bytes* tls_key = BytesAt(*map, "tls-key");
  const Bytes* tls_cert = BytesAt(*map, "tls-cert");
  const Cbor::Array* peers = ArrayAt(*map, "peers");
  const Cbor::Array* items = ArrayAt(*map, "items");
  const Cbor::Array* waiting = ArrayAt(*map, "waiting");
  const Cbor::Array* accepted = ArrayAt(*map, "accepted");
  if (!version || *version != 1 || !id || id->size() != kIdLength || !agree ||
      agree->size() != kKeyLength || !sign || sign->size() != kKeyLength ||
      !tls_key || !tls_cert || !peers || !items || !waiting || !accepted ||
      !ReadCounters(*map, "sent", &sent_counters_) ||
      !ReadCounters(*map, "last", &last_counters_)) {
    return false;
  }
  keys_.id = *id;
  keys_.agree_private = *agree;
  keys_.sign_seed = *sign;
  identity_ = {*tls_key, *tls_cert};
  for (const Cbor& c : *peers) {
    std::optional<Peer> peer = Peer::FromCbor(c);
    if (!peer) {
      return false;
    }
    peers_.push_back(*std::move(peer));
  }
  // Not there in what an older Slick saved.
  if (const Cbor::Array* account = ArrayAt(*map, "account")) {
    for (const Cbor& c : *account) {
      std::optional<Peer> peer = Peer::FromCbor(c);
      if (!peer) {
        return false;
      }
      account_.push_back(*std::move(peer));
    }
  }
  for (const Cbor& c : *items) {
    const Bytes* item = BytesAt(c, "id");
    const Bytes* peer = BytesAt(c, "peer");
    const uint64_t* mine = UintAt(c, "mine");
    const uint64_t* delivered = UintAt(c, "delivered");
    const uint64_t* date = UintAt(c, "date");
    const uint64_t* size = UintAt(c, "size");
    const std::string* kind = TextAt(c, "kind");
    const std::string* text = TextAt(c, "text");
    const Bytes* file = BytesAt(c, "file");
    if (!item || !peer || !mine || !delivered || !date || !size || !kind ||
        !text || !file) {
      return false;
    }
    Item i;
    i.id = *item;
    i.peer = *peer;
    i.mine = *mine != 0;
    i.delivered = *delivered != 0;
    i.date = *date;
    i.kind = *kind;
    i.text = *text;
    i.size = *size;
    i.file.assign(file->begin(), file->end());
    items_.push_back(std::move(i));
  }
  for (const Cbor& c : *waiting) {
    const Bytes* to = BytesAt(c, "to");
    const Bytes* item = BytesAt(c, "id");
    const std::string* file = TextAt(c, "file");
    const uint64_t* added = UintAt(c, "added");
    if (!to || !item || !file || !added) {
      return false;
    }
    Waiting w;
    w.to = *to;
    w.id = *item;
    w.file = *file;
    w.added = *added;
    waiting_.push_back(std::move(w));
  }
  for (const Cbor& c : *accepted) {
    if (!c.AsBytes()) {
      return false;
    }
    accepted_.push_back(*c.AsBytes());
  }
  return true;
}

bool Engine::Save() {
  Cbor::Array peers, account, items, waiting, accepted;
  for (const Peer& p : peers_) {
    peers.push_back(p.ToCbor());
  }
  for (const Peer& p : account_) {
    account.push_back(p.ToCbor());
  }
  for (const Item& i : items_) {
    items.push_back(Cbor(Cbor::Map{
        {"id", Cbor(i.id)},
        {"peer", Cbor(i.peer)},
        {"mine", Cbor(uint64_t{i.mine})},
        {"delivered", Cbor(uint64_t{i.delivered})},
        {"date", Cbor(i.date)},
        {"kind", Cbor(i.kind)},
        {"text", Cbor(i.text)},
        {"size", Cbor(i.size)},
        // A path need not be UTF-8 everywhere.
        {"file", Cbor(Raw(i.file))},
    }));
  }
  for (const Waiting& w : waiting_) {
    waiting.push_back(Cbor(Cbor::Map{{"to", Cbor(w.to)},
                                     {"id", Cbor(w.id)},
                                     {"file", Cbor(w.file)},
                                     {"added", Cbor(w.added)}}));
  }
  for (const Bytes& id : accepted_) {
    accepted.push_back(Cbor(id));
  }
  return host_->SaveState(
      Cbor(Cbor::Map{
               {"v", Cbor(uint64_t{1})},
               {"id", Cbor(keys_.id)},
               {"agree", Cbor(keys_.agree_private)},
               {"sign", Cbor(keys_.sign_seed)},
               {"tls-key", Cbor(identity_.private_key)},
               {"tls-cert", Cbor(identity_.certificate)},
               {"peers", Cbor(std::move(peers))},
               {"account", Cbor(std::move(account))},
               {"items", Cbor(std::move(items))},
               {"waiting", Cbor(std::move(waiting))},
               {"accepted", Cbor(std::move(accepted))},
               {"sent", Counters(sent_counters_)},
               {"last", Counters(last_counters_)},
           })
          .Encode());
}

void Engine::Tidy() {
  const uint64_t now = host_->Now();
  const auto old = [&](uint64_t date) {
    return now > date && now - date > kItemLifeSeconds;
  };
  const std::vector<std::string> files =
      Take([&](const Waiting& w) { return old(w.added); });
  const size_t gone =
      std::erase_if(items_, [&](const Item& i) { return old(i.date); });
  if ((!files.empty() || gone) && Save()) {
    Erase(files);
    host_->Changed();
  }
}

std::set<std::string> Engine::SealedNames() const {
  std::set<std::string> out;
  for (const Waiting& w : waiting_) {
    out.insert(w.file);
  }
  return out;
}

std::vector<std::string> Engine::Take(
    const std::function<bool(const Waiting&)>& gone) {
  std::vector<std::string> files;
  std::erase_if(waiting_, [&](const Waiting& w) {
    if (!gone(w)) {
      return false;
    }
    files.push_back(w.file);
    return true;
  });
  return files;
}

void Engine::Erase(const std::vector<std::string>& files) {
  for (const std::string& f : files) {
    host_->EraseSealed(f);
  }
}

const Peer* Engine::FindPeer(const Bytes& id) const {
  if (const auto it = std::ranges::find(peers_, id, &Peer::id);
      it != peers_.end()) {
    return &*it;
  }
  const auto it = std::ranges::find(account_, id, &Peer::id);
  return it == account_.end() ? nullptr : &*it;
}

bool Engine::IsAccount(const Bytes& peer) const {
  return std::ranges::find(account_, peer, &Peer::id) != account_.end();
}

const Peer* Engine::FindByFingerprint(const Bytes& print) const {
  const auto it = std::ranges::find(peers_, print, &Peer::tls_fingerprint);
  return it == peers_.end() ? nullptr : &*it;
}

bool Engine::IsOnline(const Bytes& peer) const {
  return live_.contains(peer);
}

// ---- Pairing --------------------------------------------------------------

std::string Engine::MakeOffer(std::vector<std::string> reach) {
  CancelPairing();
  if (!usable_) {
    return std::string();
  }
  Offer offer;
  offer.peer = keys_.ToPeer(name_, identity_.Fingerprint());
  offer.secret.resize(32);
  RAND_bytes(offer.secret.data(), offer.secret.size());
  offer.reach = std::move(reach);
  offer.expires = host_->Now() + kPairingLifeSeconds;
  offer_ = std::move(offer);
  return OfferCode(*offer_);
}

void Engine::CancelPairing() {
  offer_.reset();
  asking_.reset();
  check_code_.clear();
  const LinkId link = std::exchange(asking_link_, 0);
  if (link) {
    Drop(link);
  }
}

void Engine::TakePairAnswer(LinkId id, const Bytes& answer) {
  Link* link = Get(id);
  Problem problem = Problem::kNone;
  if (!offer_ || link->opened_here || host_->Now() > offer_->expires) {
    return Drop(id);
  }
  std::optional<Peer> peer = ReadPairAnswer(answer, offer_->secret, &problem);
  // The certificate named inside must be the one it showed.
  if (!peer || peer->tls_fingerprint != link->tls->fingerprint() ||
      peer->id == keys_.id) {
    return Drop(id);
  }
  check_code_ = CheckCode(offer_->peer, *peer, offer_->secret);
  asking_ = std::move(peer);
  asked_at_ = host_->Now();
  asking_link_ = id;
  // A code works once.
  offer_.reset();
  Send(link, {Wire::Type::kPaired, {}});
  host_->Changed();
}

bool Engine::ConfirmPairing() {
  if (!asking_) {
    return false;
  }
  const Peer peer = *asking_;
  const std::vector<Peer> before = peers_;
  const std::vector<Peer> account_before = account_;
  std::erase_if(peers_, [&](const Peer& p) { return p.id == peer.id; });
  std::erase_if(account_, [&](const Peer& p) { return p.id == peer.id; });
  peers_.push_back(peer);
  if (!Save()) {
    peers_ = before;
    account_ = account_before;
    return false;
  }
  CancelPairing();
  relayed_.erase(peer.id);
  routes_.erase(peer.id);
  // The phone may already have been tried while it was a stranger.
  tries_.clear();
  host_->Changed();
  return true;
}

void Engine::Remove(Bytes peer) {
  std::erase_if(peers_, [&](const Peer& p) { return p.id == peer; });
  // Counters stay, in case the same device is paired again.
  const std::vector<std::string> files =
      Take([&](const Waiting& w) { return w.to == peer; });
  std::erase_if(items_, [&](const Item& i) {
    return i.peer == peer && i.mine && !i.delivered;
  });
  if (Save()) {
    Erase(files);
  }
  std::vector<LinkId> theirs;
  for (const auto& [id, link] : links_) {
    if (link->session && link->session->peer().id == peer) {
      theirs.push_back(id);
    }
  }
  for (LinkId id : theirs) {
    Drop(id);
  }
  host_->Changed();
}

// ---- Computers on the same Slick account ----------------------------------

Bytes Engine::Card() const {
  return usable_ ? keys_.ToPeer(name_, identity_.Fingerprint()).ToCbor().Encode()
                 : Bytes();
}

void Engine::SetAccount(const std::vector<AccountDevice>& devices) {
  if (!usable_) {
    return;
  }
  std::vector<Peer> now;
  std::map<Bytes, std::string> routes;
  std::set<Bytes> disputed;
  const auto same_keys = [](const Peer& a, const Peer& b) {
    return a.agree == b.agree && a.sign == b.sign;
  };
  for (const AccountDevice& d : devices) {
    const std::optional<Cbor> card = Cbor::Decode(d.card);
    std::optional<Peer> peer = card ? Peer::FromCbor(*card) : std::nullopt;
    // A paired device keeps its own way of being reached. Of two entries with
    // the same keys the later one counts; the other is an old sign-in.
    if (!peer || peer->id == keys_.id ||
        std::ranges::find(peers_, peer->id, &Peer::id) != peers_.end()) {
      continue;
    }
    // A device's id and keys are made together and never change. Another card
    // with its id and other keys is a device posing as it: the one known first
    // stays, and between two unknown ones neither is trusted.
    const auto known = std::ranges::find(account_, peer->id, &Peer::id);
    const auto other = std::ranges::find(now, peer->id, &Peer::id);
    if (known != account_.end()) {
      if (!same_keys(*known, *peer)) {
        continue;
      }
    } else if (other != now.end() && !same_keys(*other, *peer)) {
      disputed.insert(peer->id);
      continue;
    }
    if (!d.name.empty()) {
      Peer named = *peer;
      named.name = d.name;
      // Only a name that can be read back from the saved state.
      if (const auto c = Cbor::Decode(named.ToCbor().Encode());
          c && Peer::FromCbor(*c)) {
        peer = std::move(named);
      }
    }
    routes[peer->id] = d.device;
    std::erase_if(now, [&](const Peer& p) { return p.id == peer->id; });
    now.push_back(*std::move(peer));
  }
  for (const Bytes& id : disputed) {
    routes.erase(id);
    std::erase_if(now, [&](const Peer& p) { return p.id == id; });
  }

  const auto same = [](const Peer& a, const Peer& b) {
    return a.ToCbor().Encode() == b.ToCbor().Encode();
  };
  if (!std::ranges::equal(now, account_, same)) {
    const std::vector<Peer> before = std::exchange(account_, std::move(now));
    std::vector<std::string> files;
    for (const Peer& p : before) {
      const auto kept = std::ranges::find(account_, p.id, &Peer::id);
      if (kept != account_.end() && same(*kept, p)) {
        continue;
      }
      relayed_.erase(p.id);
      if (kept != account_.end()) {
        continue;
      }
      const std::vector<std::string> theirs =
          Take([&](const Waiting& w) { return w.to == p.id; });
      files.insert(files.end(), theirs.begin(), theirs.end());
      std::erase_if(items_, [&](const Item& i) {
        return i.peer == p.id && i.mine && !i.delivered;
      });
    }
    if (Save()) {
      Erase(files);
    }
  }
  routes_ = std::move(routes);
  held_back_.clear();
  account_ready_ = true;
  host_->Changed();
  PumpAccount();
}

// Hands over what waits for the account's computers, one message at a time and
// in order.
void Engine::PumpAccount() {
  if (!account_ready_ || !relaying_.empty()) {
    return;
  }
  for (const Waiting& w : waiting_) {
    const auto route = routes_.find(w.to);
    if (route == routes_.end() || held_back_.contains(w.to)) {
      continue;
    }
    const std::optional<Bytes> sealed = host_->ReadSealed(w.file);
    if (!sealed) {
      const Bytes id = w.id;
      const Bytes to = w.to;
      Forget(id, to, true);
      return PumpAccount();
    }
    relaying_ = w.file;
    host_->Relay(route->second, w.file, *sealed);
    return;
  }
}

void Engine::Relayed(const std::string& file, Relay how) {
  if (relaying_.empty() || file != relaying_) {
    return;
  }
  relaying_.clear();
  if (how == Relay::kFailed) {
    account_ready_ = false;
    return;
  }
  const auto it = std::ranges::find(waiting_, file, &Waiting::file);
  if (how == Relay::kNotThisOne) {
    if (it != waiting_.end()) {
      held_back_.insert(it->to);
    }
    return PumpAccount();
  }
  // Taken back meanwhile, or its computer left.
  if (it != waiting_.end()) {
    const Bytes id = it->id;
    const Bytes to = it->to;
    waiting_.erase(it);
    if (std::ranges::none_of(waiting_, [&](const Waiting& w) {
          return w.id == id && w.to == to;
        })) {
      for (Item& i : items_) {
        if (i.id == id && i.peer == to && i.mine) {
          i.delivered = true;
        }
      }
      host_->Changed();
    }
    if (Save()) {
      Erase({file});
    }
  }
  PumpAccount();
}

Engine::Taken Engine::TakeRelayed(const Bytes& envelope) {
  std::map<Bytes, uint64_t> none;
  // A device linked with a code may send through the account too, when it no
  // longer has the link itself. The signature says who it is.
  std::vector<Peer> everyone = account_;
  everyone.insert(everyone.end(), peers_.begin(), peers_.end());
  const Opened opened = Open(envelope, keys_, everyone, &none);
  if (opened.problem == Problem::kUnknownSender) {
    return Taken::kUnknown;
  }
  if (!usable_ || opened.problem != Problem::kNone) {
    return Taken::kDone;
  }
  const Peer from = opened.from;
  const auto last = last_counters_.find(from.id);
  if (last != last_counters_.end() && opened.message.counter <= last->second) {
    return Taken::kDone;
  }
  std::unique_ptr<Session>& session = relayed_[from.id];
  if (!session) {
    session = std::make_unique<Session>(
        keys_, from,
        last == last_counters_.end() ? std::nullopt
                                     : std::optional<uint64_t>(last->second),
        [](const Bytes&) { return false; });
    // The signature says who it is, so nobody has to say hello.
    session->Take(Wire(Wire::Type::kHello, from.id).Encode());
  }
  Taken taken = Taken::kMore;
  for (const Step& step :
       session->Take(Wire(Wire::Type::kItem, envelope).Encode())) {
    std::string file;
    switch (step.type) {
      case Step::Type::kReceivedFile:
        if (std::optional<std::string> kept =
                host_->KeepFile(*step.message.name, step.data)) {
          file = *std::move(kept);
        } else {
          relayed_.erase(from.id);
          return Taken::kFailed;
        }
        [[fallthrough]];
      case Step::Type::kReceived:
        if (!Keep(step.message, file, *session)) {
          if (!file.empty()) {
            host_->DropFile(file);
          }
          relayed_.erase(from.id);
          return Taken::kFailed;
        }
        taken = Taken::kDone;
        break;
      case Step::Type::kClose:
        relayed_.erase(from.id);
        return Taken::kDone;
      case Step::Type::kSend:
      case Step::Type::kDelivered:
        break;
    }
  }
  return taken;
}

// ---- Sending --------------------------------------------------------------

bool Engine::Queue(const Peer& peer,
                   Item item,
                   uint64_t count,
                   const std::function<Message(uint64_t, uint64_t)>& make) {
  const uint64_t first = sent_counters_[peer.id] + 1;
  const uint64_t now = host_->Now();
  std::vector<Waiting> added;
  std::vector<std::string> files;
  bool ok = true;
  for (uint64_t i = 0; i < count && ok; ++i) {
    const std::string file = Hex(RandomId());
    files.push_back(file);
    ok = host_->WriteSealed(file, Seal(make(i, first), keys_, peer));
    Waiting w;
    w.to = peer.id;
    w.id = item.id;
    w.file = file;
    w.added = now;
    added.push_back(std::move(w));
  }
  if (!ok) {
    Erase(files);
    return false;
  }
  waiting_.insert(waiting_.end(), added.begin(), added.end());
  sent_counters_[peer.id] = first + count - 1;
  item.peer = peer.id;
  item.mine = true;
  item.date = now;
  const Bytes id = item.id;
  items_.push_back(std::move(item));
  // A counter must be on disk before anything sealed with it leaves.
  if (!Save()) {
    Take([&](const Waiting& w) { return w.id == id; });
    items_.pop_back();
    Erase(files);
    // The counter stays used: a number must never seal two messages.
    return false;
  }
  host_->Changed();
  Pump(peer.id);
  return true;
}

bool Engine::SendText(const Bytes& to,
                      const std::string& kind,
                      const std::string& text) {
  const Peer* found = FindPeer(to);
  if (!found || text.empty() || text.size() > kMaxText ||
      (kind != "link" && kind != "tab" && kind != "text")) {
    return false;
  }
  const Peer peer = *found;
  Message m;
  m.id = RandomId();
  m.time = host_->Now();
  m.kind = kind;
  m.body = Raw(text);
  Item item;
  item.id = m.id;
  item.kind = kind;
  item.text = CleanText(m.body);
  return Queue(peer, std::move(item), 1, [&](uint64_t, uint64_t first) {
    m.counter = first;
    return m;
  });
}

bool Engine::SendFile(const Bytes& to,
                      const Bytes& data,
                      const std::string& name,
                      const std::string& mime,
                      bool is_image) {
  const Peer* found = FindPeer(to);
  if (!found || data.size() > kLargestFile) {
    return false;
  }
  const Peer peer = *found;
  Item item;
  item.kind = is_image ? "image" : "file";
  item.text = CleanText(Raw(name));
  item.size = data.size();
  const FilePieces pieces(data, item.text, mime, item.kind, host_->Now());
  item.id = pieces.At(0, 0).id;
  return Queue(peer, std::move(item), pieces.count(),
               [&](uint64_t i, uint64_t first) { return pieces.At(i, first); });
}

void Engine::Forget(Bytes item, Bytes peer, bool mine) {
  std::erase_if(items_, [&](const Item& i) {
    return i.id == item && i.peer == peer && i.mine == mine;
  });
  std::vector<std::string> files;
  if (mine) {
    files = Take(
        [&](const Waiting& w) { return w.id == item && w.to == peer; });
  }
  if (Save()) {
    Erase(files);
  }
  host_->Changed();
}

void Engine::Delivered(const Bytes& id, const Bytes& peer) {
  const std::vector<std::string> files =
      Take([&](const Waiting& w) { return w.id == id && w.to == peer; });
  for (Item& i : items_) {
    if (i.id == id && i.peer == peer && i.mine) {
      i.delivered = true;
    }
  }
  if (Save()) {
    Erase(files);
  }
  host_->Changed();
}

// Hands over what waits for a device, one message at a time and in order.
void Engine::Pump(const Bytes& peer) {
  if (IsAccount(peer)) {
    return PumpAccount();
  }
  const auto live = live_.find(peer);
  Link* link = live == live_.end() ? nullptr : Get(live->second);
  if (!link || link->sending) {
    return;
  }
  for (const Waiting& w : waiting_) {
    if (w.to != peer || link->sent.contains(w.file)) {
      continue;
    }
    const std::optional<Bytes> sealed = host_->ReadSealed(w.file);
    if (!sealed) {
      // Its file is gone, so the item can never be whole.
      const Bytes id = w.id;
      Forget(id, peer, true);
      return Pump(peer);
    }
    link->sent.insert(w.file);
    link->sending = true;
    Send(link, {Wire::Type::kItem, *sealed});
    return;
  }
}

// ---- Connections ----------------------------------------------------------

// Who may finish a handshake. While a code is live any certificate may knock,
// because the phone's is not known yet; it still has to know the secret.
bool Engine::Accepts(const Bytes& fingerprint, bool opened_here) const {
  return FindByFingerprint(fingerprint) ||
         (!opened_here && offer_ && host_->Now() <= offer_->expires);
}

Engine::Link* Engine::Add(bool opened_here) {
  auto link = std::make_unique<Link>();
  link->id = next_link_++;
  link->opened_here = opened_here;
  link->since = host_->Now();
  link->tls = TlsLink::Create(
      identity_, opened_here, [this, opened_here](const Bytes& print) {
        return Accepts(print, opened_here);
      });
  if (!link->tls) {
    return nullptr;
  }
  Link* raw = link.get();
  links_[raw->id] = std::move(link);
  return raw;
}

Engine::Link* Engine::Get(LinkId id) {
  const auto it = links_.find(id);
  return it == links_.end() ? nullptr : it->second.get();
}

std::optional<Engine::LinkId> Engine::Accepted() {
  // Strangers can't pile up connections.
  if (!usable_ || links_.size() - live_.size() >= kMaxStrangers) {
    return std::nullopt;
  }
  Link* link = Add(false);
  return link ? std::optional<LinkId>(link->id) : std::nullopt;
}

void Engine::Connected(LinkId id) {
  Link* link = Get(id);
  if (!link) {
    return;
  }
  if (!link->tls->Start()) {
    return Drop(id);
  }
  Flush(link);
}

void Engine::Flush(Link* link) {
  const Bytes out = link->tls->TakeOutgoing();
  if (!out.empty()) {
    host_->Write(link->id, out);
  }
}

void Engine::Send(Link* link, const Wire& wire) {
  if (link->tls->Send(WrapFrame(wire.Encode()))) {
    Flush(link);
  }
}

void Engine::Drop(LinkId id) {
  Link* link = Get(id);
  if (!link) {
    return;
  }
  link->tls->Finish();
  Flush(link);
  host_->Close(id);
  Closed(id);
}

void Engine::Closed(LinkId id) {
  Link* link = Get(id);
  if (!link) {
    return;
  }
  Bytes peer;
  if (link->session) {
    peer = link->session->peer().id;
  }
  links_.erase(id);
  if (asking_link_ == id) {
    // The phone ends this connection when its person has answered. The question
    // here stays open.
    asking_link_ = 0;
  }
  const auto live = live_.find(peer);
  if (live != live_.end() && live->second == id) {
    live_.erase(live);
    host_->Changed();
  }
}

void Engine::Wrote(LinkId id) {
  Link* link = Get(id);
  if (!link || !link->sending) {
    return;
  }
  link->sending = false;
  if (link->session) {
    const Bytes peer = link->session->peer().id;
    Pump(peer);
  }
}

void Engine::Received(LinkId id, const Bytes& bytes) {
  Link* link = Get(id);
  if (!link) {
    return;
  }
  const bool was_ready = link->tls->ready();
  const bool open = link->tls->Receive(bytes, &link->buffer);
  Flush(link);
  if (!was_ready && link->tls->ready()) {
    if (const Peer* peer = FindByFingerprint(link->tls->fingerprint())) {
      std::optional<uint64_t> last;
      if (const auto it = last_counters_.find(peer->id);
          it != last_counters_.end()) {
        last = it->second;
      }
      link->session = std::make_unique<Session>(
          keys_, *peer, last, [this](const Bytes& item) {
            return std::ranges::find(accepted_, item) != accepted_.end();
          });
      if (link->opened_here) {
        owners_[link->found_as] = peer->id;
        tries_.erase(link->found_as);
        // The side that was called answers hello with hello. It can't go first:
        // a paired phone scanning a new code expects nothing before its answer.
        Send(link, link->session->Hello());
      }
    }
  }
  std::vector<Bytes> frames;
  const bool sound = TakeFrames(&link->buffer, &frames);
  for (const Bytes& frame : frames) {
    if (!Get(id)) {
      return;
    }
    TakeFrame(id, frame);
  }
  if (!open || !sound) {
    Drop(id);
  }
}

// The first good hello on a connection. False if this one loses to another.
bool Engine::Greeted(LinkId id) {
  Link* link = Get(id);
  const Bytes peer = link->session->peer().id;
  if (!link->opened_here) {
    Send(link, link->session->Hello());
  }
  // Of two connections, both sides keep the one opened by the device with the
  // lower id; of two from one side, the newer.
  if (const auto old = live_.find(peer); old != live_.end()) {
    const LinkId old_id = old->second;
    const auto opener = [&](bool here) -> const Bytes& {
      return here ? keys_.id : peer;
    };
    const Bytes& old_opener = opener(Get(old_id)->opened_here);
    if (old_opener < opener(link->opened_here)) {
      Drop(id);
      return false;
    }
    live_.erase(old);
    Drop(old_id);
  }
  live_[peer] = id;
  host_->Changed();
  Pump(peer);
  return true;
}

void Engine::TakeFrame(LinkId id, const Bytes& frame) {
  Link* link = Get(id);
  if (!link->session || !link->session->greeted()) {
    Problem problem = Problem::kNone;
    const std::optional<Wire> wire = Wire::Decode(frame, &problem);
    if (wire && wire->type == Wire::Type::kPair && id != asking_link_) {
      return TakePairAnswer(id, wire->data);
    }
  }
  if (!link->session) {
    return Drop(id);
  }
  Session& session = *link->session;
  const Bytes peer = session.peer().id;
  if (const auto it = last_counters_.find(peer); it != last_counters_.end()) {
    session.CatchUp(it->second);
  }
  const bool first = !session.greeted();
  for (const Step& step : session.Take(frame)) {
    switch (step.type) {
      case Step::Type::kSend:
        Send(link, step.wire);
        break;
      case Step::Type::kDelivered:
        Delivered(step.data, peer);
        break;
      case Step::Type::kReceived:
        // The other device hears that it arrived only if it could be kept.
        if (!Keep(step.message, std::string(), session)) {
          return Drop(id);
        }
        break;
      case Step::Type::kReceivedFile: {
        const std::optional<std::string> file =
            host_->KeepFile(*step.message.name, step.data);
        if (!file || !Keep(step.message, *file, session)) {
          if (file) {
            host_->DropFile(*file);
          }
          return Drop(id);
        }
        break;
      }
      case Step::Type::kClose:
        return Drop(id);
    }
  }
  if (first && session.greeted()) {
    Greeted(id);
  }
}

bool Engine::Keep(const Message& m,
                  const std::string& file,
                  const Session& session) {
  const Bytes peer = session.peer().id;
  const std::optional<uint64_t> before =
      last_counters_.contains(peer)
          ? std::optional<uint64_t>(last_counters_[peer])
          : std::nullopt;
  last_counters_[peer] = session.last_counter().value_or(0);
  accepted_.push_back(m.id);
  if (accepted_.size() > kMaxAccepted) {
    accepted_.erase(accepted_.begin());
  }
  // Kinds this version has no use for are confirmed and dropped.
  const bool shown = m.kind == "link" || m.kind == "tab" || m.kind == "text" ||
                     m.kind == "file" || m.kind == "image";
  if (shown) {
    Item item;
    item.id = m.id;
    item.peer = peer;
    item.date = host_->Now();
    item.kind = m.kind;
    item.text = m.name ? *m.name : CleanText(m.body);
    item.size = m.size.value_or(0);
    item.file = file;
    items_.push_back(std::move(item));
  }
  if (!Save()) {
    if (before) {
      last_counters_[peer] = *before;
    } else {
      last_counters_.erase(peer);
    }
    accepted_.pop_back();
    if (shown) {
      items_.pop_back();
    }
    return false;
  }
  if (shown) {
    host_->Arrived(items_.back());
    host_->Changed();
  }
  return true;
}

// ---- Finding devices ------------------------------------------------------

bool Engine::WantsToFind() const {
  return usable_ && live_.size() < peers_.size();
}

// Dials what is on the network while a paired device isn't connected. One that
// turns out to be a stranger's is asked less and less often.
void Engine::Saw(const std::vector<Found>& found) {
  if (!WantsToFind()) {
    return;
  }
  const uint64_t now = host_->Now();
  for (const Found& f : found) {
    if (links_.size() - live_.size() >= kMaxStrangers) {
      return;
    }
    if (const auto owner = owners_.find(f.name);
        owner != owners_.end() && IsOnline(owner->second)) {
      continue;
    }
    if (std::ranges::any_of(links_, [&](const auto& l) {
          return l.second->found_as == f.name;
        })) {
      continue;
    }
    if (tries_.size() > 500) {
      tries_.clear();
    }
    Tries& tries = tries_[f.name];
    if (tries.next > now) {
      continue;
    }
    tries.count = std::min(tries.count + 1, 7);
    tries.next = now + std::min<uint64_t>(kLongestWait,
                                          uint64_t{5} << (tries.count - 1));
    Link* link = Add(true);
    if (!link) {
      return;
    }
    link->found_as = f.name;
    host_->Dial(link->id, f.address, f.port);
  }
}

void Engine::Tick() {
  const uint64_t now = host_->Now();
  if (offer_ && now > offer_->expires) {
    offer_.reset();
    host_->Changed();
  }
  if (asking_ && now > asked_at_ + kConfirmLifeSeconds) {
    CancelPairing();
    host_->Changed();
  }
  // One that never says who it is is let go.
  std::vector<LinkId> silent;
  for (const auto& [id, link] : links_) {
    if (id != asking_link_ && !(link->session && link->session->greeted()) &&
        now > link->since + kGreetSeconds) {
      silent.push_back(id);
    }
  }
  for (LinkId id : silent) {
    Drop(id);
  }
  Tidy();
}

}  // namespace slick::flow
