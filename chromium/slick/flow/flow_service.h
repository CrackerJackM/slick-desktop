// Copyright 2026 Redline Development
// Use of this source code is governed by the GPL-3.0 license that can be
// found in the LICENSE file.

// The rest of the browser's way to Flow. One for the whole browser, whatever
// the profile, because the devices belong to the person. UI thread only.

#ifndef CHROME_BROWSER_SLICK_FLOW_FLOW_SERVICE_H_
#define CHROME_BROWSER_SLICK_FLOW_FLOW_SERVICE_H_

#include <memory>
#include <string>
#include <vector>

#include "base/files/file_path.h"
#include "base/functional/callback.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/no_destructor.h"
#include "base/observer_list.h"
#include "base/observer_list_types.h"
#include "base/threading/thread.h"
#include "base/values.h"
#include "chrome/browser/slick/flow/flow_account.h"

class Profile;

namespace os_crypt_async {
class Encryptor;
}

namespace slick::flow {

class FlowRunner;

class FlowService : public FlowAccount::Delegate {
 public:
  class Observer : public base::CheckedObserver {
   public:
    virtual void OnFlowChanged(const base::DictValue& state) = 0;
    // Whether the person has it in front of them.
    virtual bool IsSeen() const = 0;
  };
  struct Device {
    std::string id;
    std::string name;
  };

  static FlowService* GetInstance();

  FlowService(const FlowService&) = delete;
  FlowService& operator=(const FlowService&) = delete;

  // Called once the browser is up. Does nothing unless a device was linked
  // before; the Flow page starts the rest when it is first opened.
  void StartIfUsed();
  // Called by the Flow page.
  void AddObserver(Observer* observer, Profile* profile);
  void RemoveObserver(Observer* observer);

  const base::DictValue& state() const { return state_; }
  std::vector<Device> devices() const;
  // For the start page: the devices in a line, and whether something has come
  // that the Flow page hasn't shown yet.
  std::string DeviceNames() const;
  bool has_news() const { return has_news_; }
  void OnSeen() { has_news_ = false; }

  void StartLinking();
  void CancelLinking();
  void ConfirmLinking();
  void RemoveDevice(const std::string& peer);
  void SendText(const std::string& peer,
                const std::string& kind,
                const std::string& text);
  void SendFiles(const std::string& peer, std::vector<base::FilePath> files);
  void ForgetItem(const std::string& item, const std::string& peer, bool mine);
  void CopyItem(const std::string& item, const std::string& peer, bool mine);
  void ShowItemFile(const std::string& item,
                    const std::string& peer,
                    bool mine,
                    base::WeakPtr<Profile> profile);
  void Reset();

  // Something is new on the Slick account that `host` reaches: signed in or
  // out, another computer, or a message from one.
  void OnAccountNews(
      base::WeakPtr<browser_sync::PrivateSyncProviderHost> host);

 private:
  friend class base::NoDestructor<FlowService>;

  FlowService();
  ~FlowService() override;

  // FlowAccount::Delegate:
  void SetAccount(std::vector<AccountDevice> devices) override;
  void Relayed(const std::string& file, Engine::Relay how) override;
  void TakeRelayed(Bytes envelope,
                   base::OnceCallback<void(Engine::Taken)> done) override;

  static base::FilePath Folder();
  void Start();
  void OnEncryptor(scoped_refptr<os_crypt_async::Encryptor> encryptor);
  void OnState(base::DictValue state);
  void OnArrived(std::string from, std::string kind, std::string text);
  void OnSent(std::string to, int how);
  void OnCard(Bytes card);
  void OnRelay(std::string device, std::string file, Bytes envelope);
  // Runs on Flow's thread, or later if it hasn't started yet.
  void Post(base::OnceCallback<void(FlowRunner*)> task);
  bool IsSeen() const;
  // With a `link`, a button opens it. Otherwise one shows the Flow page, if
  // `has_button`.
  void Notify(const std::string& id,
              const std::string& title,
              const std::string& message,
              bool has_button = false,
              const GURL& link = GURL());

  bool started_ = false;
  bool has_news_ = false;
  base::DictValue state_;
  FlowAccount account_{this};
  base::ObserverList<Observer> observers_;
  base::Thread thread_;
  // Used on `thread_` only. Never deleted: the thread runs until the browser
  // is gone.
  std::unique_ptr<FlowRunner> runner_;
  std::vector<base::OnceCallback<void(FlowRunner*)>> early_;
  base::WeakPtrFactory<FlowService> weak_factory_{this};
};

}  // namespace slick::flow

#endif  // CHROME_BROWSER_SLICK_FLOW_FLOW_SERVICE_H_
