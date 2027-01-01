// Copyright 2026 Redline Development
// Use of this source code is governed by the GPL-3.0 license that can be
// found in the LICENSE file.

// Two whole Flow engines talking through memory instead of a network: pairing,
// items and files both ways, lost connections, lost confirmations, restarts,
// full disks, strangers and random input. Run by run-flow-tests.sh.

#include <stdio.h>

#include <deque>
#include <random>
#include <utility>

#include "chrome/browser/slick/flow/flow_engine.h"

using namespace slick::flow;

namespace {

int g_run = 0;
int g_failed = 0;

#define CHECK_THAT(x)                                  \
  do {                                                 \
    ++g_run;                                           \
    if (!(x)) {                                        \
      ++g_failed;                                      \
      printf("FAILED line %d: %s\n", __LINE__, #x);    \
    }                                                  \
  } while (0)

uint64_t g_now = 1798000000;

struct Net;

struct Side : Engine::Host {
  Side(Net* net, std::string name) : net(net), name(std::move(name)) { Restart(); }

  void Restart() { engine = std::make_unique<Engine>(this, name, state); }

  uint64_t Now() override { return g_now; }
  bool SaveState(const Bytes& s) override {
    if (disk_full) return false;
    state = s;
    return true;
  }
  bool WriteSealed(const std::string& n, const Bytes& b) override {
    if (disk_full || (sealed_room == 0)) return false;
    --sealed_room;
    sealed[n] = b;
    return true;
  }
  std::optional<Bytes> ReadSealed(const std::string& n) override {
    auto it = sealed.find(n);
    if (it == sealed.end()) return std::nullopt;
    return it->second;
  }
  void EraseSealed(const std::string& n) override { sealed.erase(n); }
  std::optional<std::string> KeepFile(const std::string& n, const Bytes& d) override {
    if (disk_full) return std::nullopt;
    files[n] = d;
    return "/kept/" + n;
  }
  void DropFile(const std::string& f) override { files.erase(f.substr(6)); }
  void Dial(int link, const std::string& address, uint16_t port) override;
  void Write(int link, const Bytes& bytes) override;
  void Close(int link) override;
  void Relay(const std::string& device, const std::string& file, const Bytes& envelope) override {
    relays.push_back({device, file, envelope});
  }
  void Changed() override { ++changes; }
  void Arrived(const Item& i) override { arrived.push_back(i); }

  Net* net;
  std::string name;
  Bytes state;
  std::map<std::string, Bytes> sealed;
  std::map<std::string, Bytes> files;
  struct Relayed {
    std::string device, file;
    Bytes envelope;
  };
  std::vector<Relayed> relays;
  std::vector<Item> arrived;
  int changes = 0;
  int sealed_room = 1 << 20;
  bool disk_full = false;
  std::unique_ptr<Engine> engine;
};

// Everything that is on its way, in order.
struct Net {
  struct End {
    Side* side;
    int link;
    bool operator<(const End& o) const { return std::tie(side, link) < std::tie(o.side, o.link); }
  };
  struct Event {
    enum { kConnect, kBytes, kWrote, kClosed } what;
    End to;
    Bytes bytes;
  };
  std::map<End, End> joined;
  std::map<std::string, Side*> at;  // address to side
  std::deque<Event> events;
  // Loses everything after this many more writes, as if the Wi-Fi went.
  int writes_left = 1 << 30;

  void Cut() {
    auto all = std::exchange(joined, {});
    events.clear();
    for (auto& [from, to] : all) from.side->engine->Closed(from.link);
  }
  void Run() {
    while (!events.empty()) {
      Event e = std::move(events.front());
      events.pop_front();
      Engine& to = *e.to.side->engine;
      switch (e.what) {
        case Event::kConnect: to.Connected(e.to.link); break;
        case Event::kBytes:
          // In odd sizes, the way a network would.
          for (size_t i = 0; i < e.bytes.size();) {
            size_t n = std::min<size_t>(e.bytes.size() - i, e.bytes.size() > 5000 ? 40001 : 333);
            if (joined.count(e.to)) to.Received(e.to.link, Bytes(e.bytes.begin() + i, e.bytes.begin() + i + n));
            i += n;
          }
          break;
        case Event::kWrote: to.Wrote(e.to.link); break;
        case Event::kClosed: to.Closed(e.to.link); break;
      }
      if (writes_left <= 0) {
        writes_left = 1 << 30;
        Cut();
      }
    }
  }
};

void Side::Dial(int link, const std::string& address, uint16_t) {
  Side* other = net->at.count(address) ? net->at[address] : nullptr;
  std::optional<int> theirs = other ? other->engine->Accepted() : std::nullopt;
  if (!theirs) {
    net->events.push_back({Net::Event::kClosed, {this, link}, {}});
    return;
  }
  net->joined[{this, link}] = {other, *theirs};
  net->joined[{other, *theirs}] = {this, link};
  net->events.push_back({Net::Event::kConnect, {this, link}, {}});
}
void Side::Write(int link, const Bytes& bytes) {
  auto it = net->joined.find({this, link});
  if (it == net->joined.end()) return;
  --net->writes_left;
  net->events.push_back({Net::Event::kBytes, it->second, bytes});
  net->events.push_back({Net::Event::kWrote, {this, link}, {}});
}
void Side::Close(int link) {
  auto it = net->joined.find({this, link});
  if (it == net->joined.end()) return;
  net->events.push_back({Net::Event::kClosed, it->second, {}});
  net->joined.erase({this, link});
}

Found At(const std::string& address) {
  Found f;
  f.name = "name-" + address;
  f.address = address;
  f.port = 1;
  return f;
}

// Plays the phone's part in pairing, which the engine itself doesn't have.
struct Phone {
  Keys keys = Keys::Generate();
  TlsIdentity identity = TlsIdentity::Generate(g_now);
  Peer peer() const { return keys.ToPeer("Phone", identity.Fingerprint()); }
};

// Sends `frames` to `to` as a stranger with `identity` and returns what came back.
std::vector<Bytes> Knock(Side& to, const TlsIdentity& identity, const std::vector<Bytes>& frames, bool* refused = nullptr) {
  struct Catch : Net {} net;
  Net* old = std::exchange(to.net, &net);
  auto link = to.engine->Accepted();
  auto tls = TlsLink::Create(identity, true, [](const Bytes&) { return true; });
  Side nobody(&net, "nobody");
  Net::End here{&nobody, -1}, there{&to, *link};
  net.joined[here] = there;
  net.joined[there] = here;
  tls->Start();
  Bytes plain;
  bool sent = false, open = true;
  for (int i = 0; i < 10; ++i) {
    if (Bytes b = tls->TakeOutgoing(); !b.empty()) to.engine->Received(*link, b);
    while (!net.events.empty()) {
      Net::Event e = std::move(net.events.front());
      net.events.pop_front();
      if (e.what == Net::Event::kBytes && open) open = tls->Receive(e.bytes, &plain);
      if (e.what == Net::Event::kClosed) open = false;
    }
    if (tls->ready() && !sent) {
      sent = true;
      for (const Bytes& f : frames) tls->Send(WrapFrame(f));
    }
  }
  to.engine->Closed(*link);
  to.net = old;
  if (refused) *refused = !open;
  std::vector<Bytes> out;
  TakeFrames(&plain, &out);
  return out;
}

// Makes two engines know each other, by way of the saved state.
void Introduce(Side& a, Side& b) {
  auto add = [](Side& to, const Peer& peer) {
    Cbor::Map m;
    auto old = Cbor::Decode(to.state);
    for (const char* k : {"v", "id", "agree", "sign", "tls-key", "tls-cert", "items", "waiting", "accepted", "sent", "last"}) m.emplace(k, *old->Find(k));
    m.emplace("peers", Cbor(Cbor::Array{peer.ToCbor()}));
    to.state = Cbor(std::move(m)).Encode();
    to.Restart();
  };
  Problem p;
  const Peer pa = ParseOfferCode(a.engine->MakeOffer({"x:1"}), g_now, &p)->peer;
  const Peer pb = ParseOfferCode(b.engine->MakeOffer({"x:1"}), g_now, &p)->peer;
  add(a, pb);
  add(b, pa);
}

Bytes Pattern(size_t n) {
  Bytes out(n);
  for (size_t i = 0; i < n; ++i) out[i] = static_cast<uint8_t>(i * 31 + i / 997);
  return out;
}

void PairingTests() {
  Net net;
  Side pc(&net, "Computer");
  CHECK_THAT(pc.engine->usable());
  Phone phone;
  // With no code showing, a stranger doesn't get past the handshake.
  bool refused = false;
  Knock(pc, phone.identity, {}, &refused);
  CHECK_THAT(refused);

  Problem p;
  auto offer = ParseOfferCode(pc.engine->MakeOffer({"192.0.2.1:5"}), g_now, &p);
  CHECK_THAT(offer && offer->reach.size() == 1 && offer->peer.name == "Computer");
  // The wrong secret, and a certificate other than the one named inside.
  auto back = Knock(pc, phone.identity, {Wire(Wire::Type::kPair, PairAnswer(phone.peer(), Bytes(32, 1))).Encode()}, &refused);
  CHECK_THAT(refused && back.empty() && !pc.engine->asking());
  back = Knock(pc, TlsIdentity::Generate(g_now), {Wire(Wire::Type::kPair, PairAnswer(phone.peer(), offer->secret)).Encode()}, &refused);
  CHECK_THAT(refused && back.empty() && !pc.engine->asking());
  // Anything but an answer.
  back = Knock(pc, phone.identity, {Wire(Wire::Type::kHello, phone.keys.id).Encode()}, &refused);
  CHECK_THAT(refused && back.empty());

  const Bytes answer = Wire(Wire::Type::kPair, PairAnswer(phone.peer(), offer->secret)).Encode();
  back = Knock(pc, phone.identity, {answer});
  CHECK_THAT(back.size() == 1 && Wire::Decode(back[0], &p)->type == Wire::Type::kPaired);
  CHECK_THAT(pc.engine->asking() && pc.engine->asking()->name == "Phone");
  CHECK_THAT(pc.engine->check_code() == CheckCode(phone.peer(), offer->peer, offer->secret));
  // Nothing is stored before the person agrees, and the code is used up.
  CHECK_THAT(pc.engine->peers().empty() && !pc.engine->offering());
  Knock(pc, phone.identity, {answer}, &refused);
  CHECK_THAT(refused);
  CHECK_THAT(pc.engine->ConfirmPairing() && pc.engine->peers().size() == 1 && !pc.engine->asking());
  pc.Restart();
  CHECK_THAT(pc.engine->usable() && pc.engine->peers().size() == 1);

  // Pairing the same phone again, now that its certificate is known.
  offer = ParseOfferCode(pc.engine->MakeOffer({"192.0.2.1:5"}), g_now, &p);
  back = Knock(pc, phone.identity, {Wire(Wire::Type::kPair, PairAnswer(phone.peer(), offer->secret)).Encode()});
  CHECK_THAT(back.size() == 1 && Wire::Decode(back[0], &p)->type == Wire::Type::kPaired);
  CHECK_THAT(pc.engine->ConfirmPairing() && pc.engine->peers().size() == 1);

  // Saying no, letting it lie, and a code that ran out.
  offer = ParseOfferCode(pc.engine->MakeOffer({}), g_now, &p);
  Phone other;
  Knock(pc, other.identity, {Wire(Wire::Type::kPair, PairAnswer(other.peer(), offer->secret)).Encode()});
  CHECK_THAT(pc.engine->asking());
  g_now += kConfirmLifeSeconds + 1;
  pc.engine->Tick();
  CHECK_THAT(!pc.engine->asking() && !pc.engine->ConfirmPairing() && pc.engine->peers().size() == 1);
  offer = ParseOfferCode(pc.engine->MakeOffer({}), g_now, &p);
  g_now += kPairingLifeSeconds + 1;
  Knock(pc, other.identity, {Wire(Wire::Type::kPair, PairAnswer(other.peer(), offer->secret)).Encode()}, &refused);
  CHECK_THAT(refused && !pc.engine->asking());
  pc.engine->Tick();
  CHECK_THAT(!pc.engine->offering());
}

void ItemTests() {
  Net net;
  Side a(&net, "A"), b(&net, "B");
  Introduce(a, b);
  net.at = {{"a", &a}, {"b", &b}};
  const Bytes to_b = a.engine->peers()[0].id, to_a = b.engine->peers()[0].id;

  // Sent before the two have met, delivered when they do.
  CHECK_THAT(a.engine->SendText(to_b, "link", "https://example.com/"));
  const Bytes big = Pattern(2'500'000);
  CHECK_THAT(a.engine->SendFile(to_b, big, "big.bin", "application/octet-stream", false));
  CHECK_THAT(a.engine->SendFile(to_b, {}, "empty.txt", "text/plain", false));
  CHECK_THAT(b.engine->SendText(to_a, "text", "h\xc3\xa9llo"));
  CHECK_THAT(!a.engine->SendText(to_b, "delete", "x") && !a.engine->SendText(Bytes(16, 1), "text", "x"));
  CHECK_THAT(a.sealed.size() == 1 + 4 + 2 && a.engine->WantsToFind());
  a.Restart();
  a.engine->Saw({At("b")});
  net.Run();
  CHECK_THAT(a.engine->IsOnline(to_b) && b.engine->IsOnline(to_a) && !a.engine->WantsToFind());
  CHECK_THAT(b.arrived.size() == 3 && b.arrived[0].text == "https://example.com/" && b.arrived[1].file == "/kept/big.bin");
  CHECK_THAT(b.files["big.bin"] == big && b.files.count("empty.txt") && b.files["empty.txt"].empty());
  CHECK_THAT(a.arrived.size() == 1 && a.arrived[0].text == "h\xc3\xa9llo");
  CHECK_THAT(a.sealed.empty() && b.sealed.empty());
  CHECK_THAT(std::all_of(a.engine->items().begin(), a.engine->items().end(), [](const Item& i) { return !i.mine || i.delivered; }));
  CHECK_THAT(a.engine->items().size() == 4 && b.engine->items().size() == 4);

  // While connected it goes at once.
  b.engine->SendText(to_a, "tab", "https://example.org/");
  net.Run();
  CHECK_THAT(a.arrived.size() == 2 && a.arrived[1].kind == "tab");

  // Cut off at every possible point of a file; it always arrives exactly once.
  for (int cut = 1; cut < 24; ++cut) {
    net.Cut();
    CHECK_THAT(!a.engine->IsOnline(to_b));
    a.arrived.clear();
    b.arrived.clear();
    const std::string name = "cut" + std::to_string(cut);
    a.engine->SendFile(to_b, big, name, "x/y", true);
    a.engine->SendText(to_b, "text", name);
    b.engine->SendText(to_a, "text", name);
    net.writes_left = cut;
    g_now += 1000;
    a.engine->Saw({At("b")});
    net.Run();
    net.writes_left = 1 << 30;
    if (cut % 2) b.Restart();
    if (cut % 3 == 0) a.Restart();
    if (cut % 2 || cut % 3 == 0) net.Cut();
    for (int again = 0; again < 3; ++again) {
      g_now += 1000;
      a.engine->Tick();
      a.engine->Saw({At("b")});
      net.Run();
    }
    CHECK_THAT(b.arrived.size() == 2 && b.arrived[0].text == name && b.arrived[1].text == name);
    CHECK_THAT(a.arrived.size() == 1 && b.files[name] == big);
    CHECK_THAT(a.sealed.empty() && b.sealed.empty());
  }

  // Both call each other at once: one connection stays, the same on both sides.
  net.Cut();
  g_now += 1000;
  a.engine->Saw({At("b")});
  b.engine->Saw({At("a")});
  net.Run();
  CHECK_THAT(a.engine->IsOnline(to_b) && b.engine->IsOnline(to_a) && net.joined.size() == 2);
  a.arrived.clear();
  b.engine->SendText(to_a, "text", "after two");
  net.Run();
  CHECK_THAT(a.arrived.size() == 1);

  // No room on the other side: nothing is confirmed, and it comes later.
  b.arrived.clear();
  b.disk_full = true;
  a.engine->SendText(to_b, "text", "full");
  net.Run();
  CHECK_THAT(b.arrived.empty() && !a.sealed.empty());
  b.disk_full = false;
  g_now += 1000;
  a.engine->Saw({At("b")});
  net.Run();
  CHECK_THAT(b.arrived.size() == 1 && a.sealed.empty());

  // No room on this side: refused, and nothing half-written stays.
  const size_t before = a.engine->items().size();
  a.sealed_room = 2;
  CHECK_THAT(!a.engine->SendFile(to_b, big, "x", "x/y", false));
  a.sealed_room = 1 << 20;
  CHECK_THAT(a.sealed.empty() && a.engine->items().size() == before);
  a.disk_full = true;
  CHECK_THAT(!a.engine->SendText(to_b, "text", "x") && a.engine->items().size() == before);
  a.disk_full = false;
  b.arrived.clear();
  CHECK_THAT(a.engine->SendText(to_b, "text", "room again"));
  net.Run();
  CHECK_THAT(b.arrived.size() == 1 && b.arrived[0].text == "room again");

  // Taken back before it left; one whose sealed file vanished; one too old.
  net.Cut();
  b.arrived.clear();
  a.engine->SendText(to_b, "text", "never mind");
  a.engine->Forget(a.engine->items().back().id, to_b, true);
  CHECK_THAT(a.sealed.empty());
  a.engine->SendText(to_b, "text", "lost");
  a.sealed.clear();
  a.engine->SendText(to_b, "text", "kept");
  g_now += 1000;
  a.engine->Saw({At("b")});
  net.Run();
  CHECK_THAT(b.arrived.size() == 1 && b.arrived[0].text == "kept");
  net.Cut();
  a.engine->SendText(to_b, "text", "old");
  g_now += kItemLifeSeconds + 1;
  a.engine->Tick();
  CHECK_THAT(a.sealed.empty() && a.engine->items().empty());

  // Removed: it is cut off at once and can't come back.
  g_now += 1000;
  a.engine->Saw({At("b")});
  net.Run();
  CHECK_THAT(b.engine->IsOnline(to_a));
  b.arrived.clear();
  b.engine->Remove(to_a);
  net.Run();
  CHECK_THAT(b.engine->peers().empty() && !a.engine->IsOnline(to_b));
  a.engine->SendText(to_b, "text", "still there?");
  g_now += 1000;
  a.engine->Saw({At("b")});
  net.Run();
  CHECK_THAT(b.arrived.empty() && !a.engine->IsOnline(to_b) && net.joined.empty());

  // A stranger on the network is asked less and less often.
  int dials = 0;
  for (int s = 0; s < 3600; s += 5) {
    g_now += 5;
    const int n = a.changes;
    a.engine->Saw({At("nobody")});
    dials += static_cast<int>(net.events.size());
    net.Run();
    (void)n;
  }
  CHECK_THAT(dials > 5 && dials < 25);
}

// An account server as good as it needs to be: keeps messages per device, in
// order, until told they are done with.
struct Post {
  std::map<std::string, std::map<int, Bytes>> boxes;
  int next = 1;
  bool down = false;
  std::string full;  // whose mailbox takes nothing

  // Lets a computer hand over all it has.
  void Collect(Side& from) {
    while (!from.relays.empty()) {
      auto r = from.relays.front();
      from.relays.erase(from.relays.begin());
      const bool stuck = r.device == full;
      if (!down && !stuck) boxes[r.device][next++] = r.envelope;
      from.engine->Relayed(r.file, down ? Engine::Relay::kFailed : stuck ? Engine::Relay::kNotThisOne : Engine::Relay::kSent);
    }
  }
  // Hands a computer what waits for it. Stops after `most` messages.
  void Deliver(Side& to, const std::string& device, int most = 1 << 30) {
    std::vector<int> held;
    int after = 0;
    auto& box = boxes[device];
    while (most-- > 0) {
      const auto it = box.upper_bound(after);
      if (it == box.end()) return;
      after = it->first;
      switch (to.engine->TakeRelayed(it->second)) {
        case Engine::Taken::kMore: held.push_back(after); break;
        case Engine::Taken::kFailed: return;
        case Engine::Taken::kUnknown: ++unknown; [[fallthrough]];
        case Engine::Taken::kDone:
          for (int n : held) box.erase(n);
          held.clear();
          box.erase(after);
      }
    }
  }
  int unknown = 0;
};

void AccountTests() {
  Net net;
  Post post;
  Side a(&net, "A"), b(&net, "B"), c(&net, "C");
  const auto id = [](Side& s) { return *Peer::FromCbor(*Cbor::Decode(s.engine->Card())); };
  const Bytes to_b = id(b).id, to_a = id(a).id;
  const std::vector<AccountDevice> list = [&] {
    std::vector<AccountDevice> out(3);
    out[0].device = "da"; out[0].name = "Desk"; out[0].card = a.engine->Card();
    out[1].device = "db"; out[1].name = "Laptop"; out[1].card = b.engine->Card();
    out[2].device = "dx"; out[2].card = {9, 9};  // nonsense is skipped
    return out;
  }();

  CHECK_THAT(!a.engine->SendText(to_b, "text", "too early"));
  a.engine->SetAccount(list);
  CHECK_THAT(a.engine->account().size() == 1 && a.engine->account()[0].name == "Laptop" && a.engine->peers().empty());
  CHECK_THAT(a.engine->IsAccount(to_b) && !a.engine->WantsToFind());
  CHECK_THAT(a.engine->SendText(to_b, "link", "https://example.com/1"));
  CHECK_THAT(a.relays.size() == 1 && a.relays[0].device == "db" && !a.engine->items()[0].delivered);
  const std::string sealed(a.relays[0].envelope.begin(), a.relays[0].envelope.end());
  CHECK_THAT(sealed.find("example") == std::string::npos);
  post.Collect(a);
  CHECK_THAT(a.engine->items()[0].delivered && a.sealed.empty());

  // B hasn't seen the list, so it can't tell who this is.
  CHECK_THAT(b.engine->TakeRelayed(post.boxes["db"].begin()->second) == Engine::Taken::kUnknown);
  b.engine->SetAccount(list);
  post.Deliver(b, "db");
  CHECK_THAT(b.arrived.size() == 1 && b.arrived[0].text == "https://example.com/1" && b.arrived[0].peer == to_a);
  CHECK_THAT(post.boxes["db"].empty());

  // A file in pieces, and an item right behind it. The first try stops half
  // way and the browser is closed; it all comes again from the server.
  b.arrived.clear();
  const Bytes big = Pattern(3 * kChunkSize + 5);
  CHECK_THAT(a.engine->SendFile(to_b, big, "big.bin", "application/octet-stream", false));
  CHECK_THAT(a.engine->SendText(to_b, "text", "after"));
  post.Collect(a);
  CHECK_THAT(post.boxes["db"].size() == 6 && a.sealed.empty());
  const auto all = post.boxes["db"];
  post.Deliver(b, "db", 3);
  CHECK_THAT(b.arrived.empty() && post.boxes["db"].size() == 6);
  b.Restart();
  CHECK_THAT(b.engine->IsAccount(to_a));
  // The disk is full the second time.
  b.disk_full = true;
  post.Deliver(b, "db");
  CHECK_THAT(b.arrived.empty() && post.boxes["db"].size() == 6);
  b.disk_full = false;
  post.Deliver(b, "db");
  CHECK_THAT(b.arrived.size() == 2 && b.files["big.bin"] == big && b.arrived[1].text == "after" && post.boxes["db"].empty());

  // The server passes old messages off as new: nothing happens twice.
  post.boxes["db"] = all;
  post.Deliver(b, "db");
  b.Restart();
  b.engine->SetAccount(list);
  post.boxes["db"] = all;
  post.Deliver(b, "db");
  CHECK_THAT(b.arrived.size() == 2 && post.boxes["db"].empty());

  // It changes a byte, or sends one meant for someone else.
  a.engine->SendText(to_b, "text", "exact");
  Bytes bad = a.relays[0].envelope;
  for (size_t i = 0; i < bad.size(); i += 7) {
    Bytes one = bad;
    one[i] ^= 1;
    b.engine->TakeRelayed(one);
  }
  CHECK_THAT(a.engine->TakeRelayed(bad) == Engine::Taken::kDone);
  CHECK_THAT(b.arrived.size() == 2);
  post.Collect(a);
  post.Deliver(b, "db");
  CHECK_THAT(b.arrived.size() == 3 && b.arrived[2].text == "exact");

  // The server is away: it waits, over a restart too, and goes out in order.
  post.down = true;
  a.engine->SendText(to_b, "text", "one");
  a.engine->SendText(to_b, "text", "two");
  post.Collect(a);
  CHECK_THAT(!a.engine->account_ready() && a.relays.empty() && a.sealed.size() == 2);
  a.Restart();
  a.engine->SendText(to_b, "text", "three");
  CHECK_THAT(a.relays.empty());
  post.down = false;
  a.engine->SetAccount(list);
  a.engine->SetAccount(list);
  CHECK_THAT(a.relays.size() == 1);
  post.Collect(a);
  post.Deliver(b, "db");
  CHECK_THAT(b.arrived.size() == 6 && b.arrived[3].text == "one" && b.arrived[5].text == "three");

  // One that is taken back while it is being handed over.
  a.engine->SendText(to_b, "text", "never mind");
  a.engine->Forget(a.engine->items().back().id, to_b, true);
  a.engine->SendText(to_b, "text", "this one");
  post.Collect(a);
  CHECK_THAT(a.engine->items().back().delivered && a.sealed.empty());
  post.boxes.clear();

  // Someone who isn't on the account, even with everybody's cards.
  c.engine->SetAccount(list);
  c.engine->SendText(to_b, "text", "hello");
  post.Collect(c);
  post.unknown = 0;
  b.arrived.clear();
  post.Deliver(b, "db");
  CHECK_THAT(b.arrived.empty() && post.unknown == 1);

  // B signs out: what waited for it goes, and nothing more is sent to it.
  post.down = true;
  a.engine->SendText(to_b, "text", "too late");
  post.Collect(a);
  a.engine->SetAccount({list[0]});
  CHECK_THAT(a.engine->account().empty() && a.sealed.empty() && !a.engine->SendText(to_b, "text", "gone"));
  a.engine->SetAccount({});
  // A name that could not be read back later doesn't spoil the saved state.
  std::vector<AccountDevice> odd = {list[1]};
  odd[0].name = std::string(500, 'x');
  a.engine->SetAccount(odd);
  CHECK_THAT(a.engine->account().size() == 1 && a.engine->account()[0].name == "B");
  a.Restart();
  CHECK_THAT(a.engine->usable() && a.engine->account().size() == 1);

  // A device of the account poses as B: B's id, its own keys, a later entry.
  Peer posing = *Peer::FromCbor(*Cbor::Decode(c.engine->Card()));
  posing.id = to_b;
  std::vector<AccountDevice> pair = {list[1], list[1]};
  pair[1].device = "dc"; pair[1].card = posing.ToCbor().Encode();
  a.engine->SetAccount(pair);
  CHECK_THAT(a.engine->account().size() == 1 && a.engine->account()[0].sign == id(b).sign);
  post = Post();
  a.engine->SendText(to_b, "text", "for the real one");
  post.Collect(a);
  CHECK_THAT(post.boxes["db"].size() == 1 && post.boxes["dc"].empty());
  // Neither was known before: neither is trusted.
  Side n(&net, "N");
  n.engine->SetAccount(pair);
  CHECK_THAT(n.engine->account().empty());

  // One computer's full mailbox doesn't hold up another; what was held back
  // goes out later.
  Side f(&net, "F"), g(&net, "G"), h(&net, "H");
  std::vector<AccountDevice> three(3);
  three[0].device = "dg-old"; three[0].card = g.engine->Card();
  three[1].device = "dh"; three[1].card = h.engine->Card();
  // G signed in again without having signed out: the later entry counts.
  three[2].device = "dg"; three[2].card = g.engine->Card();
  post = Post();
  post.full = "dg";
  f.engine->SetAccount(three);
  CHECK_THAT(f.engine->account().size() == 2);
  f.engine->SendText(id(g).id, "text", "for g");
  f.engine->SendText(id(h).id, "text", "for h");
  post.Collect(f);
  CHECK_THAT(post.boxes["dh"].size() == 1 && !f.engine->items()[0].delivered && f.engine->items()[1].delivered);
  post.full.clear();
  f.engine->SetAccount(three);
  post.Collect(f);
  CHECK_THAT(post.boxes["dg"].size() == 1 && post.boxes["dg-old"].empty() && f.engine->items()[0].delivered);

  // A paired device stays paired, and one paired later leaves the list.
  Side d(&net, "D"), e(&net, "E");
  Introduce(d, e);
  std::vector<AccountDevice> both(1);
  both[0].device = "de";
  both[0].card = e.engine->Card();
  d.engine->SetAccount(both);
  CHECK_THAT(d.engine->account().empty() && d.engine->peers().size() == 1);

  // One of two linked computers forgets the link, and sends through the
  // account instead. The other still has the link, so the sender isn't on its
  // account list, but it takes what comes: text, and a file in pieces.
  Side s(&net, "S"), t(&net, "T"), u(&net, "U");
  Introduce(s, t);
  const Bytes to_s = id(s).id, to_t = id(t).id;
  s.engine->Remove(to_t);
  std::vector<AccountDevice> linked(2);
  linked[0].device = "ds"; linked[0].card = s.engine->Card();
  linked[1].device = "dt"; linked[1].card = t.engine->Card();
  s.engine->SetAccount(linked);
  t.engine->SetAccount(linked);
  CHECK_THAT(s.engine->IsAccount(to_t) && s.engine->peers().empty());
  CHECK_THAT(!t.engine->IsAccount(to_s) && t.engine->peers().size() == 1);
  post = Post();
  CHECK_THAT(s.engine->SendText(to_t, "text", "link gone"));
  CHECK_THAT(s.engine->SendFile(to_t, big, "linked.bin", "application/octet-stream", false));
  post.Collect(s);
  const auto sent = post.boxes["dt"];
  CHECK_THAT(sent.size() == 6);
  post.Deliver(t, "dt");
  CHECK_THAT(post.unknown == 0 && post.boxes["dt"].empty());
  CHECK_THAT(t.arrived.size() == 2 && t.arrived[0].text == "link gone" && t.arrived[0].peer == to_s && t.files["linked.bin"] == big);

  // Nothing of it arrives twice, also after a restart, and new items do.
  t.Restart();
  post.boxes["dt"] = sent;
  post.Deliver(t, "dt");
  CHECK_THAT(t.arrived.size() == 2);
  CHECK_THAT(s.engine->SendText(to_t, "text", "and again"));
  post.Collect(s);
  post.Deliver(t, "dt");
  CHECK_THAT(t.arrived.size() == 3 && t.arrived[2].text == "and again");

  // A computer that is neither linked nor on the account stays a stranger, and
  // so does the first one once the link is gone here too.
  u.engine->SetAccount({linked[1]});
  CHECK_THAT(u.engine->SendText(to_t, "text", "stranger"));
  CHECK_THAT(t.engine->TakeRelayed(u.relays[0].envelope) == Engine::Taken::kUnknown);
  t.engine->Remove(to_s);
  CHECK_THAT(s.engine->SendText(to_t, "text", "not linked"));
  CHECK_THAT(t.engine->TakeRelayed(s.relays[0].envelope) == Engine::Taken::kUnknown);
  CHECK_THAT(t.arrived.size() == 3);
}

void OtherTests() {
  // State that can't be read is left alone.
  Net net;
  Side a(&net, "A");
  a.state = {1, 2, 3};
  a.Restart();
  CHECK_THAT(!a.engine->usable() && a.state.size() == 3 && !a.engine->Accepted() && a.engine->MakeOffer({}).empty());
  CHECK_THAT(!a.engine->SendText(Bytes(16, 1), "text", "x") && a.state.size() == 3);

  // The DNS question, and an answer the way Apple's responder writes them.
  CHECK_THAT(FinderQuestion().size() == 12 + 23 + 4);
  Bytes r = {0, 0, 0x84, 0, 0, 0, 0, 1, 0, 0, 0, 2};
  auto put = [&](std::initializer_list<int> v) { for (int x : v) r.push_back(static_cast<uint8_t>(x)); };
  auto text = [&](const std::string& s) { put({static_cast<int>(s.size())}); r.insert(r.end(), s.begin(), s.end()); };
  text("_SlickFlow"); text("_tcp"); text("local"); put({0});              // at 12
  put({0, 12, 0, 1, 0, 0, 0, 10, 0, 11}); text("ab12cd34"); put({0xc0, 12});  // at 45
  put({0xc0, 45, 0, 33, 0x80, 1, 0, 0, 0, 10, 0, 14, 0, 0, 0, 0, 0x12, 0x34}); text("phone"); put({0xc0, 28});
  const int host = static_cast<int>(r.size()) - 8;
  put({0xc0, host, 0, 1, 0x80, 1, 0, 0, 0, 10, 0, 4, 192, 168, 1, 20});
  auto found = ReadFinderAnswer(r);
  CHECK_THAT(found.size() == 1 && found[0].name == "ab12cd34" && found[0].address == "192.168.1.20" && found[0].port == 0x1234);

  // Random damage to answers, frames and handshakes never crashes.
  std::mt19937 rng(7);
  for (int i = 0; i < 20000; ++i) {
    Bytes bad = r;
    for (int n = rng() % 4 + 1; n--;) bad[rng() % bad.size()] = static_cast<uint8_t>(rng());
    if (rng() % 3 == 0) bad.resize(rng() % bad.size());
    ReadFinderAnswer(bad);
  }
  Side b(&net, "B");
  b.engine->MakeOffer({});
  Phone phone;
  Problem p;
  for (int i = 0; i < 300; ++i) {
    Bytes bad = Wire(static_cast<Wire::Type>(rng() % 5), Bytes(rng() % 40, 3)).Encode();
    bad[rng() % bad.size()] = static_cast<uint8_t>(rng());
    Wire::Decode(bad, &p);
    if (i < 40) Knock(b, phone.identity, {bad});
    auto link = b.engine->Accepted();
    if (link) {
      Bytes noise(rng() % 300 + 1);
      for (uint8_t& x : noise) x = static_cast<uint8_t>(rng());
      b.engine->Received(*link, noise);
      b.engine->Closed(*link);
    }
  }
  CHECK_THAT(!b.engine->asking());
  // Strangers can't pile up, and silent ones are let go.
  int open = 0;
  while (open < 100 && b.engine->Accepted()) ++open;
  CHECK_THAT(open == 16);
  g_now += 60;
  b.engine->Tick();
  CHECK_THAT(b.engine->Accepted().has_value());
}

}  // namespace

int main() {
  PairingTests();
  ItemTests();
  AccountTests();
  OtherTests();
  printf("%d engine checks, %d failed\n", g_run, g_failed);
  return g_failed == 0 ? 0 : 1;
}
