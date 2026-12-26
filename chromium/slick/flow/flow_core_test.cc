// Copyright 2026 Redline Development
// Use of this source code is governed by the GPL-3.0 license that can be
// found in the LICENSE file.

// Standalone test for the Flow core. Run with run-flow-tests.sh. The first
// argument is the path of "Flow test vector.json", the sample shared with the
// iPhone app.

#include <stdio.h>

#include <fstream>
#include <iterator>
#include <sstream>

#include "chrome/browser/slick/flow/flow_core.h"

using namespace slick::flow;

static int g_run = 0;
static int g_failed = 0;

#define CHECK_THAT(what)                                  \
  do {                                                    \
    ++g_run;                                              \
    if (!(what)) {                                        \
      ++g_failed;                                         \
      printf("FAILED line %d: %s\n", __LINE__, #what);    \
    }                                                     \
  } while (0)

static Bytes Hex(const std::string& hex) {
  Bytes out;
  for (size_t i = 0; i + 1 < hex.size(); i += 2) {
    out.push_back(static_cast<uint8_t>(std::stoi(hex.substr(i, 2), nullptr, 16)));
  }
  return out;
}

// Pulls "key" : "value" out of the sample file. `after` narrows the search to
// the text following a section name.
static std::string Field(const std::string& json,
                         const std::string& key,
                         const std::string& after = "") {
  size_t from = after.empty() ? 0 : json.find("\"" + after + "\"");
  size_t at = json.find("\"" + key + "\"", from);
  at = json.find(':', at);
  size_t start = json.find('"', at) + 1;
  return json.substr(start, json.find('"', start) - start);
}

static Bytes Filled(size_t n, uint8_t v) {
  return Bytes(n, v);
}

int main(int argc, char** argv) {
  if (argc < 2) {
    printf("usage: flow_core_test <Flow test vector.json>\n");
    return 2;
  }
  std::ifstream file(argv[1]);
  std::stringstream buffer;
  buffer << file.rdbuf();
  const std::string json = buffer.str();
  CHECK_THAT(!json.empty());

  // ---- The shared sample: the phone sealed it, the computer opens it. ----
  Keys computer;
  computer.id = Hex(Field(json, "id", "computer"));
  computer.agree_private = Hex(Field(json, "x25519_private", "computer"));
  computer.sign_seed = Hex(Field(json, "ed25519_private_seed", "computer"));
  Keys phone;
  phone.id = Hex(Field(json, "id", "phone"));
  phone.agree_private = Hex(Field(json, "x25519_private", "phone"));
  phone.sign_seed = Hex(Field(json, "ed25519_private_seed", "phone"));
  const Bytes tls = Hex(Field(json, "tls_fingerprint_both"));
  const Bytes secret = Hex(Field(json, "pairing_secret"));

  CHECK_THAT(computer.AgreePublic() == Hex(Field(json, "x25519_public", "computer")));
  CHECK_THAT(computer.SignPublic() == Hex(Field(json, "ed25519_public", "computer")));
  CHECK_THAT(phone.AgreePublic() == Hex(Field(json, "x25519_public", "phone")));
  CHECK_THAT(phone.SignPublic() == Hex(Field(json, "ed25519_public", "phone")));

  const Peer computer_peer = computer.ToPeer("Computer", tls);
  const Peer phone_peer = phone.ToPeer("Phone", tls);
  CHECK_THAT(CheckCode(computer_peer, phone_peer, secret) == Field(json, "check_code"));
  CHECK_THAT(CheckCode(phone_peer, computer_peer, secret) == Field(json, "check_code"));

  const Bytes envelope = Hex(Field(json, "envelope"));
  std::map<Bytes, uint64_t> last;
  Opened opened = Open(envelope, computer, {phone_peer}, &last);
  CHECK_THAT(opened.problem == Problem::kNone);
  CHECK_THAT(opened.from.id == phone.id);
  CHECK_THAT(opened.message.kind == "link");
  CHECK_THAT(opened.message.counter == 42);
  CHECK_THAT(opened.message.time == 1798000000);
  CHECK_THAT(opened.message.id == Hex("77777777777777777777777777777777"));
  CHECK_THAT(std::string(opened.message.body.begin(), opened.message.body.end()) ==
             "https://example.com/flow");
  CHECK_THAT(opened.message.ToCbor().Encode() == Hex(Field(json, "message_cbor")));
  CHECK_THAT(last[phone.id] == 42);
  CHECK_THAT(WrapFrame(envelope) == Hex(Field(json, "frame")));

  // The same envelope a second time is a replay.
  CHECK_THAT(Open(envelope, computer, {phone_peer}, &last).problem == Problem::kReplayed);

  // Sealing the same message with the same nonce gives the same ciphertext
  // as the iPhone app produced. The signatures differ because Apple's
  // Ed25519 adds randomness to each one; both verify.
  {
    const std::optional<Cbor> outer = Cbor::Decode(envelope);
    CHECK_THAT(outer.has_value());
    const Bytes nonce = *outer->Find("nonce")->AsBytes();
    const Bytes again = Seal(opened.message, phone, computer_peer, nonce);
    const std::optional<Cbor> ours = Cbor::Decode(again);
    CHECK_THAT(ours.has_value());
    CHECK_THAT(*ours->Find("ct")->AsBytes() == *outer->Find("ct")->AsBytes());
    std::map<Bytes, uint64_t> fresh;
    CHECK_THAT(Open(again, computer, {phone_peer}, &fresh).problem == Problem::kNone);
  }

  // ---- Round trip, computer to phone. ----
  Message note;
  note.id = Filled(16, 0x33);
  note.counter = 7;
  note.time = 1798000100;
  note.kind = "text";
  note.body = {'h', 'i'};
  const Bytes sealed = Seal(note, computer, phone_peer);
  CHECK_THAT(!sealed.empty());
  CHECK_THAT(Seal(note, computer, phone_peer) != sealed);  // fresh nonce
  std::map<Bytes, uint64_t> phone_last;
  Opened back = Open(sealed, phone, {computer_peer}, &phone_last);
  CHECK_THAT(back.problem == Problem::kNone);
  CHECK_THAT(back.message.body == note.body && back.message.counter == 7);

  // ---- Refusals, in the order the design gives. ----
  {
    std::map<Bytes, uint64_t> none;
    CHECK_THAT(Open({0x01, 0x02}, phone, {computer_peer}, &none).problem == Problem::kMalformed);
    // Not addressed to this device.
    CHECK_THAT(Open(sealed, computer, {computer_peer}, &none).problem == Problem::kNotForMe);
    // Sender is not paired (or was removed).
    CHECK_THAT(Open(sealed, phone, {}, &none).problem == Problem::kUnknownSender);
    // A flipped bit in the ciphertext breaks the signature first.
    Bytes bent = sealed;
    bent[20] ^= 1;
    Problem p = Open(bent, phone, {computer_peer}, &none).problem;
    CHECK_THAT(p == Problem::kBadSignature || p == Problem::kMalformed);
    // Signed by someone else's key.
    Peer imposter = computer_peer;
    imposter.sign = phone.SignPublic();
    CHECK_THAT(Open(sealed, phone, {imposter}, &none).problem == Problem::kBadSignature);
    // Right signature, wrong agreement key: decryption fails.
    Peer wrong_key = computer_peer;
    wrong_key.agree = phone.AgreePublic();
    CHECK_THAT(Open(sealed, phone, {wrong_key}, &none).problem == Problem::kTampered);
    CHECK_THAT(none.empty());  // nothing accepted, so no counter moved
    // Lower counter after a higher one.
    std::map<Bytes, uint64_t> seen = {{computer.id, 7}};
    CHECK_THAT(Open(sealed, phone, {computer_peer}, &seen).problem == Problem::kReplayed);
    seen[computer.id] = 6;
    CHECK_THAT(Open(sealed, phone, {computer_peer}, &seen).problem == Problem::kNone);
  }

  // ---- CBOR rules. ----
  CHECK_THAT(Cbor(uint64_t{23}).Encode() == Hex("17"));
  CHECK_THAT(Cbor(uint64_t{24}).Encode() == Hex("1818"));
  CHECK_THAT(Cbor(uint64_t{65536}).Encode() == Hex("1a00010000"));
  CHECK_THAT(Cbor(uint64_t{0x100000000ULL}).Encode() == Hex("1b0000000100000000"));
  CHECK_THAT(!Cbor::Decode(Hex("1817")).has_value());        // not shortest
  CHECK_THAT(!Cbor::Decode(Hex("190017")).has_value());      // not shortest
  CHECK_THAT(!Cbor::Decode(Hex("20")).has_value());          // negative
  CHECK_THAT(!Cbor::Decode(Hex("f93c00")).has_value());      // float
  CHECK_THAT(!Cbor::Decode(Hex("c001")).has_value());        // tag
  CHECK_THAT(!Cbor::Decode(Hex("5f4101ff")).has_value());    // indefinite
  CHECK_THAT(!Cbor::Decode(Hex("0101")).has_value());        // bytes left over
  CHECK_THAT(!Cbor::Decode(Hex("a2616101616102")).has_value());  // repeated key
  CHECK_THAT(!Cbor::Decode(Hex("a10102")).has_value());      // key is not text
  CHECK_THAT(!Cbor::Decode(Hex("62c328")).has_value());      // bad UTF-8
  CHECK_THAT(!Cbor::Decode(Hex("4201")).has_value());        // cut short
  CHECK_THAT(Cbor::Decode(Hex("818181818101")).has_value());       // depth 6
  CHECK_THAT(!Cbor::Decode(Hex("81818181818101")).has_value());    // depth 7
  CHECK_THAT(!Cbor::Decode(Hex("9b00ffffffffffffff")).has_value());  // huge count
  {
    // Keys come out shortest first, then byte order.
    Cbor::Map map;
    map.emplace("bb", Cbor(uint64_t{1}));
    map.emplace("a", Cbor(uint64_t{2}));
    map.emplace("c", Cbor(uint64_t{3}));
    CHECK_THAT(Cbor(map).Encode() == Hex("a361610261630362626201"));
    // Unsorted input is still read (the iPhone app accepts it too).
    CHECK_THAT(Cbor::Decode(Hex("a2626262016161" "02")).has_value());
  }

  // ---- Frames. ----
  {
    Bytes stream = WrapFrame({1, 2, 3});
    const Bytes second = WrapFrame({9});
    stream.insert(stream.end(), second.begin(), second.end());
    stream.push_back(0);  // start of a third frame
    std::vector<Bytes> frames;
    CHECK_THAT(TakeFrames(&stream, &frames));
    CHECK_THAT(frames.size() == 2 && frames[0] == Bytes({1, 2, 3}) && frames[1] == Bytes({9}));
    CHECK_THAT(stream.size() == 1);
    Bytes huge = {0x00, 0x20, 0x00, 0x01};
    CHECK_THAT(!TakeFrames(&huge, &frames));
    CHECK_THAT(WrapFrame(Bytes(kMaxFrame + 1)).empty());
    CHECK_THAT(WrapFrame(Bytes(kMaxFrame)).size() == kMaxFrame + 4);
  }

  // ---- Pairing. ----
  {
    Offer offer;
    offer.peer = computer_peer;
    offer.secret = secret;
    offer.reach = {"192.0.2.10:49152", "[2001:db8::1]:49152"};
    offer.expires = 1798000120;
    const std::string code = OfferCode(offer);
    CHECK_THAT(code.rfind("slickflow1:", 0) == 0);
    CHECK_THAT(code.find_first_of("+/=") == std::string::npos);
    Problem problem = Problem::kNone;
    std::optional<Offer> parsed = ParseOfferCode(code, 1798000000, &problem);
    CHECK_THAT(parsed.has_value() && problem == Problem::kNone);
    CHECK_THAT(parsed && parsed->peer.id == computer.id && parsed->peer.name == "Computer" &&
               parsed->secret == secret && parsed->reach == offer.reach &&
               parsed->expires == offer.expires);
    CHECK_THAT(!ParseOfferCode(code, 1798000121, &problem) && problem == Problem::kExpired);
    CHECK_THAT(!ParseOfferCode(code, 1798000120 - 181, &problem) && problem == Problem::kExpired);
    CHECK_THAT(ParseOfferCode(code, 1798000120 - 180, &problem).has_value());
    CHECK_THAT(!ParseOfferCode("slickflow2:" + code.substr(11), 1798000000, &problem) &&
               problem == Problem::kMalformed);
    CHECK_THAT(!ParseOfferCode(code + "!", 1798000000, &problem));

    const Bytes answer = PairAnswer(phone_peer, secret);
    std::optional<Peer> who = ReadPairAnswer(answer, secret, &problem);
    CHECK_THAT(who && who->id == phone.id && who->agree == phone.AgreePublic() &&
               who->sign == phone.SignPublic() && who->name == "Phone");
    CHECK_THAT(!ReadPairAnswer(answer, Filled(32, 0x08), &problem) && problem == Problem::kTampered);
    Bytes bent = answer;
    bent.back() ^= 1;
    CHECK_THAT(!ReadPairAnswer(bent, secret, &problem));

    // A name longer than 64 characters is refused.
    Peer long_name = phone_peer;
    long_name.name = std::string(65, 'x');
    CHECK_THAT(!Peer::FromCbor(long_name.ToCbor()).has_value());
    long_name.name = std::string(64, 'x');
    CHECK_THAT(Peer::FromCbor(long_name.ToCbor()).has_value());
  }

  // ---- Fresh keys. ----
  {
    const Keys a = Keys::Generate();
    const Keys b = Keys::Generate();
    CHECK_THAT(a.id.size() == 16 && a.id != b.id && a.AgreePublic() != b.AgreePublic());
    Message m;
    m.id = Filled(16, 1);
    m.counter = 1;
    m.kind = "file";
    m.name = "a.txt";
    m.size = 3;
    m.mime = "text/plain";
    m.chunks = 1;
    m.sha256 = Filled(32, 2);
    std::map<Bytes, uint64_t> seen;
    Opened o = Open(Seal(m, a, b.ToPeer("B", Filled(32, 5))), b, {a.ToPeer("A", Filled(32, 5))}, &seen);
    CHECK_THAT(o.problem == Problem::kNone && o.message.name == "a.txt" && o.message.size == 3 &&
               o.message.chunks == 1 && o.message.sha256 == Filled(32, 2) && !o.message.index);
  }

  // ---- Optional: write a sample made on desktop for the iPhone app. ----
  if (argc > 2) {
    auto hex = [](const Bytes& b) {
      static const char kDigits[] = "0123456789abcdef";
      std::string out;
      for (uint8_t c : b) {
        out += kDigits[c >> 4];
        out += kDigits[c & 15];
      }
      return out;
    };
    Message link;
    link.id = Filled(16, 0x88);
    link.counter = 5;
    link.time = 1798000200;
    link.kind = "link";
    const std::string url = "https://example.com/from-desktop";
    link.body.assign(url.begin(), url.end());
    const Bytes desktop_envelope = Seal(link, computer, phone_peer, Filled(32, 0x0a));
    Offer offer;
    offer.peer = computer_peer;
    offer.secret = secret;
    offer.reach = {"192.0.2.10:49152"};
    offer.expires = 1798000120;
    const Bytes answer = PairAnswer(computer_peer, secret, Filled(32, 0x0b));
    std::ofstream out(argv[2]);
    out << "{\n"
        << "  \"about\" : \"Slick Flow version 1 sample made by the desktop code. All values are hex unless they say text. Keys, ids, pairing secret and TLS fingerprint are the ones in 'Flow test vector.json'; device names are 'Computer' and 'Phone'. The phone must be able to open 'envelope' (sent by the computer to the phone) and get 'message', read 'offer_code' at time 'offer_now', and read 'pair_answer' with the pairing secret and get the computer's device.\",\n"
        << "  \"envelope\" : \"" << hex(desktop_envelope) << "\",\n"
        << "  \"frame\" : \"" << hex(WrapFrame(desktop_envelope)) << "\",\n"
        << "  \"message\" : { \"body_utf8\" : \"" << url << "\", \"ctr\" : 5, \"id\" : \"" << hex(link.id)
        << "\", \"kind\" : \"link\", \"ts\" : 1798000200 },\n"
        << "  \"message_cbor\" : \"" << hex(link.ToCbor().Encode()) << "\",\n"
        << "  \"offer_code_text\" : \"" << OfferCode(offer) << "\",\n"
        << "  \"offer_now\" : 1798000000,\n"
        << "  \"offer_expires\" : 1798000120,\n"
        << "  \"offer_reach_text\" : \"192.0.2.10:49152\",\n"
        << "  \"pair_answer\" : \"" << hex(answer) << "\",\n"
        << "  \"check_code\" : \"" << CheckCode(computer_peer, phone_peer, secret) << "\"\n"
        << "}\n";
    printf("wrote %s\n", argv[2]);
  }

  printf("%d checks, %d failed\n", g_run, g_failed);
  return g_failed == 0 ? 0 : 1;
}
