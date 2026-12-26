// Copyright 2026 Redline Development
// Use of this source code is governed by the GPL-3.0 license that can be
// found in the LICENSE file.

// Flow's TLS, without the sockets: bytes from the network go in, bytes for the
// network come out. TLS 1.3 only. Each side shows its own self-signed
// certificate, and the other's is judged by its fingerprint alone.

#ifndef CHROME_BROWSER_SLICK_FLOW_FLOW_TLS_H_
#define CHROME_BROWSER_SLICK_FLOW_FLOW_TLS_H_

#include <functional>
#include <memory>

#include "chrome/browser/slick/flow/flow_core.h"
#include "third_party/boringssl/src/include/openssl/base.h"

namespace slick::flow {

// The key and certificate a device shows on Flow connections. Both are DER.
struct TlsIdentity {
  TlsIdentity();
  TlsIdentity(const TlsIdentity&);
  TlsIdentity(TlsIdentity&&) noexcept;
  TlsIdentity& operator=(const TlsIdentity&);
  TlsIdentity& operator=(TlsIdentity&&) noexcept;
  ~TlsIdentity();

  TlsIdentity(Bytes private_key, Bytes certificate);

  Bytes private_key;  // PKCS #8, P-256
  Bytes certificate;

  // `now` in seconds since 1970.
  static TlsIdentity Generate(uint64_t now);
  Bytes Fingerprint() const;
};

class TlsLink {
 public:
  // Called during the handshake with the other side's fingerprint.
  using Accepts = std::function<bool(const Bytes& fingerprint)>;

  // Null if the identity can't be used.
  static std::unique_ptr<TlsLink> Create(const TlsIdentity& identity,
                                         bool opened_here,
                                         Accepts accepts);
  ~TlsLink();
  TlsLink(const TlsLink&) = delete;
  TlsLink& operator=(const TlsLink&) = delete;

  // Starts the handshake. Needed on the side that opened the connection.
  bool Start();
  // Takes bytes from the network and appends what they said to `plain`.
  // False once the connection is over; `plain` may still have got something.
  bool Receive(const Bytes& bytes, Bytes* plain);
  bool Send(const Bytes& plain);
  // Tells the other side this is the end.
  void Finish();
  // Everything that now has to go to the network.
  Bytes TakeOutgoing();

  bool ready() const { return ready_; }
  // The other side's certificate, once ready.
  const Bytes& fingerprint() const { return fingerprint_; }

 private:
  TlsLink();
  bool Handshake();
  static ssl_verify_result_t Verify(SSL* ssl, uint8_t* alert);

  bssl::UniquePtr<SSL_CTX> context_;
  bssl::UniquePtr<SSL> ssl_;
  Accepts accepts_;
  Bytes fingerprint_;
  bool ready_ = false;
};

}  // namespace slick::flow

#endif  // CHROME_BROWSER_SLICK_FLOW_FLOW_TLS_H_
