// Copyright 2026 Redline Development
// Use of this source code is governed by the GPL-3.0 license that can be
// found in the LICENSE file.

// Finds other Slicks on the local network, without the sockets. It asks one
// multicast DNS question from an ordinary port and reads the answers, which
// come straight back, so nothing has to listen on the shared mDNS port.

#ifndef CHROME_BROWSER_SLICK_FLOW_FLOW_FINDER_H_
#define CHROME_BROWSER_SLICK_FLOW_FLOW_FINDER_H_

#include "chrome/browser/slick/flow/flow_core.h"

namespace slick::flow {

inline constexpr char kMulticastAddress[] = "224.0.0.251";
inline constexpr uint16_t kMulticastPort = 5353;

struct Found {
  Found();
  Found(const Found&);
  Found(Found&&) noexcept;
  Found& operator=(const Found&);
  Found& operator=(Found&&) noexcept;
  ~Found();

  std::string name;     // the random name it goes by
  std::string address;  // IPv4, dotted
  uint16_t port = 0;
};

// The question to send to kMulticastAddress:kMulticastPort.
Bytes FinderQuestion();
// Everything in one answer that has a name, a port and an address. Empty for
// anything that is not a well-formed answer about Slick.
std::vector<Found> ReadFinderAnswer(const Bytes& packet);

}  // namespace slick::flow

#endif  // CHROME_BROWSER_SLICK_FLOW_FLOW_FINDER_H_
