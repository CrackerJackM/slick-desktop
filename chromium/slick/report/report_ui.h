// Copyright 2026 Redline Development
// Use of this source code is governed by the GPL-3.0 license that can be
// found in the LICENSE file.

// "Report a problem", slick://report: tells us anonymously about a site where
// blocking goes wrong. Nothing is sent until the person presses Send.

#ifndef CHROME_BROWSER_SLICK_REPORT_REPORT_UI_H_
#define CHROME_BROWSER_SLICK_REPORT_REPORT_UI_H_

#include "content/public/browser/web_ui_controller.h"
#include "content/public/browser/webui_config.h"
#include "content/public/common/url_constants.h"
#include "url/gurl.h"

namespace slick::report {

inline constexpr char kReportHost[] = "report";

// The report form for `page`, or an empty address if it can't be reported,
// such as a page of Slick's own or one on the local network.
GURL FormFor(const GURL& page);

class ReportUI;

class ReportUIConfig : public content::DefaultWebUIConfig<ReportUI> {
 public:
  ReportUIConfig()
      : DefaultWebUIConfig(content::kChromeUIScheme, kReportHost) {}
};

class ReportUI : public content::WebUIController {
 public:
  explicit ReportUI(content::WebUI* web_ui);
  ReportUI(const ReportUI&) = delete;
  ReportUI& operator=(const ReportUI&) = delete;
  ~ReportUI() override;
};

}  // namespace slick::report

#endif  // CHROME_BROWSER_SLICK_REPORT_REPORT_UI_H_
