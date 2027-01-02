// Copyright 2026 Redline Development
// Use of this source code is governed by the GPL-3.0 license that can be
// found in the LICENSE file.

#include "chrome/browser/slick/flow/flow_service.h"

#include <optional>
#include <utility>

#include "base/files/file_util.h"
#include "base/functional/bind.h"
#include "base/message_loop/message_pump_type.h"
#include "base/path_service.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "base/task/bind_post_task.h"
#include "base/task/single_thread_task_runner.h"
#include "base/task/thread_pool.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/download/download_prefs.h"
#include "chrome/browser/notifications/notification_display_service.h"
#include "chrome/browser/notifications/notification_display_service_factory.h"
#include "chrome/browser/notifications/notification_handler.h"
#include "chrome/browser/platform_util.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/profiles/profile_manager.h"
#include "chrome/browser/slick/flow/flow_runner.h"
#include "chrome/browser/slick/flow/flow_ui.h"
#include "chrome/browser/ui/navigator/browser_navigator.h"
#include "chrome/browser/ui/navigator/browser_navigator_params.h"
#include "chrome/browser/ui/singleton_tabs.h"
#include "chrome/common/chrome_paths.h"
#include "components/os_crypt/async/browser/os_crypt_async.h"
#include "components/os_crypt/async/common/encryptor.h"
#include "net/base/network_interfaces.h"
#include "ui/base/clipboard/clipboard_buffer.h"
#include "ui/base/clipboard/scoped_clipboard_writer.h"
#include "ui/base/models/image_model.h"
#include "ui/base/mojom/window_open_disposition.mojom.h"
#include "ui/base/page_transition_types.h"
#include "ui/message_center/public/cpp/notification.h"
#include "ui/message_center/public/cpp/notification_delegate.h"
#include "ui/message_center/public/cpp/notification_types.h"
#include "ui/message_center/public/cpp/notifier_id.h"
#include "url/gurl.h"

namespace slick::flow {

namespace {

// What other devices see this computer called.
std::string DeviceName() {
  std::string name = net::GetHostName();
  if (base::EndsWith(name, ".local", base::CompareCase::INSENSITIVE_ASCII)) {
    name.resize(name.size() - 6);
  }
  base::ReplaceChars(name, "-", " ", &name);
  std::string clean;
  base::TruncateUTF8ToByteSize(name, 64, &clean);
  if (clean.empty() || !base::IsStringUTF8(clean)) {
    return "Computer";
  }
  return clean;
}

void OpenFlowPage() {
  FlowService::GetInstance()->OnSeen();
  if (Profile* profile = ProfileManager::GetLastUsedProfileIfLoaded()) {
    ShowSingletonTab(profile, GURL(kFlowUrl));
  }
}

// `button` is empty for a click on the notice itself.
void OnNoticeClicked(const GURL& link, std::optional<int> button) {
  if (!button || !link.is_valid()) {
    OpenFlowPage();
    return;
  }
  FlowService::GetInstance()->OnSeen();
  if (Profile* profile = ProfileManager::GetLastUsedProfileIfLoaded()) {
    NavigateParams params(profile, link, ui::PAGE_TRANSITION_LINK);
    params.disposition =
        ui::mojom::WindowOpenDisposition::kNewForegroundTab;
    Navigate(&params);
  }
}

}  // namespace

// static
FlowService* FlowService::GetInstance() {
  static base::NoDestructor<FlowService> service;
  return service.get();
}

FlowService::FlowService() : thread_("SlickFlow") {}
FlowService::~FlowService() = default;

// static
base::FilePath FlowService::Folder() {
  base::FilePath folder;
  base::PathService::Get(chrome::DIR_USER_DATA, &folder);
  return folder.AppendASCII("Slick Flow");
}

void FlowService::StartIfUsed() {
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock(), base::TaskPriority::BEST_EFFORT},
      base::BindOnce(&base::PathExists, Folder().AppendASCII("Flow State")),
      base::BindOnce(
          [](base::WeakPtr<FlowService> self, bool used) {
            if (self && used) {
              self->Start();
            }
          },
          weak_factory_.GetWeakPtr()));
}

void FlowService::Start() {
  if (std::exchange(started_, true)) {
    return;
  }
  g_browser_process->os_crypt_async()->GetInstance(base::BindOnce(
      &FlowService::OnEncryptor, weak_factory_.GetWeakPtr()));
}

void FlowService::OnEncryptor(
    scoped_refptr<os_crypt_async::Encryptor> encryptor) {
  if (!thread_.StartWithOptions(
          base::Thread::Options(base::MessagePumpType::IO, 0))) {
    return;
  }
  const auto ui = base::SingleThreadTaskRunner::GetCurrentDefault();
  runner_ = std::make_unique<FlowRunner>(
      Folder(), DeviceName(), std::move(encryptor),
      base::BindPostTask(ui, base::BindRepeating(&FlowService::OnState,
                                                 weak_factory_.GetWeakPtr())),
      base::BindPostTask(ui, base::BindRepeating(&FlowService::OnArrived,
                                                 weak_factory_.GetWeakPtr())),
      base::BindPostTask(ui, base::BindRepeating(&FlowService::OnSent,
                                                 weak_factory_.GetWeakPtr())),
      base::BindPostTask(ui, base::BindRepeating(&FlowService::OnCard,
                                                 weak_factory_.GetWeakPtr())),
      base::BindPostTask(ui, base::BindRepeating(&FlowService::OnRelay,
                                                 weak_factory_.GetWeakPtr())));
  base::FilePath downloads;
  if (Profile* profile = ProfileManager::GetLastUsedProfileIfLoaded()) {
    downloads = DownloadPrefs::FromBrowserContext(profile)->DownloadPath();
  } else {
    downloads = DownloadPrefs::GetDefaultDownloadDirectory();
  }
  Post(base::BindOnce(
      [](base::FilePath downloads, FlowRunner* r) {
        r->Start(std::move(downloads));
      },
      std::move(downloads)));
  for (auto& task : std::exchange(early_, {})) {
    Post(std::move(task));
  }
}

void FlowService::Post(base::OnceCallback<void(FlowRunner*)> task) {
  if (!runner_) {
    early_.push_back(std::move(task));
    return;
  }
  thread_.task_runner()->PostTask(
      FROM_HERE,
      base::BindOnce(std::move(task), base::Unretained(runner_.get())));
}

void FlowService::AddObserver(Observer* observer, Profile* profile) {
  observers_.AddObserver(observer);
  Start();
  Post(base::BindOnce(
      [](base::FilePath downloads, FlowRunner* r) {
        r->SetDownloads(std::move(downloads));
        r->SetWatched(true);
      },
      DownloadPrefs::FromBrowserContext(profile)->DownloadPath()));
}

void FlowService::RemoveObserver(Observer* observer) {
  observers_.RemoveObserver(observer);
  if (observers_.empty()) {
    Post(base::BindOnce([](FlowRunner* r) { r->SetWatched(false); }));
  }
}

bool FlowService::IsSeen() const {
  for (const Observer& o : observers_) {
    if (o.IsSeen()) {
      return true;
    }
  }
  return false;
}

std::string FlowService::DeviceNames() const {
  std::vector<std::string> names;
  for (const Device& d : devices()) {
    names.push_back(d.name);
  }
  return base::JoinString(names, ", ");
}

void FlowService::OnState(base::DictValue state) {
  state_ = std::move(state);
  observers_.Notify(&Observer::OnFlowChanged, state_);
}

std::vector<FlowService::Device> FlowService::devices() const {
  std::vector<Device> out;
  if (const base::ListValue* peers = state_.FindList("peers")) {
    for (const base::Value& p : *peers) {
      const std::string* id = p.GetDict().FindString("id");
      const std::string* name = p.GetDict().FindString("name");
      if (id && name) {
        out.push_back({*id, *name});
      }
    }
  }
  return out;
}

void FlowService::StartLinking() {
  Post(base::BindOnce([](FlowRunner* r) { r->StartLinking(); }));
}

void FlowService::CancelLinking() {
  Post(base::BindOnce([](FlowRunner* r) { r->CancelLinking(); }));
}

void FlowService::ConfirmLinking() {
  Post(base::BindOnce([](FlowRunner* r) { r->ConfirmLinking(); }));
}

void FlowService::RemoveDevice(const std::string& peer) {
  Post(base::BindOnce(
      [](std::string peer, FlowRunner* r) { r->RemoveDevice(peer); }, peer));
}

void FlowService::SendText(const std::string& peer,
                           const std::string& kind,
                           const std::string& text) {
  Post(base::BindOnce(
      [](std::string peer, std::string kind, std::string text, FlowRunner* r) {
        r->SendText(peer, kind, text);
      },
      peer, kind, text));
}

void FlowService::SendFiles(const std::string& peer,
                            std::vector<base::FilePath> files) {
  Post(base::BindOnce(
      [](std::string peer, std::vector<base::FilePath> files, FlowRunner* r) {
        r->SendFiles(peer, std::move(files));
      },
      peer, std::move(files)));
}

void FlowService::ForgetItem(const std::string& item,
                             const std::string& peer,
                             bool mine) {
  Post(base::BindOnce(
      [](std::string item, std::string peer, bool mine, FlowRunner* r) {
        r->ForgetItem(item, peer, mine);
      },
      item, peer, mine));
}

void FlowService::CopyItem(const std::string& item,
                           const std::string& peer,
                           bool mine) {
  auto copy = base::BindPostTask(
      base::SingleThreadTaskRunner::GetCurrentDefault(),
      base::BindOnce([](std::string text) {
        if (!text.empty()) {
          ui::ScopedClipboardWriter(ui::ClipboardBuffer::kCopyPaste)
              .WriteText(base::UTF8ToUTF16(text));
        }
      }));
  Post(base::BindOnce(
      [](std::string item, std::string peer, bool mine,
         base::OnceCallback<void(std::string)> copy, FlowRunner* r) {
        std::move(copy).Run(r->ItemText(item, peer, mine));
      },
      item, peer, mine, std::move(copy)));
}

void FlowService::ShowItemFile(const std::string& item,
                               const std::string& peer,
                               bool mine,
                               base::WeakPtr<Profile> profile) {
  auto show = base::BindPostTask(
      base::SingleThreadTaskRunner::GetCurrentDefault(),
      base::BindOnce(
          [](base::WeakPtr<Profile> profile, base::FilePath file) {
            if (profile && !file.empty()) {
              platform_util::ShowItemInFolder(profile.get(), file);
            }
          },
          std::move(profile)));
  Post(base::BindOnce(
      [](std::string item, std::string peer, bool mine,
         base::OnceCallback<void(base::FilePath)> show, FlowRunner* r) {
        std::move(show).Run(r->ItemFile(item, peer, mine));
      },
      item, peer, mine, std::move(show)));
}

void FlowService::Reset() {
  Post(base::BindOnce([](FlowRunner* r) { r->Reset(); }));
}

// ---- The person's other computers, through their Slick account ------------

void FlowService::OnAccountNews(
    base::WeakPtr<browser_sync::PrivateSyncProviderHost> host) {
  Start();
  account_.Look(std::move(host));
}

void FlowService::OnCard(Bytes card) {
  account_.SetCard(std::move(card));
}

void FlowService::OnRelay(std::string device,
                          std::string file,
                          Bytes envelope) {
  account_.Relay(device, file, std::move(envelope));
}

void FlowService::SetAccount(std::vector<AccountDevice> devices) {
  Post(base::BindOnce(
      [](std::vector<AccountDevice> devices, FlowRunner* r) {
        r->SetAccount(std::move(devices));
      },
      std::move(devices)));
}

void FlowService::Relayed(const std::string& file, Engine::Relay how) {
  Post(base::BindOnce(
      [](std::string file, Engine::Relay how, FlowRunner* r) {
        r->Relayed(std::move(file), how);
      },
      file, how));
}

void FlowService::TakeRelayed(Bytes envelope,
                              base::OnceCallback<void(Engine::Taken)> done) {
  auto reply = base::BindPostTask(
      base::SingleThreadTaskRunner::GetCurrentDefault(), std::move(done));
  Post(base::BindOnce(
      [](Bytes envelope, base::OnceCallback<void(Engine::Taken)> reply,
         FlowRunner* r) {
        std::move(reply).Run(r->TakeRelayed(std::move(envelope)));
      },
      std::move(envelope), std::move(reply)));
}

// ---- Telling the person ---------------------------------------------------

void FlowService::OnArrived(std::string from,
                            std::string kind,
                            std::string text) {
  // With the Flow page in front of them the item is there already.
  if (IsSeen()) {
    return;
  }
  has_news_ = true;
  const char* what = kind == "image"  ? "A picture from "
                     : kind == "file" ? "A file from "
                     : kind == "text" ? "Text from "
                                      : "A link from ";
  GURL link;
  if (kind == "link" || kind == "tab") {
    link = GURL(text);
    if (!link.SchemeIsHTTPOrHTTPS()) {
      link = GURL();
    }
  }
  std::string shown;
  base::TruncateUTF8ToByteSize(text, 200, &shown);
  Notify("slick-flow-arrived", what + from, shown, /*has_button=*/true, link);
}

void FlowService::OnSent(std::string to, int how) {
  if (IsSeen() && how >= 0) {
    return;
  }
  if (how < 0) {
    Notify("slick-flow-sent", "That couldn't be sent",
           "Files can be up to 100 MB, and there must be room on this "
           "computer to keep a copy until it's delivered.");
  } else if (how == 0) {
    Notify("slick-flow-sent", "Waiting for " + to,
           "It arrives when Slick is open there, on the same Wi-Fi.");
  } else if (how == 2) {
    Notify("slick-flow-sent", "Waiting to send to " + to,
           "It leaves once this computer is online and signed in to your "
           "Slick account.");
  } else {
    Notify("slick-flow-sent", "Sent to " + to, std::string());
  }
}

void FlowService::Notify(const std::string& id,
                         const std::string& title,
                         const std::string& message,
                         bool has_button,
                         const GURL& link) {
  Profile* profile = ProfileManager::GetLastUsedProfileIfLoaded();
  if (!profile) {
    return;
  }
  message_center::RichNotificationData data;
  if (has_button) {
    data.buttons.emplace_back(link.is_valid() ? u"Open" : u"Show");
  }
  message_center::Notification notification(
      message_center::NOTIFICATION_TYPE_SIMPLE, id, base::UTF8ToUTF16(title),
      base::UTF8ToUTF16(message), ui::ImageModel(), u"Quick Shift", GURL(),
      message_center::NotifierId(message_center::NotifierType::SYSTEM_COMPONENT,
                                 "slick.flow"),
      data,
      base::MakeRefCounted<message_center::HandleNotificationClickDelegate>(
          base::BindRepeating(&OnNoticeClicked, link)));
  NotificationDisplayServiceFactory::GetForProfile(profile)->Display(
      NotificationHandler::Type::TRANSIENT, notification, nullptr);
}

}  // namespace slick::flow
