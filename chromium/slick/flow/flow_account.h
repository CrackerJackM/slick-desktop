// Copyright 2026 Redline Development
// Use of this source code is governed by the GPL-3.0 license that can be
// found in the LICENSE file.

// Quick Shift between computers on the same Slick account. The built-in account
// extension talks to the server and holds the sign-in; this asks it for things
// the way private sync does, by reading and writing objects whose names start
// with kSlickShiftObject. worker.js answers those. Everything passed on is
// already sealed by the engine. UI thread only.

#ifndef CHROME_BROWSER_SLICK_FLOW_FLOW_ACCOUNT_H_
#define CHROME_BROWSER_SLICK_FLOW_FLOW_ACCOUNT_H_

#include <map>
#include <string>
#include <vector>

#include "base/functional/callback.h"
#include "base/memory/raw_ptr.h"
#include "base/memory/weak_ptr.h"
#include "base/time/time.h"
#include "base/timer/timer.h"
#include "chrome/browser/slick/flow/flow_engine.h"
#include "chrome/browser/sync/private_sync/private_sync_provider_host.h"

namespace slick::flow {

class FlowAccount {
 public:
  using Host = browser_sync::PrivateSyncProviderHost;

  class Delegate {
   public:
    virtual ~Delegate() = default;
    // See Engine.
    virtual void SetAccount(std::vector<AccountDevice> devices) = 0;
    virtual void Relayed(const std::string& file, Engine::Relay how) = 0;
    virtual void TakeRelayed(Bytes envelope,
                             base::OnceCallback<void(Engine::Taken)> done) = 0;
  };

  explicit FlowAccount(Delegate* delegate);
  FlowAccount(const FlowAccount&) = delete;
  FlowAccount& operator=(const FlowAccount&) = delete;
  ~FlowAccount();

  // Something is new on the account that `host` reaches. With several profiles
  // signed in, the first one that answers counts until it signs out or closes.
  void Look(base::WeakPtr<Host> host);
  // What the account's other computers must know about this one.
  void SetCard(Bytes card);
  // Answered with Delegate::Relayed().
  void Relay(const std::string& device,
             const std::string& file,
             Bytes envelope);

 private:
  // One look: the list of computers, this computer's own card if the list
  // lacks it, then every waiting message, one after another.
  void Begin();
  // Whose turn it is: the one that counts, or the next that might.
  bool Choose();
  void ReadDevices();
  void OnDevices(Host::Response response);
  void OnCardWritten(std::vector<AccountDevice> devices,
                     Host::Response response);
  void ReadNext();
  void OnNext(Host::Response response);
  void OnTaken(uint64_t number, std::string sender, Engine::Taken taken);
  void FinishWith(std::vector<uint64_t> numbers);
  void OnFinished(std::vector<uint64_t> numbers, Host::Response response);
  void End(bool ok);
  void SignedOut();
  void Retry(base::TimeDelta delay);

  void OnRelayed(std::string file, Host::Response response);

  const raw_ptr<Delegate> delegate_;
  // Every profile that ever said something, until it says it is signed out.
  std::vector<base::WeakPtr<Host>> hosts_;
  // The one asked now, and whether it has shown its list, so that it counts.
  base::WeakPtr<Host> host_;
  bool signed_in_ = false;
  // Its entry was made the latest of those with this computer's card.
  bool claimed_ = false;
  Bytes card_;
  bool busy_ = false;
  bool again_ = false;
  // The list was read again because of the message being looked at.
  bool reread_ = false;
  uint64_t after_ = 0;
  // Parts of a file that isn't whole yet, by who sent them.
  std::map<std::string, std::vector<uint64_t>> held_;
  base::OneShotTimer retry_;
  // Runs out when nobody turned out to be signed in.
  base::OneShotTimer nobody_;
  base::WeakPtrFactory<FlowAccount> weak_factory_{this};
};

}  // namespace slick::flow

#endif  // CHROME_BROWSER_SLICK_FLOW_FLOW_ACCOUNT_H_
