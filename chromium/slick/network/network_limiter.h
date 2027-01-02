// Copyright 2026 Redline Development
// Use of this source code is governed by the GPL-3.0 license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_SLICK_NETWORK_NETWORK_LIMITER_H_
#define CHROME_BROWSER_SLICK_NETWORK_NETWORK_LIMITER_H_

#include "base/no_destructor.h"
#include "components/prefs/pref_change_registrar.h"
#include "content/public/browser/network_service_instance.h"

class PrefRegistrySimple;

namespace slick {

// Download limit for the whole browser, in megabits per second. 0 is off.
inline constexpr char kNetworkLimitMbpsPref[] = "slick.network_limit_mbps";

// Keeps everything Slick downloads, all tabs together, under a speed the user
// picks in Settings > Performance, so games and calls keep their share.
class NetworkLimiter : public content::NetworkServiceProcessObserver {
 public:
  static NetworkLimiter* GetInstance();
  static void RegisterLocalStatePrefs(PrefRegistrySimple* registry);

  NetworkLimiter(const NetworkLimiter&) = delete;
  NetworkLimiter& operator=(const NetworkLimiter&) = delete;

  // Called once, after local state is ready.
  void Start();

 private:
  friend class base::NoDestructor<NetworkLimiter>;

  NetworkLimiter();
  ~NetworkLimiter() override;

  // content::NetworkServiceProcessObserver:
  void OnServiceLaunched(const content::ServiceProcessInfo& info) override;

  void Apply();

  PrefChangeRegistrar pref_registrar_;
};

}  // namespace slick

#endif  // CHROME_BROWSER_SLICK_NETWORK_NETWORK_LIMITER_H_
