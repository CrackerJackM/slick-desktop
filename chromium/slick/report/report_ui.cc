// Copyright 2026 Redline Development
// Use of this source code is governed by the GPL-3.0 license that can be
// found in the LICENSE file.

#include "chrome/browser/slick/report/report_ui.h"

#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "base/functional/bind.h"
#include "base/json/json_writer.h"
#include "base/memory/scoped_refptr.h"
#include "base/strings/escape.h"
#include "base/strings/strcat.h"
#include "base/strings/string_util.h"
#include "base/time/time.h"
#include "base/values.h"
#include "base/version_info/version_info.h"
#include "build/build_config.h"
#include "chrome/browser/profiles/profile.h"
#include "chrome/grit/browser_resources.h"
#include "components/helium_services/extension_ids.h"
#include "content/public/browser/storage_partition.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_ui.h"
#include "content/public/browser/web_ui_data_source.h"
#include "content/public/browser/web_ui_message_handler.h"
#include "extensions/browser/extension_registry.h"
#include "extensions/common/extension.h"
#include "net/base/load_flags.h"
#include "net/base/registry_controlled_domains/registry_controlled_domain.h"
#include "net/http/http_request_headers.h"
#include "net/http/http_response_headers.h"
#include "net/traffic_annotation/network_traffic_annotation.h"
#include "services/network/public/cpp/resource_request.h"
#include "services/network/public/cpp/shared_url_loader_factory.h"
#include "services/network/public/cpp/simple_url_loader.h"
#include "services/network/public/mojom/fetch_api.mojom.h"
#include "services/network/public/mojom/url_loader.mojom.h"

namespace slick::report {

namespace {

// The iPhone app sends the same report to the same place.
constexpr char kReportAddress[] = "https://slick.scrambl.duckdns.org/report";

constexpr net::NetworkTrafficAnnotationTag kTrafficAnnotation =
    net::DefineNetworkTrafficAnnotation("slick_site_report", R"(
      semantics {
        sender: "Slick Report a problem"
        description: "Tells Slick's makers that blocking goes wrong on a site."
        trigger: "The user fills in slick://report and presses Send."
        data:
          "The site, the kind of problem, the page and a note if the user adds "
          "them, and the versions of Slick and its ad blocker. No identifiers."
        destination: OTHER
        destination_other: "Slick's own report server."
      }
      policy {
        cookies_allowed: NO
        setting: "Nothing is sent unless the user presses Send."
        policy_exception_justification: "Only sent by hand."
      })");

class ReportHandler : public content::WebUIMessageHandler {
 public:
  ReportHandler() = default;
  ReportHandler(const ReportHandler&) = delete;
  ReportHandler& operator=(const ReportHandler&) = delete;
  ~ReportHandler() override = default;

  // content::WebUIMessageHandler:
  void RegisterMessages() override {
    web_ui()->RegisterMessageCallback(
        "reportSend", base::BindRepeating(&ReportHandler::Send,
                                          base::Unretained(this)));
    web_ui()->RegisterMessageCallback(
        "reportClose", base::BindRepeating(&ReportHandler::Close,
                                           base::Unretained(this)));
  }
  void OnJavascriptDisallowed() override { loader_.reset(); }

 private:
  void Send(const base::ListValue& args) {
    AllowJavascript();
    if (loader_ || args.size() != 1 || !args[0].is_dict()) {
      return;
    }
    Profile* const profile = Profile::FromWebUI(web_ui());

    base::DictValue report = args[0].GetDict().Clone();
    report.Set("app", base::StrCat({version_info::GetHeliumVersionNumber(),
#if BUILDFLAG(IS_WIN)
                                    " Windows"
#else
                                    " Mac"
#endif
                                   }));
    const extensions::Extension* blocker =
        extensions::ExtensionRegistry::Get(profile)
            ->enabled_extensions()
            .GetByID(helium::kUBlockOriginComponentId);
    // Knowing that the ad blocker was off explains many a report.
    report.Set("rules", blocker
                            ? base::StrCat({"uBO ", blocker->VersionString()})
                            : std::string("uBO off"));
    std::optional<std::string> body = base::WriteJson(report);
    if (!body) {
      Finish("failed");
      return;
    }

    auto request = std::make_unique<network::ResourceRequest>();
    request->url = GURL(kReportAddress);
    request->method = net::HttpRequestHeaders::kPostMethod;
    request->credentials_mode = network::mojom::CredentialsMode::kOmit;
    request->redirect_mode = network::mojom::RedirectMode::kError;
    request->load_flags = net::LOAD_BYPASS_CACHE | net::LOAD_DISABLE_CACHE;
    // The usual values would narrow down who sent it.
    request->headers.SetHeader(net::HttpRequestHeaders::kUserAgent, "Slick");
    request->headers.SetHeader(net::HttpRequestHeaders::kAcceptLanguage, "en");

    loader_ = network::SimpleURLLoader::Create(std::move(request),
                                               kTrafficAnnotation);
    loader_->AttachStringForUpload(*body, "application/json");
    loader_->SetTimeoutDuration(base::Seconds(20));
    loader_->SetAllowHttpErrorResults(true);
    loader_->DownloadHeadersOnly(
        profile->GetDefaultStoragePartition()
            ->GetURLLoaderFactoryForBrowserProcess()
            .get(),
        base::BindOnce(&ReportHandler::Answered, base::Unretained(this)));
  }

  void Answered(scoped_refptr<net::HttpResponseHeaders> headers) {
    loader_.reset();
    const int code = headers ? headers->response_code() : 0;
    Finish(code == 204 ? "sent" : code == 429 ? "busy" : "failed");
  }

  void Finish(const char* outcome) {
    if (IsJavascriptAllowed()) {
      CallJavascriptFunction("reportDone", base::Value(outcome));
    }
  }

  void Close(const base::ListValue&) {
    web_ui()->GetWebContents()->ClosePage();
  }

  std::unique_ptr<network::SimpleURLLoader> loader_;
};

}  // namespace

GURL FormFor(const GURL& page) {
  if (!page.is_valid() || !page.SchemeIsHTTPOrHTTPS() ||
      page.HostIsIPAddress()) {
    return GURL();
  }
  // Only the site itself, as in "example.com" for "shop.example.com".
  const std::string site =
      net::registry_controlled_domains::GetDomainAndRegistry(
          page, net::registry_controlled_domains::INCLUDE_PRIVATE_REGISTRIES);
  if (site.empty()) {
    return GURL();
  }
  return GURL(base::StrCat(
      {content::kChromeUIScheme, "://", kReportHost, "/?site=",
       base::EscapeQueryParamValue(
           base::TrimString(site, ".", base::TRIM_TRAILING), false),
       "&path=", base::EscapeQueryParamValue(page.path(), false)}));
}

ReportUI::ReportUI(content::WebUI* web_ui)
    : content::WebUIController(web_ui) {
  content::WebUIDataSource* source = content::WebUIDataSource::CreateAndAdd(
      Profile::FromWebUI(web_ui), kReportHost);
  source->AddResourcePath("flow.css", IDR_SLICK_FLOW_CSS);
  source->AddResourcePath("report.css", IDR_SLICK_REPORT_CSS);
  source->AddResourcePath("report.js", IDR_SLICK_REPORT_JS);
  source->SetDefaultResource(IDR_SLICK_REPORT_HTML);
  web_ui->AddMessageHandler(std::make_unique<ReportHandler>());
}

ReportUI::~ReportUI() = default;

}  // namespace slick::report
