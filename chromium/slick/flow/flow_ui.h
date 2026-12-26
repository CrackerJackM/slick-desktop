// Copyright 2026 Redline Development
// Use of this source code is governed by the GPL-3.0 license that can be
// found in the LICENSE file.

// The Flow page, slick://flow.

#ifndef CHROME_BROWSER_SLICK_FLOW_FLOW_UI_H_
#define CHROME_BROWSER_SLICK_FLOW_FLOW_UI_H_

#include "content/public/browser/web_ui_controller.h"
#include "content/public/browser/webui_config.h"
#include "content/public/common/url_constants.h"

namespace slick::flow {

inline constexpr char kFlowHost[] = "quick-shift";
inline constexpr char kFlowUrl[] = "chrome://quick-shift/";

class FlowUI;

class FlowUIConfig : public content::DefaultWebUIConfig<FlowUI> {
 public:
  FlowUIConfig() : DefaultWebUIConfig(content::kChromeUIScheme, kFlowHost) {}

  // content::WebUIConfig:
  bool IsWebUIEnabled(content::BrowserContext* browser_context) override;
};

class FlowUI : public content::WebUIController {
 public:
  explicit FlowUI(content::WebUI* web_ui);
  FlowUI(const FlowUI&) = delete;
  FlowUI& operator=(const FlowUI&) = delete;
  ~FlowUI() override;
};

}  // namespace slick::flow

#endif  // CHROME_BROWSER_SLICK_FLOW_FLOW_UI_H_
