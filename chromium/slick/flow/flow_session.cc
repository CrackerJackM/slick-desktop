// Copyright 2026 Redline Development
// Use of this source code is governed by the GPL-3.0 license that can be
// found in the LICENSE file.

#include "chrome/browser/slick/flow/flow_session.h"

#include <algorithm>
#include <utility>

#include "third_party/boringssl/src/include/openssl/rand.h"
#include "third_party/boringssl/src/include/openssl/sha.h"

namespace slick::flow {

namespace {

Step Close(Problem problem) {
  Step s;
  s.type = Step::Type::kClose;
  s.problem = problem;
  return s;
}

Step Ack(const Bytes& id) {
  Step s;
  s.type = Step::Type::kSend;
  s.wire = {Wire::Type::kAck, id};
  return s;
}

uint64_t ChunksFor(uint64_t size) {
  return std::max<uint64_t>(1, (size + kChunkSize - 1) / kChunkSize);
}

}  // namespace

Bytes RandomId() {
  Bytes id(kIdLength);
  RAND_bytes(id.data(), id.size());
  return id;
}

Bytes Sha256(const Bytes& data) {
  Bytes out(SHA256_DIGEST_LENGTH);
  SHA256(data.data(), data.size(), out.data());
  return out;
}

Wire::Wire() = default;
Wire::Wire(const Wire&) = default;
Wire::Wire(Wire&&) noexcept = default;
Wire& Wire::operator=(const Wire&) = default;
Wire& Wire::operator=(Wire&&) noexcept = default;
Wire::~Wire() = default;
Wire::Wire(Type type, Bytes data) : type(type), data(std::move(data)) {}

Step::Step() = default;
Step::Step(const Step&) = default;
Step::Step(Step&&) noexcept = default;
Step& Step::operator=(const Step&) = default;
Step& Step::operator=(Step&&) noexcept = default;
Step::~Step() = default;

Bytes Wire::Encode() const {
  Cbor::Map map;
  switch (type) {
    case Type::kHello:
      map.emplace("t", Cbor(std::string("hello")));
      map.emplace("v", Cbor(kVersion));
      map.emplace("id", Cbor(data));
      break;
    case Type::kItem:
      map.emplace("t", Cbor(std::string("item")));
      map.emplace("env", Cbor(data));
      break;
    case Type::kAck:
      map.emplace("t", Cbor(std::string("ack")));
      map.emplace("id", Cbor(data));
      break;
    case Type::kPair:
      map.emplace("t", Cbor(std::string("pair")));
      map.emplace("answer", Cbor(data));
      break;
    case Type::kPaired:
      map.emplace("t", Cbor(std::string("paired")));
      break;
  }
  return Cbor(std::move(map)).Encode();
}

std::optional<Wire> Wire::Decode(const Bytes& frame, Problem* problem) {
  *problem = Problem::kMalformed;
  const std::optional<Cbor> map = Cbor::Decode(frame);
  if (!map) {
    return std::nullopt;
  }
  const Cbor* t = map->Find("t");
  const std::string* type = t ? t->AsText() : nullptr;
  if (!type) {
    return std::nullopt;
  }
  const auto bytes = [&](std::string_view key) -> const Bytes* {
    const Cbor* v = map->Find(key);
    return v ? v->AsBytes() : nullptr;
  };
  Wire wire;
  const Bytes* data = nullptr;
  if (*type == "hello") {
    const Cbor* v = map->Find("v");
    const uint64_t* version = v ? v->AsUint() : nullptr;
    data = bytes("id");
    if (!version || !data || data->size() != kIdLength) {
      return std::nullopt;
    }
    if (*version != kVersion) {
      *problem = Problem::kWrongVersion;
      return std::nullopt;
    }
    wire.type = Type::kHello;
  } else if (*type == "item") {
    data = bytes("env");
    wire.type = Type::kItem;
  } else if (*type == "ack") {
    data = bytes("id");
    if (data && data->size() != kIdLength) {
      return std::nullopt;
    }
    wire.type = Type::kAck;
  } else if (*type == "pair") {
    data = bytes("answer");
    wire.type = Type::kPair;
  } else if (*type == "paired") {
    *problem = Problem::kNone;
    return wire;
  }
  if (!data) {
    return std::nullopt;
  }
  wire.data = *data;
  *problem = Problem::kNone;
  return wire;
}

// ---- Files ----------------------------------------------------------------

FilePieces::FilePieces(const Bytes& data,
                       std::string name,
                       std::string mime,
                       std::string kind,
                       uint64_t time)
    : data_(&data), chunks_(ChunksFor(data.size())) {
  head_.id = RandomId();
  head_.time = time;
  head_.kind = std::move(kind);
  head_.name = std::move(name);
  head_.mime = std::move(mime);
  head_.size = data.size();
  head_.chunks = chunks_;
  head_.sha256 = Sha256(data);
}

FilePieces::~FilePieces() = default;

Message FilePieces::At(uint64_t i, uint64_t first_counter) const {
  if (i == 0) {
    Message head = head_;
    head.counter = first_counter;
    return head;
  }
  Message m;
  m.id = head_.id;
  m.counter = first_counter + i;
  m.time = head_.time;
  m.kind = "chunk";
  m.index = i - 1;
  const size_t from = std::min<size_t>((i - 1) * kChunkSize, data_->size());
  const size_t to = std::min<size_t>(from + kChunkSize, data_->size());
  m.body.assign(data_->begin() + from, data_->begin() + to);
  return m;
}

Assembly::Assembly(const Message& head) : head_(head) {}
Assembly::Assembly(const Assembly&) = default;
Assembly::Assembly(Assembly&&) noexcept = default;
Assembly& Assembly::operator=(const Assembly&) = default;
Assembly& Assembly::operator=(Assembly&&) noexcept = default;
Assembly::~Assembly() = default;

Bytes Assembly::TakeData() {
  return std::move(data_);
}

std::optional<Assembly> Assembly::Start(const Message& head, Problem* problem) {
  *problem = Problem::kMalformed;
  if ((head.kind != "file" && head.kind != "image") || !head.size ||
      !head.chunks || !head.sha256 ||
      head.sha256->size() != SHA256_DIGEST_LENGTH || !head.name) {
    return std::nullopt;
  }
  if (*head.size > kLargestFile) {
    *problem = Problem::kTooBig;
    return std::nullopt;
  }
  if (*head.chunks != ChunksFor(*head.size)) {
    return std::nullopt;
  }
  *problem = Problem::kNone;
  return Assembly(head);
}

bool Assembly::Add(const Message& chunk, bool* done, Problem* problem) {
  *done = false;
  *problem = Problem::kMalformed;
  if (chunk.kind != "chunk" || chunk.id != head_.id || chunk.index != next_ ||
      chunk.body.size() > kChunkSize) {
    return false;
  }
  if (data_.size() + chunk.body.size() > *head_.size) {
    *problem = Problem::kTooBig;
    return false;
  }
  data_.insert(data_.end(), chunk.body.begin(), chunk.body.end());
  if (++next_ == *head_.chunks) {
    if (data_.size() != *head_.size || Sha256(data_) != *head_.sha256) {
      *problem = Problem::kTampered;
      return false;
    }
    *done = true;
  }
  *problem = Problem::kNone;
  return true;
}

// ---- Session --------------------------------------------------------------

Session::Session(const Keys& me,
                 const Peer& peer,
                 std::optional<uint64_t> last_counter,
                 Known known)
    : me_(me),
      peer_(peer),
      last_counter_(last_counter),
      known_(std::move(known)) {}

Session::~Session() = default;

Wire Session::Hello() const {
  return {Wire::Type::kHello, me_.id};
}

void Session::CatchUp(std::optional<uint64_t> counter) {
  if (!counter || *counter <= last_counter_.value_or(0)) {
    return;
  }
  last_counter_ = counter;
  if (reached_ && *reached_ < *counter) {
    reached_ = counter;
  }
}

std::vector<Step> Session::Again(const Bytes& envelope) const {
  std::map<Bytes, uint64_t> none;
  const Opened o = Open(envelope, me_, {peer_}, &none);
  if (o.problem != Problem::kNone || o.message.kind == "chunk" ||
      !known_(o.message.id)) {
    return {};
  }
  return {Ack(o.message.id)};
}

std::vector<Step> Session::Take(const Bytes& frame) {
  Problem problem = Problem::kNone;
  const std::optional<Wire> wire = Wire::Decode(frame, &problem);
  if (!wire) {
    file_.reset();
    return {Close(problem)};
  }
  if (!greeted_) {
    // Nothing is accepted before the other side has said who it is, and it
    // must be who the certificate says.
    if (wire->type != Wire::Type::kHello || wire->data != peer_.id) {
      return {Close(Problem::kUnknownSender)};
    }
    greeted_ = true;
    return {};
  }
  if (wire->type == Wire::Type::kAck) {
    Step s;
    s.type = Step::Type::kDelivered;
    s.data = wire->data;
    return {std::move(s)};
  }
  if (wire->type != Wire::Type::kItem) {
    return {Close(Problem::kMalformed)};
  }

  std::map<Bytes, uint64_t> seen;
  if (const auto from = reached_ ? reached_ : last_counter_) {
    seen[peer_.id] = *from;
  }
  Opened opened = Open(wire->data, me_, {peer_}, &seen);
  if (opened.problem == Problem::kReplayed) {
    // Sent again after a dropped connection. It changes nothing, a file half
    // way included.
    return Again(wire->data);
  }
  if (opened.problem != Problem::kNone) {
    file_.reset();
    return {Close(opened.problem)};
  }
  reached_ = seen[peer_.id];
  Message& message = opened.message;

  if (message.kind == "file" || message.kind == "image") {
    file_ = Assembly::Start(message, &problem);
    if (!file_) {
      return {Close(problem)};
    }
    return {};
  }
  if (message.kind == "chunk") {
    bool done = false;
    if (!file_ || !file_->Add(message, &done, &problem)) {
      file_.reset();
      return {Close(problem == Problem::kNone ? Problem::kMalformed : problem)};
    }
    if (!done) {
      return {};
    }
    Step s;
    s.type = Step::Type::kReceivedFile;
    s.message = file_->head();
    s.data = file_->TakeData();
    file_.reset();
    last_counter_ = reached_;
    Step ack = Ack(s.message.id);
    return {std::move(s), std::move(ack)};
  }
  // A new item while a file is half way means the file was given up.
  file_.reset();
  last_counter_ = reached_;
  Step s;
  s.type = Step::Type::kReceived;
  s.message = std::move(message);
  Step ack = Ack(s.message.id);
  return {std::move(s), std::move(ack)};
}

}  // namespace slick::flow
