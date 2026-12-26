// Copyright 2026 Redline Development
// Use of this source code is governed by the GPL-3.0 license that can be
// found in the LICENSE file.

#include "chrome/browser/slick/flow/flow_tls.h"

#include <algorithm>
#include <array>
#include <initializer_list>
#include <string_view>
#include <utility>

#include "chrome/browser/slick/flow/flow_session.h"
#include "third_party/boringssl/src/include/openssl/bio.h"
#include "third_party/boringssl/src/include/openssl/bytestring.h"
#include "third_party/boringssl/src/include/openssl/digest.h"
#include "third_party/boringssl/src/include/openssl/ec_key.h"
#include "third_party/boringssl/src/include/openssl/err.h"
#include "third_party/boringssl/src/include/openssl/evp.h"
#include "third_party/boringssl/src/include/openssl/mem.h"
#include "third_party/boringssl/src/include/openssl/nid.h"
#include "third_party/boringssl/src/include/openssl/pool.h"
#include "third_party/boringssl/src/include/openssl/rand.h"
#include "third_party/boringssl/src/include/openssl/ssl.h"

namespace slick::flow {

namespace {

// ---- A minimal certificate, the same shape the iPhone makes ----------------

Bytes Der(uint8_t tag, std::initializer_list<Bytes> parts) {
  Bytes content;
  for (const Bytes& p : parts) {
    content.insert(content.end(), p.begin(), p.end());
  }
  const size_t n = content.size();
  Bytes out = {tag};
  if (n < 0x80) {
    out.push_back(static_cast<uint8_t>(n));
  } else if (n < 0x100) {
    out.push_back(0x81);
    out.push_back(static_cast<uint8_t>(n));
  } else {
    out.push_back(0x82);
    out.push_back(static_cast<uint8_t>(n >> 8));
    out.push_back(static_cast<uint8_t>(n));
  }
  out.insert(out.end(), content.begin(), content.end());
  return out;
}

Bytes Text(std::string_view s) {
  return Bytes(s.begin(), s.end());
}

// YYMMDDHHMMSSZ, worked out here because the C library's version of this
// differs between systems.
Bytes UtcTime(uint64_t seconds) {
  uint64_t days = seconds / 86400;
  const uint64_t rest = seconds % 86400;
  // Days since 1970 to a date (Howard Hinnant's civil_from_days).
  days += 719468;
  const uint64_t era = days / 146097;
  const uint64_t doe = days - era * 146097;
  const uint64_t yoe =
      (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  const uint64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  const uint64_t mp = (5 * doy + 2) / 153;
  const uint64_t day = doy - (153 * mp + 2) / 5 + 1;
  const uint64_t month = mp < 10 ? mp + 3 : mp - 9;
  const uint64_t year = yoe + era * 400 + (month <= 2 ? 1 : 0);
  Bytes out;
  for (uint64_t v : std::initializer_list<uint64_t>{
           year % 100, month, day, rest / 3600, rest / 60 % 60, rest % 60}) {
    out.push_back(static_cast<uint8_t>('0' + v / 10));
    out.push_back(static_cast<uint8_t>('0' + v % 10));
  }
  out.push_back('Z');
  return out;
}

Bytes TakeCbb(CBB* cbb) {
  uint8_t* data = nullptr;
  size_t size = 0;
  if (!CBB_finish(cbb, &data, &size)) {
    return {};
  }
  bssl::UniquePtr<uint8_t> owned(data);
  Bytes out(size);
  CBS cbs;
  CBS_init(&cbs, data, size);
  CBS_copy_bytes(&cbs, out.data(), out.size());
  return out;
}

bssl::UniquePtr<EVP_PKEY> ParseKey(const Bytes& der) {
  CBS cbs;
  CBS_init(&cbs, der.data(), der.size());
  return bssl::UniquePtr<EVP_PKEY>(EVP_parse_private_key(&cbs));
}

}  // namespace

TlsIdentity::TlsIdentity() = default;
TlsIdentity::TlsIdentity(const TlsIdentity&) = default;
TlsIdentity::TlsIdentity(TlsIdentity&&) noexcept = default;
TlsIdentity& TlsIdentity::operator=(const TlsIdentity&) = default;
TlsIdentity& TlsIdentity::operator=(TlsIdentity&&) noexcept = default;
TlsIdentity::~TlsIdentity() = default;
TlsIdentity::TlsIdentity(Bytes private_key, Bytes certificate)
    : private_key(std::move(private_key)),
      certificate(std::move(certificate)) {}

TlsIdentity TlsIdentity::Generate(uint64_t now) {
  bssl::UniquePtr<EC_KEY> ec(EC_KEY_new_by_curve_name(NID_X9_62_prime256v1));
  bssl::UniquePtr<EVP_PKEY> key(EVP_PKEY_new());
  if (!ec || !key || !EC_KEY_generate_key(ec.get()) ||
      !EVP_PKEY_set1_EC_KEY(key.get(), ec.get())) {
    return {};
  }
  TlsIdentity out;
  bssl::ScopedCBB secret;
  bssl::ScopedCBB open;
  if (!CBB_init(secret.get(), 256) ||
      !EVP_marshal_private_key(secret.get(), key.get()) ||
      !CBB_init(open.get(), 128) ||
      !EVP_marshal_public_key(open.get(), key.get())) {
    return {};
  }
  out.private_key = TakeCbb(secret.get());
  const Bytes public_key = TakeCbb(open.get());

  Bytes serial(8);
  RAND_bytes(serial.data(), serial.size());
  serial[0] = (serial[0] & 0x7f) | 0x01;
  const Bytes algorithm = Der(
      0x30, {{0x06, 0x08, 0x2A, 0x86, 0x48, 0xCE, 0x3D, 0x04, 0x03, 0x02}});
  const Bytes who = Der(
      0x30, {Der(0x31, {Der(0x30, {{0x06, 0x03, 0x55, 0x04, 0x03},
                                   Der(0x0C, {Text("Slick Flow")})})})});
  // 99991231235959Z is how a certificate says it has no end date.
  const Bytes validity = Der(0x30, {Der(0x17, {UtcTime(now - 86400)}),
                                    Der(0x18, {Text("99991231235959Z")})});
  const Bytes body = Der(0x30, {Der(0x02, {serial}), algorithm, who, validity,
                                who, public_key});

  bssl::ScopedEVP_MD_CTX sign;
  Bytes signature(EVP_PKEY_size(key.get()));
  size_t length = signature.size();
  if (!EVP_DigestSignInit(sign.get(), nullptr, EVP_sha256(), nullptr,
                          key.get()) ||
      !EVP_DigestSign(sign.get(), signature.data(), &length, body.data(),
                      body.size())) {
    return {};
  }
  signature.resize(length);
  out.certificate =
      Der(0x30, {body, algorithm, Der(0x03, {{0x00}, signature})});
  return out;
}

Bytes TlsIdentity::Fingerprint() const {
  return Sha256(certificate);
}

// ---- The connection --------------------------------------------------------

TlsLink::TlsLink() = default;
TlsLink::~TlsLink() = default;

std::unique_ptr<TlsLink> TlsLink::Create(const TlsIdentity& identity,
                                         bool opened_here,
                                         Accepts accepts) {
  std::unique_ptr<TlsLink> link(new TlsLink);
  link->accepts_ = std::move(accepts);
  link->context_.reset(SSL_CTX_new(TLS_with_buffers_method()));
  SSL_CTX* context = link->context_.get();
  const bssl::UniquePtr<EVP_PKEY> key = ParseKey(identity.private_key);
  const bssl::UniquePtr<CRYPTO_BUFFER> certificate(
      CRYPTO_BUFFER_new(identity.certificate.data(),
                        identity.certificate.size(), nullptr));
  if (!context || !key || !certificate) {
    return nullptr;
  }
  std::array<CRYPTO_BUFFER*, 1> chain = {certificate.get()};
  if (!SSL_CTX_set_min_proto_version(context, TLS1_3_VERSION) ||
      !SSL_CTX_set_max_proto_version(context, TLS1_3_VERSION) ||
      !SSL_CTX_set_chain_and_key(context, chain.data(), chain.size(),
                                 key.get(), nullptr)) {
    return nullptr;
  }
  // Every connection proves both certificates again, rather than leaning on
  // an earlier one.
  SSL_CTX_set_options(context, SSL_OP_NO_TICKET);
  SSL_CTX_set_session_cache_mode(context, SSL_SESS_CACHE_OFF);
  SSL_CTX_set_custom_verify(
      context, SSL_VERIFY_PEER | SSL_VERIFY_FAIL_IF_NO_PEER_CERT,
      &TlsLink::Verify);

  link->ssl_.reset(SSL_new(context));
  SSL* ssl = link->ssl_.get();
  if (!ssl) {
    return nullptr;
  }
  SSL_set_app_data(ssl, link.get());
  SSL_set_bio(ssl, BIO_new(BIO_s_mem()), BIO_new(BIO_s_mem()));
  if (opened_here) {
    SSL_set_connect_state(ssl);
  } else {
    SSL_set_accept_state(ssl);
  }
  return link;
}

// static
ssl_verify_result_t TlsLink::Verify(SSL* ssl, uint8_t* alert) {
  auto* link = static_cast<TlsLink*>(SSL_get_app_data(ssl));
  const STACK_OF(CRYPTO_BUFFER)* chain = SSL_get0_peer_certificates(ssl);
  if (chain && sk_CRYPTO_BUFFER_num(chain) > 0) {
    const CRYPTO_BUFFER* leaf = sk_CRYPTO_BUFFER_value(chain, 0);
    Bytes print(EVP_MAX_MD_SIZE);
    unsigned int size = 0;
    if (EVP_Digest(CRYPTO_BUFFER_data(leaf), CRYPTO_BUFFER_len(leaf),
                   print.data(), &size, EVP_sha256(), nullptr)) {
      print.resize(size);
      if (link->accepts_(print)) {
        link->fingerprint_ = std::move(print);
        return ssl_verify_ok;
      }
    }
  }
  *alert = SSL_AD_CERTIFICATE_UNKNOWN;
  return ssl_verify_invalid;
}

bool TlsLink::Handshake() {
  ERR_clear_error();
  const int result = SSL_do_handshake(ssl_.get());
  if (result == 1) {
    ready_ = true;
    return true;
  }
  const int error = SSL_get_error(ssl_.get(), result);
  return error == SSL_ERROR_WANT_READ || error == SSL_ERROR_WANT_WRITE;
}

bool TlsLink::Start() {
  return Handshake();
}

bool TlsLink::Receive(const Bytes& bytes, Bytes* plain) {
  if (!bytes.empty() &&
      BIO_write(SSL_get_rbio(ssl_.get()), bytes.data(),
                static_cast<int>(bytes.size())) !=
          static_cast<int>(bytes.size())) {
    return false;
  }
  if (!ready_ && !Handshake()) {
    return false;
  }
  while (ready_) {
    Bytes piece(16384);
    ERR_clear_error();
    const int n =
        SSL_read(ssl_.get(), piece.data(), static_cast<int>(piece.size()));
    if (n <= 0) {
      return SSL_get_error(ssl_.get(), n) == SSL_ERROR_WANT_READ;
    }
    plain->insert(plain->end(), piece.begin(), piece.begin() + n);
  }
  return true;
}

bool TlsLink::Send(const Bytes& plain) {
  ERR_clear_error();
  return ready_ && SSL_write(ssl_.get(), plain.data(),
                             static_cast<int>(plain.size())) ==
                       static_cast<int>(plain.size());
}

void TlsLink::Finish() {
  if (ready_) {
    ERR_clear_error();
    SSL_shutdown(ssl_.get());
  }
}

Bytes TlsLink::TakeOutgoing() {
  BIO* out = SSL_get_wbio(ssl_.get());
  Bytes bytes(BIO_pending(out));
  if (!bytes.empty()) {
    BIO_read(out, bytes.data(), static_cast<int>(bytes.size()));
  }
  return bytes;
}

}  // namespace slick::flow
