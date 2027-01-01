// Copyright 2026 Redline Development
// Use of this source code is governed by the GPL-3.0 license that can be
// found in the LICENSE file.

#include "chrome/browser/slick/flow/flow_menu.h"

#include "base/memory/ptr_util.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "chrome/app/chrome_command_ids.h"
#include "chrome/browser/slick/flow/flow_service.h"
#include "ui/base/l10n/l10n_util.h"

namespace slick::flow {

// static
std::unique_ptr<FlowSendMenu> FlowSendMenu::MaybeCreate(
    const GURL& url,
    const std::string& kind) {
  if (!url.is_valid() || !url.SchemeIsHTTPOrHTTPS()) {
    return nullptr;
  }
  auto menu = base::WrapUnique(new FlowSendMenu(url, kind));
  return menu->ids_.empty() ? nullptr : std::move(menu);
}

FlowSendMenu::FlowSendMenu(const GURL& url, const std::string& kind)
    : url_(url), kind_(kind), model_(this) {
  for (const FlowService::Device& d : FlowService::GetInstance()->devices()) {
    const int command =
        IDC_SLICK_FLOW_DEVICE_START + static_cast<int>(ids_.size());
    if (command > IDC_SLICK_FLOW_DEVICE_END) {
      break;
    }
    ids_.push_back(d.id);
    // A single & in a name would be taken for a shortcut mark.
    std::u16string label = base::UTF8ToUTF16(d.name);
    base::ReplaceSubstringsAfterOffset(&label, 0, u"&", u"&&");
    model_.AddItem(command, label);
  }
}

FlowSendMenu::~FlowSendMenu() = default;

void FlowSendMenu::AddTo(ui::SimpleMenuModel* menu,
                         int command,
                         int many,
                         int one) {
  if (ids_.size() == 1) {
    menu->AddItem(command, l10n_util::GetStringFUTF16(one, model_.GetLabelAt(0)));
  } else {
    menu->AddSubMenuWithStringId(command, many, &model_);
  }
}

void FlowSendMenu::SendToFirst() {
  ExecuteCommand(IDC_SLICK_FLOW_DEVICE_START, 0);
}

void FlowSendMenu::ExecuteCommand(int command_id, int event_flags) {
  const size_t index =
      static_cast<size_t>(command_id - IDC_SLICK_FLOW_DEVICE_START);
  if (index < ids_.size()) {
    // Signing details in an address are nobody else's business.
    GURL::Replacements plain;
    plain.ClearUsername();
    plain.ClearPassword();
    FlowService::GetInstance()->SendText(
        ids_[index], kind_, url_.ReplaceComponents(plain).spec());
  }
}

}  // namespace slick::flow
