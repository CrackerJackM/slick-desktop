// Copyright 2026 Redline Development
// Use of this source code is governed by the GPL-3.0 license that can be
// found in the LICENSE file.

// Slick Flow, version 1: the parts that need no network and no screen.
// Follows "Flow design (phone to computer sharing).md" byte for byte, and is
// checked against the same test sample as the iPhone app.
//
// Depends only on the C++ standard library and BoringSSL, so it builds both
// inside the browser and on its own for tests.

#ifndef CHROME_BROWSER_SLICK_FLOW_FLOW_CORE_H_
#define CHROME_BROWSER_SLICK_FLOW_FLOW_CORE_H_

#include <stdint.h>

#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace slick::flow {

using Bytes = std::vector<uint8_t>;

inline constexpr uint64_t kVersion = 1;
inline constexpr size_t kIdLength = 16;
inline constexpr size_t kKeyLength = 32;
inline constexpr size_t kMaxFrame = 2 * 1024 * 1024;
inline constexpr size_t kChunkSize = 1024 * 1024;
inline constexpr uint64_t kPairingLifeSeconds = 120;

// ---- CBOR subset ----------------------------------------------------------
// Unsigned integers, byte strings, text, arrays, and maps with text keys.
class Cbor {
 public:
  enum class Type { kUint, kBytes, kText, kArray, kMap };
  using Array = std::vector<Cbor>;
  using Map = std::map<std::string, Cbor>;

  Cbor();
  explicit Cbor(uint64_t n);
  explicit Cbor(Bytes bytes);
  explicit Cbor(std::string text);
  explicit Cbor(Array array);
  explicit Cbor(Map map);
  Cbor(const Cbor&);
  Cbor(Cbor&&) noexcept;
  Cbor& operator=(const Cbor&);
  Cbor& operator=(Cbor&&) noexcept;
  ~Cbor();

  Type type() const { return type_; }
  // Deterministic encoding (RFC 8949 section 4.2.1).
  Bytes Encode() const;
  // Refuses everything outside the subset: other types, numbers not in their
  // shortest form, indefinite lengths, repeated keys, bytes after the value,
  // text that is not UTF-8, and nesting deeper than 6.
  static std::optional<Cbor> Decode(const Bytes& data);

  // Lookups return null when the value has another type or the key is absent.
  const Cbor* Find(std::string_view key) const;
  const uint64_t* AsUint() const;
  const Bytes* AsBytes() const;
  const std::string* AsText() const;
  const Array* AsArray() const;

 private:
  void EncodeTo(Bytes* out) const;

  Type type_ = Type::kUint;
  uint64_t uint_ = 0;
  Bytes bytes_;
  std::string text_;
  Array array_;
  Map map_;
};

// ---- Devices --------------------------------------------------------------
// What one device knows about another.
struct Peer {
  Peer();
  Peer(const Peer&);
  Peer(Peer&&) noexcept;
  Peer& operator=(const Peer&);
  Peer& operator=(Peer&&) noexcept;
  ~Peer();
  Peer(Bytes id,
       std::string name,
       Bytes agree,
       Bytes sign,
       Bytes tls_fingerprint);

  Bytes id;               // 16 bytes
  std::string name;       // at most 64 characters
  Bytes agree;            // X25519 public key
  Bytes sign;             // Ed25519 public key
  Bytes tls_fingerprint;  // SHA-256 of the TLS certificate

  Cbor ToCbor() const;
  static std::optional<Peer> FromCbor(const Cbor& value);
};

// This device's own keys.
struct Keys {
  Keys();
  Keys(const Keys&);
  Keys(Keys&&) noexcept;
  Keys& operator=(const Keys&);
  Keys& operator=(Keys&&) noexcept;
  ~Keys();

  Bytes id;                  // 16 bytes
  Bytes agree_private;       // X25519 private key, 32 bytes
  Bytes sign_seed;           // Ed25519 seed, 32 bytes

  static Keys Generate();
  Bytes AgreePublic() const;
  Bytes SignPublic() const;
  Peer ToPeer(std::string name, Bytes tls_fingerprint) const;
};

// The six digits both screens show while pairing.
std::string CheckCode(const Peer& a, const Peer& b, const Bytes& secret);

// ---- Messages -------------------------------------------------------------
struct Message {
  Message();
  Message(const Message&);
  Message(Message&&) noexcept;
  Message& operator=(const Message&);
  Message& operator=(Message&&) noexcept;
  ~Message();

  Bytes id;  // 16 bytes; a file's chunks carry the file's id
  uint64_t counter = 0;
  uint64_t time = 0;  // seconds since 1970
  std::string kind;   // link, text, image, file, tab, chunk, delete, device-list
  Bytes body;
  std::optional<std::string> name;
  std::optional<uint64_t> size;
  std::optional<std::string> mime;
  std::optional<uint64_t> chunks;
  std::optional<Bytes> sha256;
  std::optional<uint64_t> index;

  Cbor ToCbor() const;
  static std::optional<Message> FromCbor(const Cbor& value);
};

enum class Problem {
  kNone,
  kMalformed,
  kWrongVersion,
  kNotForMe,
  kUnknownSender,
  kBadSignature,
  kTampered,
  kReplayed,
  kTooBig,
  kExpired,
};

// Seals `message` for `to`. `nonce` is for tests; leave it empty to get 32
// random bytes.
Bytes Seal(const Message& message,
           const Keys& me,
           const Peer& to,
           const Bytes& nonce = {});

struct Opened {
  Opened();
  Opened(const Opened&);
  Opened(Opened&&) noexcept;
  Opened& operator=(const Opened&);
  Opened& operator=(Opened&&) noexcept;
  ~Opened();

  Problem problem = Problem::kNone;
  Peer from;
  Message message;
};

// Opens an envelope. Checks, in order: shape, version, that it is addressed
// to this device, that the sender is paired, the signature, the encryption,
// and that the counter is above the last one accepted from that sender.
// `last_counter` (keyed by sender id) moves only when a message is accepted.
Opened Open(const Bytes& envelope,
            const Keys& me,
            const std::vector<Peer>& peers,
            std::map<Bytes, uint64_t>* last_counter);

// ---- Frames on the connection ---------------------------------------------
// 4-byte big-endian length, then one CBOR value. Empty result if too big.
Bytes WrapFrame(const Bytes& message);
// Takes every complete frame off the front of `buffer`. Returns false if a
// frame is longer than allowed; the connection must then be closed.
bool TakeFrames(Bytes* buffer, std::vector<Bytes>* frames);

// ---- Pairing --------------------------------------------------------------
struct Offer {
  Offer();
  Offer(const Offer&);
  Offer(Offer&&) noexcept;
  Offer& operator=(const Offer&);
  Offer& operator=(Offer&&) noexcept;
  ~Offer();

  Peer peer;
  Bytes secret;                    // 32 random bytes, used once
  std::vector<std::string> reach;  // "address:port", likeliest first
  uint64_t expires = 0;            // seconds since 1970
};

// The text inside the QR code.
std::string OfferCode(const Offer& offer);
// `problem` is kMalformed or kExpired when the result is empty.
std::optional<Offer> ParseOfferCode(std::string_view code,
                                    uint64_t now,
                                    Problem* problem);
// The scanning device's answer, readable only with the secret from the code.
Bytes PairAnswer(const Peer& me, const Bytes& secret, const Bytes& nonce = {});
std::optional<Peer> ReadPairAnswer(const Bytes& answer,
                                   const Bytes& secret,
                                   Problem* problem);

}  // namespace slick::flow

#endif  // CHROME_BROWSER_SLICK_FLOW_FLOW_CORE_H_
