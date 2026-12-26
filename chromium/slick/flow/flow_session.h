// Copyright 2026 Redline Development
// Use of this source code is governed by the GPL-3.0 license that can be
// found in the LICENSE file.

// What travels on a Flow connection between paired devices, and what one end
// does with each frame. No sockets here: the engine feeds it frames and carries
// out what it returns. Same rules as the iPhone app's FlowSession.

#ifndef CHROME_BROWSER_SLICK_FLOW_FLOW_SESSION_H_
#define CHROME_BROWSER_SLICK_FLOW_FLOW_SESSION_H_

#include <functional>

#include "base/memory/raw_ptr.h"
#include "chrome/browser/slick/flow/flow_core.h"

namespace slick::flow {

inline constexpr uint64_t kLargestFile = 100ull * 1024 * 1024;

Bytes RandomId();
Bytes Sha256(const Bytes& data);

// One frame's content. "t" in the CBOR map says which kind it is.
struct Wire {
  enum class Type { kHello, kItem, kAck, kPair, kPaired };
  Wire();
  Wire(const Wire&);
  Wire(Wire&&) noexcept;
  Wire& operator=(const Wire&);
  Wire& operator=(Wire&&) noexcept;
  ~Wire();
  Wire(Type type, Bytes data);

  Type type = Type::kPaired;
  // hello and ack: an id. item: the envelope. pair: the answer.
  Bytes data;

  Bytes Encode() const;
  static std::optional<Wire> Decode(const Bytes& frame, Problem* problem);
};

// Cuts a file into the message that announces it and one message per megabyte.
class FilePieces {
 public:
  // `data` must outlive this. `kind` is "file" or "image".
  FilePieces(const Bytes& data,
             std::string name,
             std::string mime,
             std::string kind,
             uint64_t time);
  ~FilePieces();
  FilePieces(const FilePieces&) = delete;
  FilePieces& operator=(const FilePieces&) = delete;

  // How many messages there are, the first one included.
  uint64_t count() const { return chunks_ + 1; }
  Message At(uint64_t i, uint64_t first_counter) const;

 private:
  const raw_ptr<const Bytes> data_;
  uint64_t chunks_;
  Message head_;
};

// Puts a file back together. Hands it over only when every chunk came, in
// order, and the whole matches its hash.
class Assembly {
 public:
  Assembly(const Assembly&);
  Assembly(Assembly&&) noexcept;
  Assembly& operator=(const Assembly&);
  Assembly& operator=(Assembly&&) noexcept;
  ~Assembly();

  static std::optional<Assembly> Start(const Message& head, Problem* problem);
  // Returns false when the chunk does not belong. `done` is set after the last.
  bool Add(const Message& chunk, bool* done, Problem* problem);
  const Message& head() const { return head_; }
  Bytes TakeData();

 private:
  explicit Assembly(const Message& head);
  Message head_;
  Bytes data_;
  uint64_t next_ = 0;
};

struct Step {
  Step();
  Step(const Step&);
  Step(Step&&) noexcept;
  Step& operator=(const Step&);
  Step& operator=(Step&&) noexcept;
  ~Step();

  enum class Type {
    kSend,          // reply on this connection: `wire`
    kReceived,      // a whole item that is not a file: `message`
    kReceivedFile,  // a whole file or image, hash checked: `message`, `data`
    kDelivered,     // the other side has `data` (an id): drop it from the outbox
    kClose,         // break the connection: `problem`
  };
  Type type = Type::kClose;
  Wire wire;
  Message message;
  Bytes data;
  Problem problem = Problem::kNone;
};

class Session {
 public:
  // Whether an item was accepted before. When one comes again its ack was
  // lost, so it is confirmed again instead of ignored.
  using Known = std::function<bool(const Bytes& id)>;

  // `peer` is the device whose certificate the connection was pinned to.
  Session(const Keys& me,
          const Peer& peer,
          std::optional<uint64_t> last_counter,
          Known known);
  ~Session();
  Session(const Session&) = delete;
  Session& operator=(const Session&) = delete;

  Wire Hello() const;
  std::vector<Step> Take(const Bytes& frame);
  // Another connection to the same device may have accepted items meanwhile.
  void CatchUp(std::optional<uint64_t> counter);

  const Peer& peer() const { return peer_; }
  bool greeted() const { return greeted_; }
  // Counter of the last whole item accepted. It does not move while a file is
  // half way, so a file cut off can be sent again from its start.
  std::optional<uint64_t> last_counter() const { return last_counter_; }

 private:
  std::vector<Step> Again(const Bytes& envelope) const;

  const Keys me_;
  const Peer peer_;
  std::optional<uint64_t> last_counter_;
  // Highest counter accepted on this connection, chunks included.
  std::optional<uint64_t> reached_;
  bool greeted_ = false;
  std::optional<Assembly> file_;
  const Known known_;
};

}  // namespace slick::flow

#endif  // CHROME_BROWSER_SLICK_FLOW_FLOW_SESSION_H_
