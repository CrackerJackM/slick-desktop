// Copyright 2026 Redline Development
// Use of this source code is governed by the GPL-3.0 license that can be
// found in the LICENSE file.

#include "chrome/browser/slick/flow/flow_ui.h"

#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/memory/scoped_refptr.h"
#include "base/values.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/browser/slick/flow/flow_service.h"
#include "chrome/grit/browser_resources.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_ui.h"
#include "content/public/browser/web_ui_data_source.h"
#include "content/public/browser/web_ui_message_handler.h"
#include "ui/shell_dialogs/select_file_dialog.h"
#include "ui/shell_dialogs/select_file_policy.h"
#include "ui/shell_dialogs/selected_file_info.h"

namespace slick::flow {

namespace {

std::string TextAt(const base::ListValue& args, size_t i) {
  return i < args.size() && args[i].is_string() ? args[i].GetString()
                                                : std::string();
}
bool FlagAt(const base::ListValue& args, size_t i) {
  return i < args.size() && args[i].is_bool() && args[i].GetBool();
}

class FlowHandler : public content::WebUIMessageHandler,
                    public FlowService::Observer,
                    public ui::SelectFileDialog::Listener {
 public:
  FlowHandler() = default;
  FlowHandler(const FlowHandler&) = delete;
  FlowHandler& operator=(const FlowHandler&) = delete;
  ~FlowHandler() override {
    if (dialog_) {
      dialog_->ListenerDestroyed();
    }
    Watch(false);
  }

  // content::WebUIMessageHandler:
  void RegisterMessages() override {
    const auto on = [this](const char* name,
                           void (FlowHandler::*method)(const base::ListValue&)) {
      web_ui()->RegisterMessageCallback(
          name, base::BindRepeating(method, base::Unretained(this)));
    };
    on("flowReady", &FlowHandler::Ready);
    on("flowLink", &FlowHandler::Link);
    on("flowCancel", &FlowHandler::Cancel);
    on("flowConfirm", &FlowHandler::Confirm);
    on("flowRemove", &FlowHandler::Remove);
    on("flowSend", &FlowHandler::Send);
    on("flowSendFiles", &FlowHandler::SendFiles);
    on("flowForget", &FlowHandler::Forget);
    on("flowCopy", &FlowHandler::Copy);
    on("flowShow", &FlowHandler::Show);
    on("flowReset", &FlowHandler::Reset);
  }
  void OnJavascriptDisallowed() override { Watch(false); }

  // FlowService::Observer:
  bool IsSeen() const override {
    return web_ui()->GetWebContents()->GetVisibility() ==
           content::Visibility::VISIBLE;
  }
  void OnFlowChanged(const base::DictValue& state) override {
    if (IsSeen()) {
      service()->OnSeen();
    }
    if (IsJavascriptAllowed()) {
      CallJavascriptFunction("flowChanged", state);
    }
  }

  // ui::SelectFileDialog::Listener:
  void FileSelected(const ui::SelectedFileInfo& file, int index) override {
    MultiFilesSelected({file});
  }
  void MultiFilesSelected(
      const std::vector<ui::SelectedFileInfo>& files) override {
    std::vector<base::FilePath> paths;
    for (const ui::SelectedFileInfo& f : files) {
      paths.push_back(f.path());
    }
    dialog_.reset();
    service()->SendFiles(files_for_, std::move(paths));
  }
  void FileSelectionCanceled() override { dialog_.reset(); }

 private:
  FlowService* service() { return FlowService::GetInstance(); }

  void Watch(bool on) {
    if (std::exchange(watching_, on) == on) {
      return;
    }
    if (on) {
      service()->AddObserver(this, Profile::FromWebUI(web_ui()));
    } else {
      service()->RemoveObserver(this);
    }
  }

  void Ready(const base::ListValue&) {
    AllowJavascript();
    Watch(true);
    if (!service()->state().empty()) {
      OnFlowChanged(service()->state());
    }
  }
  void Link(const base::ListValue&) { service()->StartLinking(); }
  void Cancel(const base::ListValue&) { service()->CancelLinking(); }
  void Confirm(const base::ListValue&) { service()->ConfirmLinking(); }
  void Remove(const base::ListValue& args) {
    service()->RemoveDevice(TextAt(args, 0));
  }
  void Send(const base::ListValue& args) {
    service()->SendText(TextAt(args, 0), TextAt(args, 1), TextAt(args, 2));
  }
  void SendFiles(const base::ListValue& args) {
    if (dialog_) {
      return;
    }
    files_for_ = TextAt(args, 0);
    dialog_ = ui::SelectFileDialog::Create(this, nullptr);
    dialog_->SelectFile(ui::SelectFileDialog::SELECT_OPEN_MULTI_FILE,
                        std::u16string(), base::FilePath(), nullptr, 0,
                        base::FilePath::StringType(),
                        web_ui()->GetWebContents()->GetTopLevelNativeWindow());
  }
  void Forget(const base::ListValue& args) {
    service()->ForgetItem(TextAt(args, 0), TextAt(args, 1), FlagAt(args, 2));
  }
  void Copy(const base::ListValue& args) {
    service()->CopyItem(TextAt(args, 0), TextAt(args, 1), FlagAt(args, 2));
  }
  void Show(const base::ListValue& args) {
    service()->ShowItemFile(TextAt(args, 0), TextAt(args, 1), FlagAt(args, 2),
                            Profile::FromWebUI(web_ui())->GetWeakPtr());
  }
  void Reset(const base::ListValue&) { service()->Reset(); }

  bool watching_ = false;
  std::string files_for_;
  scoped_refptr<ui::SelectFileDialog> dialog_;
};

}  // namespace

bool FlowUIConfig::IsWebUIEnabled(content::BrowserContext* browser_context) {
  // Received items are kept, which a private or guest window must not do.
  const Profile* profile = Profile::FromBrowserContext(browser_context);
  return !profile->IsOffTheRecord() && !profile->IsGuestSession();
}

FlowUI::FlowUI(content::WebUI* web_ui) : content::WebUIController(web_ui) {
  content::WebUIDataSource* source = content::WebUIDataSource::CreateAndAdd(
      Profile::FromWebUI(web_ui), kFlowHost);
  source->AddResourcePath("flow.css", IDR_SLICK_FLOW_CSS);
  source->AddResourcePath("flow.js", IDR_SLICK_FLOW_JS);
  source->SetDefaultResource(IDR_SLICK_FLOW_HTML);
  web_ui->AddMessageHandler(std::make_unique<FlowHandler>());
}

FlowUI::~FlowUI() = default;

}  // namespace slick::flow
