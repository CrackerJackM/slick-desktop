// Copyright 2026 Redline Development
// Use of this source code is governed by the GPL-3.0 license that can be
// found in the LICENSE file.

// Runs the Flow engine over real sockets on this machine, as a computer that a
// phone pairs with. Writes the pairing code to <folder>/code.txt, says yes to
// whoever answers, sends a link and a file, and prints what comes back.
//   flow_net_test <folder>
// Pair it with a program built from the iPhone app's Flow files to check that
// the two really talk to each other. Mac and Linux only.

#include <arpa/inet.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <fstream>
#include <utility>

#include "chrome/browser/slick/flow/flow_engine.h"

using namespace slick::flow;

namespace {

struct Socket {
  int fd = -1;
  bool connecting = false;
  bool closing = false;
  bool told = true;
  Bytes out;
};

sockaddr_in Address(const std::string& ip, uint16_t port) {
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(port);
  inet_pton(AF_INET, ip.c_str(), &a.sin_addr);
  return a;
}

struct Computer : Engine::Host {
  explicit Computer(std::string f) : folder(std::move(f)), engine(this, "Test computer", {}) {}

  uint64_t Now() override { return static_cast<uint64_t>(time(nullptr)); }
  bool SaveState(const Bytes&) override { return true; }
  bool WriteSealed(const std::string& n, const Bytes& b) override { sealed[n] = b; return true; }
  std::optional<Bytes> ReadSealed(const std::string& n) override { return sealed[n]; }
  void EraseSealed(const std::string& n) override { sealed.erase(n); }
  std::optional<std::string> KeepFile(const std::string& n, const Bytes& d) override {
    printf("got file %s %zu %s\n", n.c_str(), d.size(), d == expected ? "whole" : "DAMAGED");
    return n;
  }
  void Dial(int link, const std::string& ip, uint16_t port) override {
    printf("dialling %s\n", ip.c_str());
    Socket s;
    s.fd = socket(AF_INET, SOCK_STREAM, 0);
    fcntl(s.fd, F_SETFL, O_NONBLOCK);
    s.connecting = true;
    sockaddr_in a = Address(ip, port);
    connect(s.fd, reinterpret_cast<sockaddr*>(&a), sizeof(a));
    sockets[link] = std::move(s);
  }
  void Write(int link, const Bytes& b) override {
    Socket& s = sockets[link];
    s.out.insert(s.out.end(), b.begin(), b.end());
    s.told = false;
  }
  void Close(int link) override { sockets[link].closing = true; }
  void Changed() override {}
  void Arrived(const Item& i) override { printf("got %s %s\n", i.kind.c_str(), i.text.c_str()); }

  void Run() {
    listener = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in a = Address("0.0.0.0", 0);
    bind(listener, reinterpret_cast<sockaddr*>(&a), sizeof(a));
    listen(listener, 8);
    fcntl(listener, F_SETFL, O_NONBLOCK);
    socklen_t n = sizeof(a);
    getsockname(listener, reinterpret_cast<sockaddr*>(&a), &n);
    std::ofstream(folder + "/code.txt") << engine.MakeOffer({"127.0.0.1:9", "127.0.0.1:" + std::to_string(ntohs(a.sin_port))});
    finder = socket(AF_INET, SOCK_DGRAM, 0);
    fcntl(finder, F_SETFL, O_NONBLOCK);

    uint64_t last = 0;
    bool online = false;
    for (;;) {
      if (engine.asking()) {
        printf("check %s\n", engine.check_code().c_str());
        std::ofstream(folder + "/check.txt") << engine.check_code();
        // The answer has to leave before the connection is dropped.
        for (int i = 0; i < 20; ++i) Turn();
        engine.ConfirmPairing();
        const Bytes to = engine.peers()[0].id;
        engine.SendText(to, "link", "https://example.com/from-computer");
        engine.SendFile(to, expected, "from computer.bin", "application/octet-stream", false);
      }
      if (Now() != last) {
        last = Now();
        engine.Tick();
        if (engine.WantsToFind()) {
          sockaddr_in to = Address(kMulticastAddress, kMulticastPort);
          const Bytes q = FinderQuestion();
          sendto(finder, q.data(), q.size(), 0, reinterpret_cast<sockaddr*>(&to), sizeof(to));
        }
      }
      const bool now_online = !engine.peers().empty() && engine.IsOnline(engine.peers()[0].id);
      if (now_online != online) printf(now_online ? "online\n" : "offline\n");
      online = now_online;
      Turn();
    }
  }

  void Turn() {
    std::vector<pollfd> polls = {{listener, POLLIN, 0}, {finder, POLLIN, 0}};
    std::vector<int> ids = {0, 0};
    for (auto& [id, s] : sockets) {
      polls.push_back({s.fd, static_cast<short>(s.connecting || !s.out.empty() || s.closing || !s.told ? POLLIN | POLLOUT : POLLIN), 0});
      ids.push_back(id);
    }
    poll(polls.data(), static_cast<nfds_t>(polls.size()), 50);
    if (polls[0].revents) {
      const int fd = accept(listener, nullptr, nullptr);
      if (fd >= 0) {
        fcntl(fd, F_SETFL, O_NONBLOCK);
        if (auto link = engine.Accepted()) sockets[*link].fd = fd; else close(fd);
      }
    }
    if (polls[1].revents) {
      Bytes b(9000);
      const ssize_t n = recv(finder, b.data(), b.size(), 0);
      if (n > 0) {
        b.resize(static_cast<size_t>(n));
        engine.Saw(ReadFinderAnswer(b));
      }
    }
    for (size_t i = 2; i < polls.size(); ++i) {
      const int id = ids[i];
      if (!polls[i].revents || !sockets.count(id)) continue;
      Socket& s = sockets[id];
      if (s.connecting) {
        int error = 0;
        socklen_t n = sizeof(error);
        getsockopt(s.fd, SOL_SOCKET, SO_ERROR, &error, &n);
        s.connecting = false;
        if (error) { End(id); continue; }
        engine.Connected(id);
        continue;
      }
      if (polls[i].revents & POLLOUT) {
        const ssize_t n = send(s.fd, s.out.data(), s.out.size(), 0);
        if (n > 0) s.out.erase(s.out.begin(), s.out.begin() + n);
        if (s.out.empty()) {
          if (s.closing) { close(s.fd); sockets.erase(id); continue; }
          if (!std::exchange(s.told, true)) engine.Wrote(id);
        }
      }
      if (polls[i].revents & (POLLIN | POLLHUP | POLLERR)) {
        Bytes b(65536);
        const ssize_t n = recv(s.fd, b.data(), b.size(), 0);
        if (n > 0) {
          b.resize(static_cast<size_t>(n));
          if (!s.closing) engine.Received(id, b);
        } else if (n == 0 || errno != EAGAIN) {
          End(id);
        }
      }
    }
  }
  void End(int id) {
    const bool closing = sockets[id].closing;
    close(sockets[id].fd);
    sockets.erase(id);
    if (!closing) engine.Closed(id);
  }

  std::string folder;
  Bytes expected = [] {
    Bytes b(2'500'000);
    for (size_t i = 0; i < b.size(); ++i) b[i] = static_cast<uint8_t>(i * 31);
    return b;
  }();
  std::map<std::string, Bytes> sealed;
  std::map<int, Socket> sockets;
  int listener = -1, finder = -1;
  Engine engine;
};

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) return 2;
  setvbuf(stdout, nullptr, _IOLBF, 0);
  signal(SIGPIPE, SIG_IGN);
  Computer(argv[1]).Run();
}
