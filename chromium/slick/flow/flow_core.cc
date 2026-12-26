// Copyright 2026 Redline Development
// Use of this source code is governed by the GPL-3.0 license that can be
// found in the LICENSE file.

#ifdef UNSAFE_BUFFERS_BUILD
// Fixed-size arrays are indexed with checked bounds throughout.
#pragma allow_unsafe_buffers
#endif

#include "chrome/browser/slick/flow/flow_core.h"

#include <string.h>

#include <algorithm>
#include <utility>

#include "third_party/boringssl/src/include/openssl/aead.h"
#include "third_party/boringssl/src/include/openssl/curve25519.h"
#include "third_party/boringssl/src/include/openssl/digest.h"
#include "third_party/boringssl/src/include/openssl/hkdf.h"
#include "third_party/boringssl/src/include/openssl/mem.h"
#include "third_party/boringssl/src/include/openssl/rand.h"
#include "third_party/boringssl/src/include/openssl/sha.h"

namespace slick::flow {

namespace {

constexpr int kMaxDepth = 6;
constexpr size_t kNonceLength = 32;
constexpr size_t kTagLength = 16;
constexpr char kMessageInfo[] = "Slick Flow v1 message";
constexpr char kPairInfo[] = "Slick Flow v1 pair";
constexpr char kCheckLabel[] = "Slick Flow v1 check";
constexpr char kOfferPrefix[] = "slickflow1:";
constexpr size_t kMaxOfferCode = 4000;
constexpr size_t kMaxReach = 8;
constexpr size_t kMaxReachLength = 100;
constexpr size_t kMaxNameCharacters = 64;

void Append(Bytes* out, const Bytes& more) {
  out->insert(out->end(), more.begin(), more.end());
}

void Append(Bytes* out, std::string_view more) {
  out->insert(out->end(), more.begin(), more.end());
}

Bytes Concat(const Bytes& a, const Bytes& b) {
  Bytes out = a;
  Append(&out, b);
  return out;
}

Bytes RandomBytes(size_t n) {
  Bytes out(n);
  RAND_bytes(out.data(), out.size());
  return out;
}

// Counts characters and checks the text is well-formed UTF-8 (no overlong
// forms, no surrogates, nothing above U+10FFFF).
bool Utf8Length(std::string_view s, size_t* characters) {
  size_t count = 0;
  for (size_t i = 0; i < s.size();) {
    const uint8_t c = static_cast<uint8_t>(s[i]);
    size_t extra;
    uint32_t point;
    if (c < 0x80) {
      extra = 0;
      point = c;
    } else if (c >= 0xC2 && c <= 0xDF) {
      extra = 1;
      point = c & 0x1F;
    } else if (c >= 0xE0 && c <= 0xEF) {
      extra = 2;
      point = c & 0x0F;
    } else if (c >= 0xF0 && c <= 0xF4) {
      extra = 3;
      point = c & 0x07;
    } else {
      return false;
    }
    if (extra > s.size() - i - 1) {
      return false;
    }
    for (size_t k = 1; k <= extra; ++k) {
      const uint8_t next = static_cast<uint8_t>(s[i + k]);
      if ((next & 0xC0) != 0x80) {
        return false;
      }
      point = (point << 6) | (next & 0x3F);
    }
    if ((extra == 2 && point < 0x800) || (extra == 3 && point < 0x10000) ||
        (point >= 0xD800 && point <= 0xDFFF) || point > 0x10FFFF) {
      return false;
    }
    i += extra + 1;
    ++count;
  }
  if (characters) {
    *characters = count;
  }
  return true;
}

void EncodeHead(Bytes* out, uint8_t major, uint64_t n) {
  const uint8_t m = static_cast<uint8_t>(major << 5);
  int width;
  if (n < 24) {
    out->push_back(m | static_cast<uint8_t>(n));
    return;
  } else if (n < 0x100) {
    out->push_back(m | 24);
    width = 1;
  } else if (n < 0x10000) {
    out->push_back(m | 25);
    width = 2;
  } else if (n < 0x100000000ULL) {
    out->push_back(m | 26);
    width = 4;
  } else {
    out->push_back(m | 27);
    width = 8;
  }
  for (int shift = (width - 1) * 8; shift >= 0; shift -= 8) {
    out->push_back(static_cast<uint8_t>(n >> shift));
  }
}

// Map keys go in the byte order of their encoded form. For text keys that is
// shorter keys first, then byte by byte.
bool KeyBefore(const std::string& a, const std::string& b) {
  if (a.size() != b.size()) {
    return a.size() < b.size();
  }
  return a < b;
}

struct Reader {
  const Bytes& data;
  size_t at = 0;

  bool Read(Cbor* out, int depth) {
    if (depth >= kMaxDepth || at >= data.size()) {
      return false;
    }
    const uint8_t first = data[at++];
    const uint8_t major = first >> 5;
    const uint8_t info = first & 0x1F;
    uint64_t n = 0;
    if (info < 24) {
      n = info;
    } else if (info <= 27) {
      const size_t width = size_t{1} << (info - 24);
      if (data.size() - at < width) {
        return false;
      }
      for (size_t i = 0; i < width; ++i) {
        n = (n << 8) | data[at++];
      }
      // Shortest form only.
      static constexpr uint64_t kLeast[] = {24, 0x100, 0x10000,
                                            0x100000000ULL};
      if (n < kLeast[info - 24]) {
        return false;
      }
    } else {
      return false;
    }
    const size_t left = data.size() - at;
    switch (major) {
      case 0:
        *out = Cbor(n);
        return true;
      case 2: {
        if (n > left) {
          return false;
        }
        *out = Cbor(Bytes(data.begin() + at, data.begin() + at + n));
        at += n;
        return true;
      }
      case 3: {
        if (n > left) {
          return false;
        }
        std::string text(data.begin() + at, data.begin() + at + n);
        at += n;
        if (!Utf8Length(text, nullptr)) {
          return false;
        }
        *out = Cbor(std::move(text));
        return true;
      }
      case 4: {
        if (n > left) {
          return false;
        }
        Cbor::Array array;
        for (uint64_t i = 0; i < n; ++i) {
          Cbor item;
          if (!Read(&item, depth + 1)) {
            return false;
          }
          array.push_back(std::move(item));
        }
        *out = Cbor(std::move(array));
        return true;
      }
      case 5: {
        if (n > left) {
          return false;
        }
        Cbor::Map map;
        for (uint64_t i = 0; i < n; ++i) {
          Cbor key;
          Cbor value;
          if (!Read(&key, depth + 1) || !key.AsText() ||
              !Read(&value, depth + 1)) {
            return false;
          }
          if (!map.emplace(*key.AsText(), std::move(value)).second) {
            return false;  // repeated key
          }
        }
        *out = Cbor(std::move(map));
        return true;
      }
      default:
        return false;
    }
  }
};

const Bytes* BytesOfLength(const Cbor& map, std::string_view key, size_t n) {
  const Cbor* value = map.Find(key);
  const Bytes* bytes = value ? value->AsBytes() : nullptr;
  return bytes && bytes->size() == n ? bytes : nullptr;
}

const uint64_t* UintAt(const Cbor& map, std::string_view key) {
  const Cbor* value = map.Find(key);
  return value ? value->AsUint() : nullptr;
}

const std::string* TextAt(const Cbor& map, std::string_view key) {
  const Cbor* value = map.Find(key);
  return value ? value->AsText() : nullptr;
}

Bytes Hkdf(const Bytes& input, const Bytes& salt, const Bytes& info) {
  Bytes key(kKeyLength);
  HKDF(key.data(), key.size(), EVP_sha256(), input.data(), input.size(),
       salt.data(), salt.size(), info.data(), info.size());
  return key;
}

// ChaCha20-Poly1305 with a key that is used once, so the cipher's own nonce
// is 12 zero bytes. The 16-byte tag is appended to the ciphertext.
bool AeadSeal(const Bytes& key,
              const Bytes& plain,
              const Bytes& ad,
              Bytes* out) {
  static constexpr uint8_t kZeroNonce[12] = {};
  bssl::ScopedEVP_AEAD_CTX ctx;
  if (!EVP_AEAD_CTX_init(ctx.get(), EVP_aead_chacha20_poly1305(), key.data(),
                         key.size(), kTagLength, nullptr)) {
    return false;
  }
  out->resize(plain.size() + kTagLength);
  size_t written = 0;
  if (!EVP_AEAD_CTX_seal(ctx.get(), out->data(), &written, out->size(),
                         kZeroNonce, sizeof(kZeroNonce), plain.data(),
                         plain.size(), ad.data(), ad.size())) {
    return false;
  }
  out->resize(written);
  return true;
}

bool AeadOpen(const Bytes& key,
              const Bytes& sealed,
              const Bytes& ad,
              Bytes* out) {
  static constexpr uint8_t kZeroNonce[12] = {};
  if (sealed.size() < kTagLength) {
    return false;
  }
  bssl::ScopedEVP_AEAD_CTX ctx;
  if (!EVP_AEAD_CTX_init(ctx.get(), EVP_aead_chacha20_poly1305(), key.data(),
                         key.size(), kTagLength, nullptr)) {
    return false;
  }
  out->resize(sealed.size());
  size_t written = 0;
  if (!EVP_AEAD_CTX_open(ctx.get(), out->data(), &written, out->size(),
                         kZeroNonce, sizeof(kZeroNonce), sealed.data(),
                         sealed.size(), ad.data(), ad.size())) {
    return false;
  }
  out->resize(written);
  return true;
}

Bytes MessageKey(const Bytes& shared,
                 const Bytes& nonce,
                 const Bytes& from,
                 const Bytes& to) {
  Bytes info;
  Append(&info, std::string_view(kMessageInfo));
  Append(&info, from);
  Append(&info, to);
  return Hkdf(shared, nonce, info);
}

// The bytes the sender signs.
Bytes SignedPart(const Bytes& from,
                 const Bytes& to,
                 const Bytes& nonce,
                 const Bytes& sealed) {
  Cbor::Map map;
  map.emplace("v", Cbor(kVersion));
  map.emplace("from", Cbor(from));
  map.emplace("to", Cbor(to));
  map.emplace("nonce", Cbor(nonce));
  map.emplace("ct", Cbor(sealed));
  return Cbor(std::move(map)).Encode();
}

std::string Base64Url(const Bytes& data) {
  static constexpr char kAlphabet[] =
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
  std::string out;
  size_t i = 0;
  for (; i + 2 < data.size(); i += 3) {
    const uint32_t n = (data[i] << 16) | (data[i + 1] << 8) | data[i + 2];
    out += kAlphabet[n >> 18];
    out += kAlphabet[(n >> 12) & 63];
    out += kAlphabet[(n >> 6) & 63];
    out += kAlphabet[n & 63];
  }
  if (i + 1 == data.size()) {
    const uint32_t n = data[i] << 16;
    out += kAlphabet[n >> 18];
    out += kAlphabet[(n >> 12) & 63];
  } else if (i + 2 == data.size()) {
    const uint32_t n = (data[i] << 16) | (data[i + 1] << 8);
    out += kAlphabet[n >> 18];
    out += kAlphabet[(n >> 12) & 63];
    out += kAlphabet[(n >> 6) & 63];
  }
  return out;
}

bool Base64UrlDecode(std::string_view text, Bytes* out) {
  uint32_t buffer = 0;
  int bits = 0;
  for (char c : text) {
    uint32_t v;
    if (c >= 'A' && c <= 'Z') {
      v = c - 'A';
    } else if (c >= 'a' && c <= 'z') {
      v = c - 'a' + 26;
    } else if (c >= '0' && c <= '9') {
      v = c - '0' + 52;
    } else if (c == '-') {
      v = 62;
    } else if (c == '_') {
      v = 63;
    } else {
      return false;
    }
    buffer = (buffer << 6) | v;
    bits += 6;
    if (bits >= 8) {
      bits -= 8;
      out->push_back(static_cast<uint8_t>(buffer >> bits));
    }
  }
  // A single leftover character cannot hold a byte.
  return text.size() % 4 != 1;
}

}  // namespace

// Out of line because Chromium's compiler checks want it for structs like these.
Peer::Peer() = default;
Peer::Peer(const Peer&) = default;
Peer::Peer(Peer&&) noexcept = default;
Peer& Peer::operator=(const Peer&) = default;
Peer& Peer::operator=(Peer&&) noexcept = default;
Peer::~Peer() = default;
Peer::Peer(Bytes id,
           std::string name,
           Bytes agree,
           Bytes sign,
           Bytes tls_fingerprint)
    : id(std::move(id)),
      name(std::move(name)),
      agree(std::move(agree)),
      sign(std::move(sign)),
      tls_fingerprint(std::move(tls_fingerprint)) {}

Keys::Keys() = default;
Keys::Keys(const Keys&) = default;
Keys::Keys(Keys&&) noexcept = default;
Keys& Keys::operator=(const Keys&) = default;
Keys& Keys::operator=(Keys&&) noexcept = default;
Keys::~Keys() = default;

Message::Message() = default;
Message::Message(const Message&) = default;
Message::Message(Message&&) noexcept = default;
Message& Message::operator=(const Message&) = default;
Message& Message::operator=(Message&&) noexcept = default;
Message::~Message() = default;

Opened::Opened() = default;
Opened::Opened(const Opened&) = default;
Opened::Opened(Opened&&) noexcept = default;
Opened& Opened::operator=(const Opened&) = default;
Opened& Opened::operator=(Opened&&) noexcept = default;
Opened::~Opened() = default;

Offer::Offer() = default;
Offer::Offer(const Offer&) = default;
Offer::Offer(Offer&&) noexcept = default;
Offer& Offer::operator=(const Offer&) = default;
Offer& Offer::operator=(Offer&&) noexcept = default;
Offer::~Offer() = default;

// ---- Cbor ------------------------------------------------------------------

Cbor::Cbor() = default;
Cbor::Cbor(uint64_t n) : type_(Type::kUint), uint_(n) {}
Cbor::Cbor(Bytes bytes) : type_(Type::kBytes), bytes_(std::move(bytes)) {}
Cbor::Cbor(std::string text) : type_(Type::kText), text_(std::move(text)) {}
Cbor::Cbor(Array array) : type_(Type::kArray), array_(std::move(array)) {}
Cbor::Cbor(Map map) : type_(Type::kMap), map_(std::move(map)) {}
Cbor::Cbor(const Cbor&) = default;
Cbor::Cbor(Cbor&&) noexcept = default;
Cbor& Cbor::operator=(const Cbor&) = default;
Cbor& Cbor::operator=(Cbor&&) noexcept = default;
Cbor::~Cbor() = default;

Bytes Cbor::Encode() const {
  Bytes out;
  EncodeTo(&out);
  return out;
}

void Cbor::EncodeTo(Bytes* out) const {
  switch (type_) {
    case Type::kUint:
      EncodeHead(out, 0, uint_);
      break;
    case Type::kBytes:
      EncodeHead(out, 2, bytes_.size());
      Append(out, bytes_);
      break;
    case Type::kText:
      EncodeHead(out, 3, text_.size());
      Append(out, std::string_view(text_));
      break;
    case Type::kArray:
      EncodeHead(out, 4, array_.size());
      for (const Cbor& item : array_) {
        item.EncodeTo(out);
      }
      break;
    case Type::kMap: {
      EncodeHead(out, 5, map_.size());
      std::vector<const Map::value_type*> entries;
      for (const auto& entry : map_) {
        entries.push_back(&entry);
      }
      std::sort(entries.begin(), entries.end(),
                [](const auto* a, const auto* b) {
                  return KeyBefore(a->first, b->first);
                });
      for (const auto* entry : entries) {
        EncodeHead(out, 3, entry->first.size());
        Append(out, std::string_view(entry->first));
        entry->second.EncodeTo(out);
      }
      break;
    }
  }
}

// static
std::optional<Cbor> Cbor::Decode(const Bytes& data) {
  Reader reader{data};
  Cbor value;
  if (!reader.Read(&value, 0) || reader.at != data.size()) {
    return std::nullopt;
  }
  return value;
}

const Cbor* Cbor::Find(std::string_view key) const {
  if (type_ != Type::kMap) {
    return nullptr;
  }
  auto it = map_.find(std::string(key));
  return it == map_.end() ? nullptr : &it->second;
}

const uint64_t* Cbor::AsUint() const {
  return type_ == Type::kUint ? &uint_ : nullptr;
}
const Bytes* Cbor::AsBytes() const {
  return type_ == Type::kBytes ? &bytes_ : nullptr;
}
const std::string* Cbor::AsText() const {
  return type_ == Type::kText ? &text_ : nullptr;
}
const Cbor::Array* Cbor::AsArray() const {
  return type_ == Type::kArray ? &array_ : nullptr;
}

// ---- Devices ----------------------------------------------------------------

Cbor Peer::ToCbor() const {
  Cbor::Map map;
  map.emplace("id", Cbor(id));
  map.emplace("name", Cbor(name));
  map.emplace("agree", Cbor(agree));
  map.emplace("sign", Cbor(sign));
  map.emplace("tls", Cbor(tls_fingerprint));
  return Cbor(std::move(map));
}

// static
std::optional<Peer> Peer::FromCbor(const Cbor& value) {
  const Bytes* id = BytesOfLength(value, "id", kIdLength);
  const std::string* name = TextAt(value, "name");
  const Bytes* agree = BytesOfLength(value, "agree", kKeyLength);
  const Bytes* sign = BytesOfLength(value, "sign", kKeyLength);
  const Bytes* tls = BytesOfLength(value, "tls", 32);
  size_t characters = 0;
  if (!id || !name || !agree || !sign || !tls ||
      !Utf8Length(*name, &characters) || characters > kMaxNameCharacters) {
    return std::nullopt;
  }
  return Peer{*id, *name, *agree, *sign, *tls};
}

// static
Keys Keys::Generate() {
  Keys keys;
  keys.id = RandomBytes(kIdLength);
  keys.agree_private = RandomBytes(kKeyLength);
  keys.sign_seed = RandomBytes(kKeyLength);
  return keys;
}

Bytes Keys::AgreePublic() const {
  Bytes out(kKeyLength);
  X25519_public_from_private(out.data(), agree_private.data());
  return out;
}

Bytes Keys::SignPublic() const {
  uint8_t public_key[ED25519_PUBLIC_KEY_LEN];
  uint8_t private_key[ED25519_PRIVATE_KEY_LEN];
  ED25519_keypair_from_seed(public_key, private_key, sign_seed.data());
  OPENSSL_cleanse(private_key, sizeof(private_key));
  return Bytes(public_key, public_key + sizeof(public_key));
}

Peer Keys::ToPeer(std::string name, Bytes tls_fingerprint) const {
  return Peer{id, std::move(name), AgreePublic(), SignPublic(),
              std::move(tls_fingerprint)};
}

std::string CheckCode(const Peer& a, const Peer& b, const Bytes& secret) {
  // Lower id first, so both sides hash the same bytes whoever started.
  const bool a_first = a.id < b.id;
  const Peer& x = a_first ? a : b;
  const Peer& y = a_first ? b : a;
  Bytes input;
  Append(&input, std::string_view(kCheckLabel));
  Append(&input, secret);
  for (const Peer* p : {&x, &y}) {
    Append(&input, p->id);
    Append(&input, p->agree);
    Append(&input, p->sign);
    Append(&input, p->tls_fingerprint);
  }
  uint8_t digest[SHA256_DIGEST_LENGTH];
  SHA256(input.data(), input.size(), digest);
  const uint32_t n = ((uint32_t{digest[0]} << 24) | (uint32_t{digest[1]} << 16) |
                      (uint32_t{digest[2]} << 8) | uint32_t{digest[3]}) %
                     1000000;
  std::string code = std::to_string(n);
  return std::string(6 - code.size(), '0') + code;
}

// ---- Messages ---------------------------------------------------------------

Cbor Message::ToCbor() const {
  Cbor::Map map;
  map.emplace("id", Cbor(id));
  map.emplace("ctr", Cbor(counter));
  map.emplace("ts", Cbor(time));
  map.emplace("kind", Cbor(kind));
  map.emplace("body", Cbor(body));
  if (name) {
    map.emplace("name", Cbor(*name));
  }
  if (size) {
    map.emplace("size", Cbor(*size));
  }
  if (mime) {
    map.emplace("mime", Cbor(*mime));
  }
  if (chunks) {
    map.emplace("chunks", Cbor(*chunks));
  }
  if (sha256) {
    map.emplace("sha256", Cbor(*sha256));
  }
  if (index) {
    map.emplace("index", Cbor(*index));
  }
  return Cbor(std::move(map));
}

// static
std::optional<Message> Message::FromCbor(const Cbor& value) {
  static constexpr std::string_view kKinds[] = {
      "link", "text", "image", "file", "tab", "chunk", "delete", "device-list"};
  const Bytes* id = BytesOfLength(value, "id", kIdLength);
  const uint64_t* counter = UintAt(value, "ctr");
  const uint64_t* time = UintAt(value, "ts");
  const std::string* kind = TextAt(value, "kind");
  const Cbor* body_value = value.Find("body");
  const Bytes* body = body_value ? body_value->AsBytes() : nullptr;
  if (!id || !counter || !time || !kind || !body ||
      std::find(std::begin(kKinds), std::end(kKinds), *kind) ==
          std::end(kKinds)) {
    return std::nullopt;
  }
  Message message;
  message.id = *id;
  message.counter = *counter;
  message.time = *time;
  message.kind = *kind;
  message.body = *body;
  if (const std::string* v = TextAt(value, "name")) {
    message.name = *v;
  }
  if (const uint64_t* v = UintAt(value, "size")) {
    message.size = *v;
  }
  if (const std::string* v = TextAt(value, "mime")) {
    message.mime = *v;
  }
  if (const uint64_t* v = UintAt(value, "chunks")) {
    message.chunks = *v;
  }
  if (const Cbor* v = value.Find("sha256"); v && v->AsBytes()) {
    message.sha256 = *v->AsBytes();
  }
  if (const uint64_t* v = UintAt(value, "index")) {
    message.index = *v;
  }
  return message;
}

Bytes Seal(const Message& message,
           const Keys& me,
           const Peer& to,
           const Bytes& nonce_for_tests) {
  if (me.id.size() != kIdLength || me.agree_private.size() != kKeyLength ||
      me.sign_seed.size() != kKeyLength || to.id.size() != kIdLength ||
      to.agree.size() != kKeyLength) {
    return {};
  }
  const Bytes nonce =
      nonce_for_tests.size() == kNonceLength ? nonce_for_tests
                                             : RandomBytes(kNonceLength);
  Bytes shared(32);
  if (!X25519(shared.data(), me.agree_private.data(), to.agree.data())) {
    return {};
  }
  const Bytes key = MessageKey(shared, nonce, me.id, to.id);
  OPENSSL_cleanse(shared.data(), shared.size());
  Bytes sealed;
  if (!AeadSeal(key, message.ToCbor().Encode(), Concat(me.id, to.id),
                &sealed)) {
    return {};
  }
  uint8_t public_key[ED25519_PUBLIC_KEY_LEN];
  uint8_t private_key[ED25519_PRIVATE_KEY_LEN];
  ED25519_keypair_from_seed(public_key, private_key, me.sign_seed.data());
  const Bytes to_sign = SignedPart(me.id, to.id, nonce, sealed);
  Bytes signature(ED25519_SIGNATURE_LEN);
  const int signed_ok = ED25519_sign(signature.data(), to_sign.data(),
                                     to_sign.size(), private_key);
  OPENSSL_cleanse(private_key, sizeof(private_key));
  if (!signed_ok) {
    return {};
  }
  Cbor::Map map;
  map.emplace("v", Cbor(kVersion));
  map.emplace("from", Cbor(me.id));
  map.emplace("to", Cbor(to.id));
  map.emplace("nonce", Cbor(nonce));
  map.emplace("ct", Cbor(std::move(sealed)));
  map.emplace("sig", Cbor(std::move(signature)));
  return Cbor(std::move(map)).Encode();
}

Opened Open(const Bytes& envelope,
            const Keys& me,
            const std::vector<Peer>& peers,
            std::map<Bytes, uint64_t>* last_counter) {
  Opened result;
  result.problem = Problem::kMalformed;
  const std::optional<Cbor> outer = Cbor::Decode(envelope);
  if (!outer) {
    return result;
  }
  const uint64_t* version = UintAt(*outer, "v");
  const Bytes* from = BytesOfLength(*outer, "from", kIdLength);
  const Bytes* to = BytesOfLength(*outer, "to", kIdLength);
  const Bytes* nonce = BytesOfLength(*outer, "nonce", kNonceLength);
  const Cbor* ct_value = outer->Find("ct");
  const Bytes* sealed = ct_value ? ct_value->AsBytes() : nullptr;
  const Cbor* sig_value = outer->Find("sig");
  const Bytes* signature = sig_value ? sig_value->AsBytes() : nullptr;
  if (!version || !from || !to || !nonce || !sealed ||
      sealed->size() < kTagLength || !signature) {
    return result;
  }
  if (*version != kVersion) {
    result.problem = Problem::kWrongVersion;
    return result;
  }
  if (*to != me.id) {
    result.problem = Problem::kNotForMe;
    return result;
  }
  auto peer = std::find_if(peers.begin(), peers.end(),
                           [&](const Peer& p) { return p.id == *from; });
  if (peer == peers.end()) {
    result.problem = Problem::kUnknownSender;
    return result;
  }
  const Bytes to_verify = SignedPart(*from, *to, *nonce, *sealed);
  if (signature->size() != ED25519_SIGNATURE_LEN ||
      peer->sign.size() != ED25519_PUBLIC_KEY_LEN ||
      !ED25519_verify(to_verify.data(), to_verify.size(), signature->data(),
                      peer->sign.data())) {
    result.problem = Problem::kBadSignature;
    return result;
  }
  Bytes shared(32);
  Bytes plain;
  result.problem = Problem::kTampered;
  if (me.agree_private.size() != kKeyLength ||
      peer->agree.size() != kKeyLength ||
      !X25519(shared.data(), me.agree_private.data(), peer->agree.data())) {
    return result;
  }
  const Bytes key = MessageKey(shared, *nonce, *from, *to);
  OPENSSL_cleanse(shared.data(), shared.size());
  if (!AeadOpen(key, *sealed, Concat(*from, *to), &plain)) {
    return result;
  }
  result.problem = Problem::kMalformed;
  const std::optional<Cbor> inner = Cbor::Decode(plain);
  std::optional<Message> message =
      inner ? Message::FromCbor(*inner) : std::nullopt;
  if (!message) {
    return result;
  }
  if (last_counter) {
    auto last = last_counter->find(*from);
    if (last != last_counter->end() && message->counter <= last->second) {
      result.problem = Problem::kReplayed;
      return result;
    }
    (*last_counter)[*from] = message->counter;
  }
  result.problem = Problem::kNone;
  result.from = *peer;
  result.message = std::move(*message);
  return result;
}

// ---- Frames -----------------------------------------------------------------

Bytes WrapFrame(const Bytes& message) {
  if (message.size() > kMaxFrame) {
    return {};
  }
  const uint32_t n = static_cast<uint32_t>(message.size());
  Bytes out = {static_cast<uint8_t>(n >> 24), static_cast<uint8_t>(n >> 16),
               static_cast<uint8_t>(n >> 8), static_cast<uint8_t>(n)};
  Append(&out, message);
  return out;
}

bool TakeFrames(Bytes* buffer, std::vector<Bytes>* frames) {
  size_t at = 0;
  while (buffer->size() - at >= 4) {
    const size_t n = (size_t{(*buffer)[at]} << 24) |
                     (size_t{(*buffer)[at + 1]} << 16) |
                     (size_t{(*buffer)[at + 2]} << 8) | (*buffer)[at + 3];
    if (n > kMaxFrame) {
      return false;
    }
    if (buffer->size() - at - 4 < n) {
      break;
    }
    frames->emplace_back(buffer->begin() + at + 4,
                         buffer->begin() + at + 4 + n);
    at += 4 + n;
  }
  buffer->erase(buffer->begin(), buffer->begin() + at);
  return true;
}

// ---- Pairing ----------------------------------------------------------------

std::string OfferCode(const Offer& offer) {
  Cbor::Array reach;
  for (const std::string& address : offer.reach) {
    reach.emplace_back(address);
  }
  Cbor::Map map;
  map.emplace("peer", offer.peer.ToCbor());
  map.emplace("secret", Cbor(offer.secret));
  map.emplace("reach", Cbor(std::move(reach)));
  map.emplace("exp", Cbor(offer.expires));
  return kOfferPrefix + Base64Url(Cbor(std::move(map)).Encode());
}

std::optional<Offer> ParseOfferCode(std::string_view code,
                                    uint64_t now,
                                    Problem* problem) {
  auto fail = [&](Problem p) {
    if (problem) {
      *problem = p;
    }
    return std::nullopt;
  };
  const std::string_view prefix(kOfferPrefix);
  Bytes data;
  if (code.size() >= kMaxOfferCode || code.substr(0, prefix.size()) != prefix ||
      !Base64UrlDecode(code.substr(prefix.size()), &data)) {
    return fail(Problem::kMalformed);
  }
  const std::optional<Cbor> value = Cbor::Decode(data);
  if (!value) {
    return fail(Problem::kMalformed);
  }
  const Cbor* peer_value = value->Find("peer");
  std::optional<Peer> peer =
      peer_value ? Peer::FromCbor(*peer_value) : std::nullopt;
  const Bytes* secret = BytesOfLength(*value, "secret", 32);
  const Cbor* reach_value = value->Find("reach");
  const Cbor::Array* reach = reach_value ? reach_value->AsArray() : nullptr;
  const uint64_t* expires = UintAt(*value, "exp");
  if (!peer || !secret || !reach || reach->size() > kMaxReach || !expires) {
    return fail(Problem::kMalformed);
  }
  Offer offer;
  for (const Cbor& item : *reach) {
    const std::string* address = item.AsText();
    size_t characters = 0;
    if (!address || !Utf8Length(*address, &characters) ||
        characters > kMaxReachLength) {
      return fail(Problem::kMalformed);
    }
    offer.reach.push_back(*address);
  }
  // Refuse a code that has run out, or that claims to last more than three
  // minutes from now.
  if (*expires < now || *expires - now > kPairingLifeSeconds + 60) {
    return fail(Problem::kExpired);
  }
  offer.peer = std::move(*peer);
  offer.secret = *secret;
  offer.expires = *expires;
  if (problem) {
    *problem = Problem::kNone;
  }
  return offer;
}

Bytes PairAnswer(const Peer& me,
                 const Bytes& secret,
                 const Bytes& nonce_for_tests) {
  const Bytes nonce =
      nonce_for_tests.size() == kNonceLength ? nonce_for_tests
                                             : RandomBytes(kNonceLength);
  const std::string_view info(kPairInfo);
  const Bytes key = Hkdf(secret, nonce, Bytes(info.begin(), info.end()));
  Bytes sealed;
  if (!AeadSeal(key, me.ToCbor().Encode(), {}, &sealed)) {
    return {};
  }
  Cbor::Map map;
  map.emplace("v", Cbor(kVersion));
  map.emplace("nonce", Cbor(nonce));
  map.emplace("ct", Cbor(std::move(sealed)));
  return Cbor(std::move(map)).Encode();
}

std::optional<Peer> ReadPairAnswer(const Bytes& answer,
                                   const Bytes& secret,
                                   Problem* problem) {
  auto fail = [&](Problem p) {
    if (problem) {
      *problem = p;
    }
    return std::nullopt;
  };
  const std::optional<Cbor> value = Cbor::Decode(answer);
  if (!value) {
    return fail(Problem::kMalformed);
  }
  const uint64_t* version = UintAt(*value, "v");
  const Bytes* nonce = BytesOfLength(*value, "nonce", kNonceLength);
  const Cbor* ct_value = value->Find("ct");
  const Bytes* sealed = ct_value ? ct_value->AsBytes() : nullptr;
  if (!version || !nonce || !sealed || sealed->size() < kTagLength) {
    return fail(Problem::kMalformed);
  }
  if (*version != kVersion) {
    return fail(Problem::kWrongVersion);
  }
  const std::string_view info(kPairInfo);
  const Bytes key = Hkdf(secret, *nonce, Bytes(info.begin(), info.end()));
  Bytes plain;
  if (!AeadOpen(key, *sealed, {}, &plain)) {
    return fail(Problem::kTampered);
  }
  const std::optional<Cbor> inner = Cbor::Decode(plain);
  std::optional<Peer> peer = inner ? Peer::FromCbor(*inner) : std::nullopt;
  if (!peer) {
    return fail(Problem::kMalformed);
  }
  if (problem) {
    *problem = Problem::kNone;
  }
  return peer;
}

}  // namespace slick::flow
