// Copyright 2026 Redline Development
// Use of this source code is governed by the GPL-3.0 license that can be
// found in the LICENSE file.

// "Send to" in the right-click menu: one entry for each linked device.

#ifndef CHROME_BROWSER_SLICK_FLOW_FLOW_MENU_H_
#define CHROME_BROWSER_SLICK_FLOW_FLOW_MENU_H_

#include <memory>
#include <string>
#include <vector>

#include "ui/menus/simple_menu_model.h"
#include "url/gurl.h"

namespace slick::flow {

class FlowSendMenu : public ui::SimpleMenuModel::Delegate {
 public:
  // Null when no device is linked or the address isn't one to send. `kind` is
  // "tab" for the page itself and "link" for a link on it.
  static std::unique_ptr<FlowSendMenu> MaybeCreate(const GURL& url,
                                                   const std::string& kind);
  FlowSendMenu(const FlowSendMenu&) = delete;
  FlowSendMenu& operator=(const FlowSendMenu&) = delete;
  ~FlowSendMenu() override;

  ui::SimpleMenuModel* model() { return &model_; }
  // Puts this in `menu`: as one item named after the device when there is just
  // one, and as a list of them when there are more. Whoever runs `menu` then
  // calls SendToFirst() when `command` itself is chosen.
  void AddTo(ui::SimpleMenuModel* menu, int command, int many, int one);
  void SendToFirst();

  // ui::SimpleMenuModel::Delegate:
  void ExecuteCommand(int command_id, int event_flags) override;

 private:
  FlowSendMenu(const GURL& url, const std::string& kind);

  const GURL url_;
  const std::string kind_;
  std::vector<std::string> ids_;
  ui::SimpleMenuModel model_;
};

}  // namespace slick::flow

#endif  // CHROME_BROWSER_SLICK_FLOW_FLOW_MENU_H_
