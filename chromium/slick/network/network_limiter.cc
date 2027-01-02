// Copyright 2026 Redline Development
// Use of this source code is governed by the GPL-3.0 license that can be
// found in the LICENSE file.

#include "chrome/browser/slick/network/network_limiter.h"

#include <string>
#include <utility>
#include <vector>

#include "base/functional/bind.h"
#include "base/location.h"
#include "base/time/time.h"
#include "base/unguessable_token.h"
#include "chrome/browser/browser_process.h"
#include "chrome/browser/net/system_network_context_manager.h"
#include "components/prefs/pref_registry_simple.h"
#include "components/prefs/pref_service.h"
#include "content/public/browser/browser_task_traits.h"
#include "content/public/browser/browser_thread.h"
#include "services/network/public/mojom/network_context.mojom.h"

namespace slick {

// static
NetworkLimiter* NetworkLimiter::GetInstance() {
  static base::NoDestructor<NetworkLimiter> instance;
  return instance.get();
}

// static
void NetworkLimiter::RegisterLocalStatePrefs(PrefRegistrySimple* registry) {
  registry->RegisterIntegerPref(kNetworkLimitMbpsPref, 0);
}

NetworkLimiter::NetworkLimiter() = default;
NetworkLimiter::~NetworkLimiter() = default;

void NetworkLimiter::Start() {
  PrefService* local_state = g_browser_process->local_state();
  if (!local_state || !pref_registrar_.IsEmpty()) {
    return;
  }
  pref_registrar_.Init(local_state);
  pref_registrar_.Add(
      kNetworkLimitMbpsPref,
      base::BindRepeating(&NetworkLimiter::Apply, base::Unretained(this)));
  content::AddNetworkServiceProcessObserver(this);
  Apply();
}

void NetworkLimiter::OnServiceLaunched(
    const content::ServiceProcessInfo& info) {
  // A new network process knows nothing of the limit. Its contexts are still
  // being made, so wait a turn. This object is never destroyed.
  content::GetUIThreadTaskRunner({})->PostTask(
      FROM_HERE,
      base::BindOnce(&NetworkLimiter::Apply, base::Unretained(this)));
}

void NetworkLimiter::Apply() {
  PrefService* local_state = g_browser_process->local_state();
  auto* manager = SystemNetworkContextManager::GetInstance();
  if (!local_state || !manager) {
    return;
  }
  std::vector<network::mojom::MatchedNetworkConditionsPtr> conditions;
  const int mbps = local_state->GetInteger(kNetworkLimitMbpsPref);
  if (mbps > 0) {
    auto limit = network::mojom::NetworkConditions::New();
    limit->download_throughput = mbps * 1000000.0 / 8;
    conditions.push_back(network::mojom::MatchedNetworkConditions::New(
        std::string(), std::move(limit)));
  }
  // ThrottlingController applies this profile to every request that carries
  // none of its own. The network process has one controller for all contexts.
  const auto token =
      base::UnguessableToken::Deserialize(0x534c49434bull, 0x4c494d4954ull);
  manager->GetContext()->SetNetworkConditions(*token, *token,
                                              std::move(conditions));
}

}  // namespace slick
