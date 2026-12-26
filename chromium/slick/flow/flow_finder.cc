// Copyright 2026 Redline Development
// Use of this source code is governed by the GPL-3.0 license that can be
// found in the LICENSE file.

#include "chrome/browser/slick/flow/flow_finder.h"

#include <algorithm>
#include <utility>

namespace slick::flow {

namespace {

constexpr uint16_t kTypeA = 1;
constexpr uint16_t kTypePtr = 12;
constexpr uint16_t kTypeSrv = 33;
constexpr size_t kMaxRecords = 200;

using Name = std::vector<std::string>;

std::string Lower(std::string s) {
  std::ranges::transform(s, s.begin(), [](char c) {
    return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
  });
  return s;
}

Name Lower(Name name) {
  for (std::string& label : name) {
    label = Lower(std::move(label));
  }
  return name;
}

const Name& Service() {
  static const Name* const name = new Name{"_slickflow", "_tcp", "local"};
  return *name;
}

// Reads a packet from the front. Any step past the end makes it fail for good.
class Reader {
 public:
  explicit Reader(const Bytes& data) : data_(data) {}

  bool ok() const { return ok_; }
  size_t at() const { return at_; }
  void Seek(size_t at) {
    at_ = at;
    ok_ = ok_ && at <= data_.size();
  }
  uint8_t U8() {
    if (!ok_ || at_ >= data_.size()) {
      ok_ = false;
      return 0;
    }
    return data_[at_++];
  }
  uint16_t U16() {
    const uint16_t high = U8();
    return static_cast<uint16_t>(high << 8 | U8());
  }
  void Skip(size_t n) { Seek(at_ + n); }

  Name ReadName() {
    Name out;
    size_t after = 0;
    bool jumped = false;
    size_t length = 0;
    // Each jump must go backwards, so a loop is impossible.
    size_t limit = at_;
    while (ok_) {
      const uint8_t n = U8();
      if (n == 0) {
        break;
      }
      if ((n & 0xc0) == 0xc0) {
        const size_t to = static_cast<size_t>(n & 0x3f) << 8 | U8();
        if (!jumped) {
          after = at_;
          jumped = true;
        }
        if (to >= limit) {
          ok_ = false;
          break;
        }
        limit = to;
        Seek(to);
        continue;
      }
      length += n + 1u;
      if ((n & 0xc0) != 0 || length > 255) {
        ok_ = false;
        break;
      }
      std::string label;
      for (uint8_t i = 0; i < n; ++i) {
        label.push_back(static_cast<char>(U8()));
      }
      out.push_back(std::move(label));
    }
    if (jumped && ok_) {
      Seek(after);
    }
    return out;
  }

 private:
  const Bytes& data_;
  size_t at_ = 0;
  bool ok_ = true;
};

void PutU16(Bytes* out, uint16_t v) {
  out->push_back(static_cast<uint8_t>(v >> 8));
  out->push_back(static_cast<uint8_t>(v));
}

}  // namespace

Found::Found() = default;
Found::Found(const Found&) = default;
Found::Found(Found&&) noexcept = default;
Found& Found::operator=(const Found&) = default;
Found& Found::operator=(Found&&) noexcept = default;
Found::~Found() = default;

Bytes FinderQuestion() {
  Bytes out;
  // Id, flags, one question, no records.
  for (uint16_t v : {0, 0, 1, 0, 0, 0}) {
    PutU16(&out, v);
  }
  for (const std::string& label : Service()) {
    out.push_back(static_cast<uint8_t>(label.size()));
    out.insert(out.end(), label.begin(), label.end());
  }
  out.push_back(0);
  PutU16(&out, kTypePtr);
  PutU16(&out, 0x8001);  // the internet class, answer straight to us
  return out;
}

std::vector<Found> ReadFinderAnswer(const Bytes& packet) {
  Reader r(packet);
  r.U16();
  const uint16_t flags = r.U16();
  const size_t questions = r.U16();
  const size_t records = size_t{r.U16()} + r.U16() + r.U16();
  if (!r.ok() || !(flags & 0x8000) || questions > 16 || records > kMaxRecords) {
    return {};
  }
  for (size_t i = 0; i < questions && r.ok(); ++i) {
    r.ReadName();
    r.Skip(4);
  }
  struct Server {
    std::string instance;
    Name host;
    uint16_t port;
  };
  std::vector<Server> servers;
  std::map<Name, std::string> addresses;
  for (size_t i = 0; i < records && r.ok(); ++i) {
    Name name = r.ReadName();
    const uint16_t type = r.U16();
    r.Skip(6);  // class and lifetime
    const size_t size = r.U16();
    const size_t end = r.at() + size;
    if (!r.ok() || end > packet.size()) {
      break;
    }
    if (type == kTypeSrv && name.size() == Service().size() + 1 &&
        Lower(Name(name.begin() + 1, name.end())) == Service()) {
      r.Skip(4);  // priority and weight
      const uint16_t port = r.U16();
      Name host = Lower(r.ReadName());
      if (r.ok() && port != 0) {
        servers.push_back({name.front(), std::move(host), port});
      }
    } else if (type == kTypeA && size == 4) {
      std::string address;
      for (int n = 0; n < 4; ++n) {
        address += (n ? "." : "") + std::to_string(r.U8());
      }
      addresses.try_emplace(Lower(std::move(name)), std::move(address));
    }
    r.Seek(end);
  }
  std::vector<Found> out;
  for (Server& s : servers) {
    const auto it = addresses.find(s.host);
    if (it != addresses.end()) {
      Found f;
      f.name = std::move(s.instance);
      f.address = it->second;
      f.port = s.port;
      out.push_back(std::move(f));
    }
  }
  return out;
}

}  // namespace slick::flow
