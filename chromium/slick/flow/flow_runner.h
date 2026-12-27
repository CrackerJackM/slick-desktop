// Copyright 2026 Redline Development
// Use of this source code is governed by the GPL-3.0 license that can be
// found in the LICENSE file.

// Gives the Flow engine its sockets, files and clock. Lives on a thread of its
// own, where it may wait for the disk. Everything it says to the rest of the
// browser goes through callbacks that hop to the UI thread.

#ifndef CHROME_BROWSER_SLICK_FLOW_FLOW_RUNNER_H_
#define CHROME_BROWSER_SLICK_FLOW_FLOW_RUNNER_H_

#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/containers/circular_deque.h"
#include "base/files/file_path.h"
#include "base/functional/callback.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "base/values.h"
#include "chrome/browser/slick/flow/flow_engine.h"

namespace net {
class DrainableIOBuffer;
class IOBufferWithSize;
class StreamSocket;
class TCPServerSocket;

}  // namespace net

namespace os_crypt_async {
class Encryptor;
}

namespace slick::flow {

class FlowRunner : public Engine::Host {
 public:
  // What the Flow page and the menus show.
  using StateCallback = base::RepeatingCallback<void(base::DictValue)>;
  // An item came in: who from, what kind, and its text or file name.
  using ArrivedCallback = base::RepeatingCallback<
      void(std::string from, std::string kind, std::string text)>;
  // Something was handed to Flow: who for, and whether it is on its way (1),
  // waiting for the device (0), waiting for the account server (2), or could
  // not be kept (-1).
  using SentCallback = base::RepeatingCallback<void(std::string to, int how)>;

  // This computer's entry in its Slick account's list of computers.
  using CardCallback = base::RepeatingCallback<void(Bytes card)>;
  // A sealed message for the account server. Answer with Relayed().
  using RelayCallback = base::RepeatingCallback<
      void(std::string device, std::string file, Bytes envelope)>;

  FlowRunner(base::FilePath folder,
             std::string device_name,
             scoped_refptr<os_crypt_async::Encryptor> encryptor,
             StateCallback changed,
             ArrivedCallback arrived,
             SentCallback sent,
             CardCallback card,
             RelayCallback relay);
  FlowRunner(const FlowRunner&) = delete;
  FlowRunner& operator=(const FlowRunner&) = delete;
  ~FlowRunner() override;

  // Everything below runs on the runner's own thread.
  void Start(base::FilePath downloads);
  void SetDownloads(base::FilePath downloads);
  // While the Flow page is open, devices are looked for more often.
  void SetWatched(bool watched);
  void StartLinking();
  void CancelLinking();
  void ConfirmLinking();
  void RemoveDevice(std::string peer);
  void SendText(std::string peer, std::string kind, std::string text);
  void SendFiles(std::string peer, std::vector<base::FilePath> files);
  void ForgetItem(std::string item, std::string peer, bool mine);
  // See Engine.
  void SetAccount(std::vector<AccountDevice> devices);
  void Relayed(std::string file, Engine::Relay how);
  Engine::Taken TakeRelayed(Bytes envelope);
  // Forgets every device, item and key.
  void Reset();
  // The whole text of an item, or where its file is. Empty if it's gone.
  std::string ItemText(std::string item, std::string peer, bool mine);
  base::FilePath ItemFile(std::string item, std::string peer, bool mine);

  // Engine::Host:
  uint64_t Now() override;
  bool SaveState(const Bytes& state) override;
  bool WriteSealed(const std::string& name, const Bytes& bytes) override;
  std::optional<Bytes> ReadSealed(const std::string& name) override;
  void EraseSealed(const std::string& name) override;
  std::optional<std::string> KeepFile(const std::string& name,
                                      const Bytes& data) override;
  void DropFile(const std::string& file) override;
  void Dial(int link, const std::string& address, uint16_t port) override;
  void Write(int link, const Bytes& bytes) override;
  void Close(int link) override;
  void Relay(const std::string& device,
             const std::string& file,
             const Bytes& envelope) override;
  void Changed() override;
  void Arrived(const Item& item) override;

 private:
  struct Connection;
  struct Search;

  void Open();
  const Item* FindItem(const std::string& item,
                       const std::string& peer,
                       bool mine) const;
  std::string NameOf(const Bytes& peer) const;
  int HowSent(const Bytes& peer) const;
  void SendState();

  void Tick();
  void Listen();
  void StopListening();
  void Accept();
  void OnAccept(int result);
  std::vector<std::string> Reach(uint16_t port) const;

  void OnConnect(int link, int result);
  void Read(int link);
  void OnRead(int link, int result);
  void WriteMore(int link);
  void OnWrite(int link, int result);
  // Lets go of a connection. The engine hears of it unless it asked for it.
  void End(int link);

  void Look();
  void ReadAnswers(size_t search);
  void OnAnswer(size_t search, uint32_t round, int result);

  const base::FilePath folder_;
  const std::string device_name_;
  const scoped_refptr<os_crypt_async::Encryptor> encryptor_;
  const StateCallback changed_;
  const ArrivedCallback arrived_;
  const SentCallback sent_;
  const CardCallback card_;
  const RelayCallback relay_;
  base::FilePath downloads_;

  std::unique_ptr<Engine> engine_;
  std::string offer_code_;
  bool state_queued_ = false;
  bool watched_ = false;
  bool cannot_listen_ = false;

  std::unique_ptr<net::TCPServerSocket> listener_;
  std::unique_ptr<net::StreamSocket> accepted_;
  std::map<int, std::unique_ptr<Connection>> connections_;

  std::vector<std::unique_ptr<Search>> searches_;
  uint32_t round_ = 0;
  base::TimeTicks last_look_;
  base::RepeatingTimer timer_;
  base::WeakPtrFactory<FlowRunner> weak_factory_{this};
};

}  // namespace slick::flow

#endif  // CHROME_BROWSER_SLICK_FLOW_FLOW_RUNNER_H_
