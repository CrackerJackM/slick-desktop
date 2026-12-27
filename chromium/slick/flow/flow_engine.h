// Copyright 2026 Redline Development
// Use of this source code is governed by the GPL-3.0 license that can be
// found in the LICENSE file.

// Slick Flow on this computer: who is paired, what waits to be delivered, what
// arrived, and every connection's course from handshake to items. It touches
// no socket, file or screen itself; `Host` does that. Everything runs on one
// thread.

#ifndef CHROME_BROWSER_SLICK_FLOW_FLOW_ENGINE_H_
#define CHROME_BROWSER_SLICK_FLOW_FLOW_ENGINE_H_

#include <functional>
#include <memory>
#include <set>

#include "base/memory/raw_ptr.h"
#include "chrome/browser/slick/flow/flow_core.h"
#include "chrome/browser/slick/flow/flow_finder.h"
#include "chrome/browser/slick/flow/flow_session.h"
#include "chrome/browser/slick/flow/flow_tls.h"

namespace slick::flow {

inline constexpr uint64_t kItemLifeSeconds = 30 * 86400;
inline constexpr uint64_t kConfirmLifeSeconds = 300;

struct Item {
  Item();
  Item(const Item&);
  Item(Item&&) noexcept;
  Item& operator=(const Item&);
  Item& operator=(Item&&) noexcept;
  ~Item();

  Bytes id;
  Bytes peer;
  bool mine = false;
  bool delivered = false;
  uint64_t date = 0;
  std::string kind;  // link, tab, text, file, image
  std::string text;  // the address or text, or the file's name
  uint64_t size = 0;
  std::string file;  // where a received file was kept
};

// Another computer signed in to the same Slick account.
struct AccountDevice {
  AccountDevice();
  AccountDevice(const AccountDevice&);
  AccountDevice(AccountDevice&&) noexcept;
  AccountDevice& operator=(const AccountDevice&);
  AccountDevice& operator=(AccountDevice&&) noexcept;
  ~AccountDevice();

  std::string device;  // what the account server calls it
  std::string name;
  Bytes card;  // its Engine::Card()
};

class Engine {
 public:
  using LinkId = int;

  class Host {
   public:
    virtual ~Host() = default;

    virtual uint64_t Now() = 0;
    // Holds private keys, so it must be stored encrypted. True once on disk.
    virtual bool SaveState(const Bytes& state) = 0;
    // Messages already sealed for another device, one file each.
    virtual bool WriteSealed(const std::string& name, const Bytes& bytes) = 0;
    virtual std::optional<Bytes> ReadSealed(const std::string& name) = 0;
    virtual void EraseSealed(const std::string& name) = 0;
    // Puts a received file in Downloads under a safe name and returns where.
    virtual std::optional<std::string> KeepFile(const std::string& name,
                                                const Bytes& data) = 0;
    // The item it belongs to could not be kept after all.
    virtual void DropFile(const std::string& file) = 0;

    // Opens a connection. Answer with Connected() or Closed(), never from
    // inside this call.
    virtual void Dial(LinkId link, const std::string& address, uint16_t port) = 0;
    // Call Wrote() once everything handed over so far has gone out, never from
    // inside this call.
    virtual void Write(LinkId link, const Bytes& bytes) = 0;
    // Sends what was already handed over, then closes. The engine wants no
    // more calls about this link.
    virtual void Close(LinkId link) = 0;

    // Passes a sealed message to the account server, for `device`. Answer with
    // Relayed(), never from inside this call.
    virtual void Relay(const std::string& device,
                       const std::string& file,
                       const Bytes& envelope) = 0;

    // Something the screens show is different now.
    virtual void Changed() = 0;
    virtual void Arrived(const Item& item) = 0;
  };

  // `state` is what SaveState() last got, or empty the first time.
  Engine(Host* host, std::string device_name, const Bytes& state);
  ~Engine();
  Engine(const Engine&) = delete;
  Engine& operator=(const Engine&) = delete;

  // False if saved state was there but could not be read. The engine then does
  // nothing, rather than write over keys and items it doesn't understand.
  bool usable() const { return usable_; }

  // ---- What the screens show ----
  const std::vector<Peer>& peers() const { return peers_; }
  const std::vector<Peer>& account() const { return account_; }
  bool IsAccount(const Bytes& peer) const;
  // Whether what is sent to the account's computers leaves right away.
  bool account_ready() const { return account_ready_; }
  const std::vector<Item>& items() const { return items_; }
  bool IsOnline(const Bytes& peer) const;
  std::set<std::string> SealedNames() const;

  // ---- Pairing ----
  // Text for the QR code. `reach` is how a phone can get to this computer.
  std::string MakeOffer(std::vector<std::string> reach);
  void CancelPairing();
  bool offering() const { return offer_.has_value(); }
  uint64_t offer_expires() const { return offer_ ? offer_->expires : 0; }
  // Set once a phone answered, until the person confirms or cancels.
  const Peer* asking() const { return asking_ ? &*asking_ : nullptr; }
  const std::string& check_code() const { return check_code_; }
  // The person saw the same digits on both screens.
  bool ConfirmPairing();
  void Remove(Bytes peer);

  // ---- Computers on the same Slick account ----
  // They need no pairing: each reads the others' cards from a list that is
  // sealed with a key only the account's own computers have. What they send one
  // another goes through the account server, sealed exactly as it would be for
  // a paired phone, so the server can neither read nor change it.
  Bytes Card() const;
  // Who is on the account now; empty when signed out. What still waits for a
  // computer that is no longer there is dropped. The host calls this once this
  // computer's own card is in the list, since others refuse it before that.
  void SetAccount(const std::vector<AccountDevice>& devices);
  enum class Relay {
    kSent,
    kNotThisOne,  // its computer's mailbox is full, or it just left
    kFailed,      // nothing gets through
  };
  // After anything but kSent, what is held back goes out at the next
  // SetAccount().
  void Relayed(const std::string& file, Relay how);
  enum class Taken {
    kDone,     // finished with: this message, and earlier ones that were kMore
    kMore,     // part of a file; keep it at the server until kDone
    kUnknown,  // from a computer that isn't on the list
    kFailed,   // could not be kept; start again later from the oldest message
  };
  Taken TakeRelayed(const Bytes& envelope);

  // ---- Sending. False if it could not be kept until it's delivered. ----
  bool SendText(const Bytes& peer, const std::string& kind, const std::string& text);
  bool SendFile(const Bytes& peer,
                const Bytes& data,
                const std::string& name,
                const std::string& mime,
                bool is_image);
  // By value, because the caller may well hand over part of the item itself.
  // Takes an item off the list. One that hasn't been delivered is not sent.
  void Forget(Bytes item, Bytes peer, bool mine);

  // ---- What happens on the network ----
  // Someone connected to us. False if there is no room for more strangers.
  std::optional<LinkId> Accepted();
  void Connected(LinkId link);
  void Received(LinkId link, const Bytes& bytes);
  void Wrote(LinkId link);
  void Closed(LinkId link);
  void Saw(const std::vector<Found>& found);
  // Whether it is worth looking for devices at all just now.
  bool WantsToFind() const;
  // Call every few seconds.
  void Tick();

 private:
  struct Waiting {
    Waiting();
    Waiting(const Waiting&);
    Waiting(Waiting&&) noexcept;
    Waiting& operator=(const Waiting&);
    Waiting& operator=(Waiting&&) noexcept;
    ~Waiting();

    Bytes to;
    Bytes id;
    std::string file;
    uint64_t added = 0;
  };
  struct Link;
  struct Tries {
    int count = 0;
    uint64_t next = 0;
  };

  bool Load(const Bytes& state);
  bool Save();
  void Tidy();
  const Peer* FindPeer(const Bytes& id) const;
  const Peer* FindByFingerprint(const Bytes& print) const;
  bool Accepts(const Bytes& fingerprint, bool opened_here) const;

  bool Queue(const Peer& peer,
             Item item,
             uint64_t count,
             const std::function<Message(uint64_t, uint64_t)>& make);
  // Takes matching sealed messages out of the outbox. Their files are erased
  // only after the new state is on disk.
  std::vector<std::string> Take(const std::function<bool(const Waiting&)>& gone);
  void Erase(const std::vector<std::string>& files);
  void Delivered(const Bytes& id, const Bytes& peer);
  bool Keep(const Message& message, const std::string& file, const Session& session);

  Link* Add(bool opened_here);
  Link* Get(LinkId id);
  bool Greeted(LinkId id);
  void Send(Link* link, const Wire& wire);
  void Flush(Link* link);
  void Drop(LinkId id);
  void TakeFrame(LinkId id, const Bytes& frame);
  void TakePairAnswer(LinkId id, const Bytes& answer);
  void Pump(const Bytes& peer);
  void PumpAccount();

  const raw_ptr<Host> host_;
  const std::string name_;
  bool usable_ = false;

  Keys keys_;
  TlsIdentity identity_;
  std::vector<Peer> peers_;
  std::vector<Peer> account_;
  std::map<Bytes, std::string> routes_;  // the server's name for each of them
  // Files from them that are half way.
  std::map<Bytes, std::unique_ptr<Session>> relayed_;
  bool account_ready_ = false;
  std::set<Bytes> held_back_;  // computers whose mailbox takes nothing now
  std::string relaying_;  // the sealed file being handed to the server
  std::vector<Item> items_;
  std::vector<Waiting> waiting_;
  std::map<Bytes, uint64_t> sent_counters_;
  std::map<Bytes, uint64_t> last_counters_;
  // Ids of accepted items, newest last, so a repeat is confirmed again.
  std::vector<Bytes> accepted_;

  std::optional<Offer> offer_;
  std::optional<Peer> asking_;
  std::string check_code_;
  uint64_t asked_at_ = 0;
  LinkId asking_link_ = 0;

  LinkId next_link_ = 1;
  std::map<LinkId, std::unique_ptr<Link>> links_;
  std::map<Bytes, LinkId> live_;  // greeted connection per device
  std::map<std::string, Tries> tries_;
  std::map<std::string, Bytes> owners_;  // which device a network name is
};

}  // namespace slick::flow

#endif  // CHROME_BROWSER_SLICK_FLOW_FLOW_ENGINE_H_
