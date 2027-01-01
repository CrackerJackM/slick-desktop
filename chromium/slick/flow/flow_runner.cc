// Copyright 2026 Redline Development
// Use of this source code is governed by the GPL-3.0 license that can be
// found in the LICENSE file.

#include "chrome/browser/slick/flow/flow_runner.h"

#include <algorithm>
#include <set>
#include <utility>

#include "base/containers/span.h"
#include "base/files/file_enumerator.h"
#include "base/files/file_util.h"
#include "base/files/important_file_writer.h"
#include "base/functional/bind.h"
#include "base/functional/callback_helpers.h"
#include "base/location.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_util.h"
#include "base/task/single_thread_task_runner.h"
#include "components/os_crypt/async/common/encryptor.h"
#include "components/qr_code_generator/qr_code_generator.h"
#include "components/services/quarantine/quarantine.h"
#include "net/base/address_family.h"
#include "net/base/address_list.h"
#include "net/base/filename_util.h"
#include "net/base/io_buffer.h"
#include "net/base/ip_address.h"
#include "net/base/ip_endpoint.h"
#include "net/base/mime_util.h"
#include "net/base/net_errors.h"
#include "net/base/network_handle.h"
#include "net/base/network_interfaces.h"
#include "net/log/net_log_source.h"
#include "net/socket/datagram_socket.h"
#include "net/socket/stream_socket.h"
#include "net/socket/tcp_client_socket.h"
#include "net/socket/tcp_server_socket.h"
#include "net/socket/udp_socket.h"
#include "net/traffic_annotation/network_traffic_annotation.h"
#include "url/gurl.h"
#include "url/origin.h"

namespace slick::flow {

namespace {

constexpr int kReadSize = 64 * 1024;
constexpr size_t kMaxShownText = 2000;
constexpr base::TimeDelta kTick = base::Seconds(2);
constexpr base::TimeDelta kLookOften = base::Seconds(4);
constexpr base::TimeDelta kLookSeldom = base::Seconds(12);
constexpr base::TimeDelta kLongestClose = base::Seconds(15);

constexpr net::NetworkTrafficAnnotationTag kTraffic =
    net::DefineNetworkTrafficAnnotation("slick_flow", R"(
      semantics {
        sender: "Slick Flow"
        description:
          "Sends links, text and files straight to another device the user "
          "has linked, over the local network."
        trigger: "The user links a device or sends something to it."
        data: "What the user chose to send, encrypted for that device."
        destination: OTHER
        destination_other: "A device the user linked, on the same network."
      }
      policy {
        cookies_allowed: NO
        setting: "Nothing is sent until the user links a device."
        policy_exception_justification: "Not a Google service."
      })");

Bytes FromHex(const std::string& hex) {
  Bytes out;
  if (!base::HexStringToBytes(hex, &out)) {
    out.clear();
  }
  return out;
}

base::FilePath StateFile(const base::FilePath& folder) {
  return folder.AppendASCII("Flow State");
}
base::FilePath Outbox(const base::FilePath& folder) {
  return folder.AppendASCII("Outbox");
}

}  // namespace

struct FlowRunner::Connection {
  std::unique_ptr<net::StreamSocket> socket;
  scoped_refptr<net::IOBufferWithSize> read_buffer;
  scoped_refptr<net::DrainableIOBuffer> writing;
  base::circular_deque<Bytes> queue;
  bool connected = false;
  // The engine is done with it; it goes once what was queued has left.
  bool closing = false;
  base::TimeTicks closing_since;
};

struct FlowRunner::Search {
  std::unique_ptr<net::UDPSocket> socket;
  scoped_refptr<net::IOBufferWithSize> buffer;
  net::IPEndPoint from;
};

FlowRunner::FlowRunner(base::FilePath folder,
                       std::string device_name,
                       scoped_refptr<os_crypt_async::Encryptor> encryptor,
                       StateCallback changed,
                       ArrivedCallback arrived,
                       SentCallback sent,
                       CardCallback card,
                       RelayCallback relay)
    : folder_(std::move(folder)),
      device_name_(std::move(device_name)),
      encryptor_(std::move(encryptor)),
      changed_(std::move(changed)),
      arrived_(std::move(arrived)),
      sent_(std::move(sent)),
      card_(std::move(card)),
      relay_(std::move(relay)) {}

FlowRunner::~FlowRunner() = default;

// ---- Starting and saving --------------------------------------------------

void FlowRunner::Start(base::FilePath downloads) {
  downloads_ = std::move(downloads);
  Open();
  timer_.Start(FROM_HERE, kTick,
               base::BindRepeating(&FlowRunner::Tick, base::Unretained(this)));
}

void FlowRunner::Open() {
  base::CreateDirectory(Outbox(folder_));
  Bytes state;
  const base::FilePath file = StateFile(folder_);
  if (base::PathExists(file)) {
    // Anything there that can't be read leaves the engine unusable instead of
    // starting over, which would lose the keys other devices trust.
    state = {0};
    std::string sealed;
    std::string plain;
    if (base::ReadFileToString(file, &sealed) &&
        encryptor_->DecryptString(sealed, &plain) && !plain.empty()) {
      state.assign(plain.begin(), plain.end());
    }
  }
  engine_ = std::make_unique<Engine>(this, device_name_, state);
  if (engine_->usable()) {
    // Sealed files nothing refers to are left over from a crash.
    const std::set<std::string> used = engine_->SealedNames();
    base::FileEnumerator files(Outbox(folder_), /*recursive=*/false,
                               base::FileEnumerator::FILES);
    for (base::FilePath f = files.Next(); !f.empty(); f = files.Next()) {
      if (!used.contains(f.BaseName().MaybeAsASCII())) {
        base::DeleteFile(f);
      }
    }
    card_.Run(engine_->Card());
  }
  Changed();
}

void FlowRunner::Reset() {
  StopListening();
  weak_factory_.InvalidateWeakPtrs();
  state_queued_ = false;
  connections_.clear();
  searches_.clear();
  engine_.reset();
  offer_code_.clear();
  base::DeletePathRecursively(folder_);
  Open();
}

uint64_t FlowRunner::Now() {
  return static_cast<uint64_t>(
      std::max<int64_t>(0, base::Time::Now().InSecondsFSinceUnixEpoch()));
}

bool FlowRunner::SaveState(const Bytes& state) {
  std::string sealed;
  return encryptor_->EncryptString(std::string(state.begin(), state.end()),
                                   &sealed) &&
         base::ImportantFileWriter::WriteFileAtomically(StateFile(folder_),
                                                        sealed);
}

bool FlowRunner::WriteSealed(const std::string& name, const Bytes& bytes) {
  return base::WriteFile(Outbox(folder_).AppendASCII(name),
                         base::span<const uint8_t>(bytes));
}

std::optional<Bytes> FlowRunner::ReadSealed(const std::string& name) {
  return base::ReadFileToBytes(Outbox(folder_).AppendASCII(name));
}

void FlowRunner::EraseSealed(const std::string& name) {
  base::DeleteFile(Outbox(folder_).AppendASCII(name));
}

std::optional<std::string> FlowRunner::KeepFile(const std::string& name,
                                                const Bytes& data) {
  // The name comes from another device, so it is cleaned the way a download's
  // would be: no folders, nothing hidden, no reserved names.
  const base::FilePath safe =
      net::GenerateFileName(GURL(), std::string(), std::string(), name,
                            std::string(), "file");
  base::CreateDirectory(downloads_);
  const base::FilePath path =
      base::GetUniquePath(downloads_.Append(safe.BaseName()));
  if (path.empty() ||
      !base::WriteFile(path, base::span<const uint8_t>(data))) {
    if (!path.empty()) {
      base::DeleteFile(path);
    }
    return std::nullopt;
  }
  // The system then treats it as something from outside, as with a download.
  quarantine::QuarantineFile(path, GURL(), GURL(), std::nullopt, std::string(),
                             base::DoNothing());
  return path.AsUTF8Unsafe();
}

void FlowRunner::DropFile(const std::string& file) {
  base::DeleteFile(base::FilePath::FromUTF8Unsafe(file));
}

// ---- What the screens show and ask ----------------------------------------

void FlowRunner::SetDownloads(base::FilePath downloads) {
  downloads_ = std::move(downloads);
}

void FlowRunner::SetWatched(bool watched) {
  watched_ = watched;
  if (watched) {
    SendState();
    Tick();
  } else {
    CancelLinking();
  }
}

void FlowRunner::StartLinking() {
  if (!engine_->usable()) {
    return;
  }
  Listen();
  net::IPEndPoint here;
  cannot_listen_ = !listener_ || listener_->GetLocalAddress(&here) != net::OK;
  std::vector<std::string> reach;
  if (!cannot_listen_) {
    reach = Reach(here.port());
  }
  if (reach.empty()) {
    cannot_listen_ = true;
    offer_code_.clear();
    engine_->CancelPairing();
    StopListening();
  } else {
    offer_code_ = engine_->MakeOffer(std::move(reach));
  }
  Changed();
}

void FlowRunner::CancelLinking() {
  engine_->CancelPairing();
  cannot_listen_ = false;
  StopListening();
  Changed();
}

void FlowRunner::ConfirmLinking() {
  engine_->ConfirmPairing();
  last_look_ = base::TimeTicks();
  Changed();
  Tick();
}

void FlowRunner::RemoveDevice(std::string peer) {
  engine_->Remove(FromHex(peer));
}

void FlowRunner::SendText(std::string peer,
                          std::string kind,
                          std::string text) {
  const Bytes to = FromHex(peer);
  const std::string name = NameOf(to);
  const int how = HowSent(to);
  const bool kept = engine_->SendText(to, kind, text);
  sent_.Run(name, kept ? how : -1);
}

int FlowRunner::HowSent(const Bytes& peer) const {
  if (engine_->IsAccount(peer)) {
    return engine_->account_ready() ? 1 : 2;
  }
  return engine_->IsOnline(peer) ? 1 : 0;
}

void FlowRunner::SetAccount(std::vector<AccountDevice> devices) {
  engine_->SetAccount(devices);
}

void FlowRunner::Relayed(std::string file, Engine::Relay how) {
  engine_->Relayed(file, how);
}

Engine::Taken FlowRunner::TakeRelayed(Bytes envelope) {
  return engine_->TakeRelayed(envelope);
}

void FlowRunner::Relay(const std::string& device,
                       const std::string& file,
                       const Bytes& envelope) {
  relay_.Run(device, file, envelope);
}

void FlowRunner::SendFiles(std::string peer, std::vector<base::FilePath> files) {
  const Bytes to = FromHex(peer);
  const std::string name = NameOf(to);
  const int how = HowSent(to);
  bool kept = !files.empty();
  for (const base::FilePath& file : files) {
    std::optional<int64_t> size = base::GetFileSize(file);
    std::optional<std::vector<uint8_t>> data;
    if (size && *size >= 0 && static_cast<uint64_t>(*size) <= kLargestFile) {
      data = base::ReadFileToBytes(file);
    }
    std::string mime;
    if (!net::GetMimeTypeFromFile(file, &mime)) {
      mime = "application/octet-stream";
    }
    kept = data &&
           engine_->SendFile(to, *data, file.BaseName().AsUTF8Unsafe(), mime,
                             base::StartsWith(mime, "image/")) &&
           kept;
  }
  sent_.Run(name, kept ? how : -1);
}

void FlowRunner::ForgetItem(std::string item, std::string peer, bool mine) {
  engine_->Forget(FromHex(item), FromHex(peer), mine);
}

const Item* FlowRunner::FindItem(const std::string& item,
                                 const std::string& peer,
                                 bool mine) const {
  const Bytes id = FromHex(item);
  const Bytes from = FromHex(peer);
  for (const Item& i : engine_->items()) {
    if (i.id == id && i.peer == from && i.mine == mine) {
      return &i;
    }
  }
  return nullptr;
}

std::string FlowRunner::ItemText(std::string item,
                                 std::string peer,
                                 bool mine) {
  const Item* found = FindItem(item, peer, mine);
  return found ? found->text : std::string();
}

base::FilePath FlowRunner::ItemFile(std::string item,
                                    std::string peer,
                                    bool mine) {
  const Item* found = FindItem(item, peer, mine);
  if (!found || found->file.empty()) {
    return base::FilePath();
  }
  const base::FilePath path = base::FilePath::FromUTF8Unsafe(found->file);
  return base::PathExists(path) ? path : base::FilePath();
}

std::string FlowRunner::NameOf(const Bytes& peer) const {
  for (const auto* list : {&engine_->peers(), &engine_->account()}) {
    for (const Peer& p : *list) {
      if (p.id == peer) {
        return p.name;
      }
    }
  }
  return std::string();
}

void FlowRunner::Changed() {
  // Several things often change at once; the screens hear about it once.
  if (state_queued_) {
    return;
  }
  state_queued_ = true;
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
      FROM_HERE,
      base::BindOnce(&FlowRunner::SendState, weak_factory_.GetWeakPtr()));
}

void FlowRunner::SendState() {
  state_queued_ = false;
  base::DictValue state;
  state.Set("usable", engine_->usable());
  state.Set("name", device_name_);
  state.Set("cannotListen", cannot_listen_);

  if (engine_->offering()) {
    const auto qr =
        qr_code_generator::GenerateCode(base::as_byte_span(offer_code_));
    if (qr.has_value()) {
      std::string dots;
      for (uint8_t dot : qr->data) {
        dots += dot & 1 ? '1' : '0';
      }
      base::DictValue offer;
      offer.Set("size", qr->qr_size);
      offer.Set("dots", std::move(dots));
      offer.Set("code", offer_code_);
      offer.Set("expires", static_cast<double>(engine_->offer_expires()));
      state.Set("offer", std::move(offer));
    }
  }
  if (const Peer* asking = engine_->asking()) {
    base::DictValue ask;
    ask.Set("name", asking->name);
    ask.Set("code", engine_->check_code());
    state.Set("asking", std::move(ask));
  }

  base::ListValue peers;
  for (const auto* list : {&engine_->account(), &engine_->peers()}) {
    for (const Peer& p : *list) {
      base::DictValue peer;
      peer.Set("id", base::HexEncode(p.id));
      peer.Set("name", p.name);
      peer.Set("account", list == &engine_->account());
      peer.Set("online", engine_->IsOnline(p.id));
      peers.Append(std::move(peer));
    }
  }
  state.Set("peers", std::move(peers));

  base::ListValue items;
  const std::vector<Item>& all = engine_->items();
  for (size_t n = all.size(); n > 0; --n) {
    const Item& i = all[n - 1];
    base::DictValue item;
    item.Set("id", base::HexEncode(i.id));
    item.Set("peer", base::HexEncode(i.peer));
    item.Set("from", NameOf(i.peer));
    item.Set("account", engine_->IsAccount(i.peer));
    item.Set("mine", i.mine);
    item.Set("delivered", i.delivered);
    item.Set("date", static_cast<double>(i.date));
    item.Set("kind", i.kind);
    std::string text;
    base::TruncateUTF8ToByteSize(i.text, kMaxShownText, &text);
    item.Set("text", std::move(text));
    item.Set("size", static_cast<double>(i.size));
    items.Append(std::move(item));
  }
  state.Set("items", std::move(items));
  changed_.Run(std::move(state));
}

void FlowRunner::Arrived(const Item& item) {
  // A link whole, so that the notice can open it.
  std::string text = item.text;
  if (item.kind != "link" && item.kind != "tab") {
    base::TruncateUTF8ToByteSize(item.text, 200, &text);
  }
  arrived_.Run(NameOf(item.peer), item.kind, std::move(text));
}

void FlowRunner::Tick() {
  engine_->Tick();
  if (listener_ && !engine_->offering()) {
    StopListening();
  }
  const base::TimeTicks now = base::TimeTicks::Now();
  std::vector<int> stuck;
  for (const auto& [link, c] : connections_) {
    if (c->closing && now - c->closing_since > kLongestClose) {
      stuck.push_back(link);
    }
  }
  for (int link : stuck) {
    End(link);
  }
  const bool often = watched_ || !engine_->SealedNames().empty();
  if (engine_->WantsToFind() &&
      (last_look_.is_null() ||
       now - last_look_ >= (often ? kLookOften : kLookSeldom))) {
    last_look_ = now;
    Look();
  }
}

// ---- Being reached, only while a code is on screen -------------------------

void FlowRunner::Listen() {
  if (listener_) {
    return;
  }
  listener_ = std::make_unique<net::TCPServerSocket>(nullptr,
                                                     net::NetLogSource());
  const net::IPEndPoint anywhere(net::IPAddress::IPv4AllZeros(), 0);
  if (listener_->Listen(anywhere, /*backlog=*/8,
                        /*ipv6_only=*/std::nullopt) != net::OK) {
    listener_.reset();
    return;
  }
  Accept();
}

void FlowRunner::StopListening() {
  listener_.reset();
  accepted_.reset();
}

void FlowRunner::Accept() {
  // Waits for the next one from a fresh task, so a rush of callers can't keep
  // this thread from its other work.
  if (!listener_) {
    return;
  }
  const int result = listener_->Accept(
      &accepted_,
      base::BindOnce(&FlowRunner::OnAccept, weak_factory_.GetWeakPtr()));
  if (result != net::ERR_IO_PENDING) {
    OnAccept(result);
  }
}

void FlowRunner::OnAccept(int result) {
  std::unique_ptr<net::StreamSocket> socket = std::move(accepted_);
  if (result == net::OK && socket) {
    if (const std::optional<int> link = engine_->Accepted()) {
      auto c = std::make_unique<Connection>();
      c->socket = std::move(socket);
      c->connected = true;
      connections_[*link] = std::move(c);
      Read(*link);
    }
  }
  base::SingleThreadTaskRunner::GetCurrentDefault()->PostDelayedTask(
      FROM_HERE,
      base::BindOnce(&FlowRunner::Accept, weak_factory_.GetWeakPtr()),
      result == net::OK ? base::TimeDelta() : base::Seconds(1));
}

std::vector<std::string> FlowRunner::Reach(uint16_t port) const {
  net::NetworkInterfaceList networks;
  net::GetNetworkList(&networks, net::EXCLUDE_HOST_SCOPE_VIRTUAL_INTERFACES);
  std::vector<std::string> likely;
  std::vector<std::string> others;
  for (const net::NetworkInterface& n : networks) {
    if (!n.address.IsIPv4() || n.address.IsLoopback() ||
        n.address.IsLinkLocal() || n.address.IsZero()) {
      continue;
    }
    // Home and office networks first, then VPNs and the like.
    const bool home =
        !n.address.IsPubliclyRoutable() &&
        (n.type == net::NetworkChangeNotifier::CONNECTION_WIFI ||
         n.type == net::NetworkChangeNotifier::CONNECTION_ETHERNET);
    (home ? likely : others)
        .push_back(net::IPEndPoint(n.address, port).ToString());
  }
  likely.insert(likely.end(), others.begin(), others.end());
  if (likely.size() > 8) {
    likely.resize(8);
  }
  return likely;
}

// ---- Connections ----------------------------------------------------------

void FlowRunner::Dial(int link, const std::string& address, uint16_t port) {
  auto c = std::make_unique<Connection>();
  net::IPAddress ip;
  int result = net::ERR_ADDRESS_INVALID;
  // Only devices nearby, whatever an answer on the network claims.
  if (ip.AssignFromIPLiteral(address) && !ip.IsPubliclyRoutable() &&
      !ip.IsMulticast() && !ip.IsZero()) {
    c->socket = std::make_unique<net::TCPClientSocket>(
        net::AddressList(net::IPEndPoint(ip, port)), nullptr, nullptr, nullptr,
        net::NetLogSource(), net::handles::kInvalidNetworkHandle);
    result = c->socket->Connect(base::BindOnce(
        &FlowRunner::OnConnect, weak_factory_.GetWeakPtr(), link));
  }
  connections_[link] = std::move(c);
  if (result != net::ERR_IO_PENDING) {
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&FlowRunner::OnConnect,
                                  weak_factory_.GetWeakPtr(), link, result));
  }
}

void FlowRunner::OnConnect(int link, int result) {
  const auto it = connections_.find(link);
  if (it == connections_.end()) {
    return;
  }
  if (result != net::OK || it->second->closing) {
    return End(link);
  }
  it->second->connected = true;
  engine_->Connected(link);
  Read(link);
}

void FlowRunner::Read(int link) {
  const auto it = connections_.find(link);
  if (it == connections_.end() || it->second->closing) {
    return;
  }
  Connection& c = *it->second;
  if (!c.read_buffer) {
    c.read_buffer = base::MakeRefCounted<net::IOBufferWithSize>(
        static_cast<size_t>(kReadSize));
  }
  const int result = c.socket->Read(
      c.read_buffer.get(), kReadSize,
      base::BindOnce(&FlowRunner::OnRead, weak_factory_.GetWeakPtr(), link));
  if (result != net::ERR_IO_PENDING) {
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&FlowRunner::OnRead,
                                  weak_factory_.GetWeakPtr(), link, result));
  }
}

void FlowRunner::OnRead(int link, int result) {
  const auto it = connections_.find(link);
  if (it == connections_.end() || it->second->closing) {
    return;
  }
  if (result <= 0) {
    return End(link);
  }
  const auto got =
      it->second->read_buffer->span().first(static_cast<size_t>(result));
  // May end the connection, so nothing of it is used afterwards.
  engine_->Received(link, Bytes(got.begin(), got.end()));
  Read(link);
}

void FlowRunner::Write(int link, const Bytes& bytes) {
  const auto it = connections_.find(link);
  if (it == connections_.end() || it->second->closing) {
    return;
  }
  Connection& c = *it->second;
  const bool idle = !c.writing && c.queue.empty();
  c.queue.push_back(bytes);
  if (idle) {
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&FlowRunner::WriteMore,
                                  weak_factory_.GetWeakPtr(), link));
  }
}

void FlowRunner::WriteMore(int link) {
  const auto it = connections_.find(link);
  if (it == connections_.end()) {
    return;
  }
  Connection& c = *it->second;
  if (!c.writing) {
    if (c.queue.empty()) {
      if (c.closing) {
        End(link);
      } else {
        engine_->Wrote(link);
      }
      return;
    }
    auto whole =
        base::MakeRefCounted<net::VectorIOBuffer>(std::move(c.queue.front()));
    c.queue.pop_front();
    const size_t size = static_cast<size_t>(whole->size());
    c.writing =
        base::MakeRefCounted<net::DrainableIOBuffer>(std::move(whole), size);
  }
  const int result = c.socket->Write(
      c.writing.get(), c.writing->BytesRemaining(),
      base::BindOnce(&FlowRunner::OnWrite, weak_factory_.GetWeakPtr(), link),
      kTraffic);
  if (result != net::ERR_IO_PENDING) {
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE, base::BindOnce(&FlowRunner::OnWrite,
                                  weak_factory_.GetWeakPtr(), link, result));
  }
}

void FlowRunner::OnWrite(int link, int result) {
  const auto it = connections_.find(link);
  if (it == connections_.end()) {
    return;
  }
  if (result <= 0) {
    return End(link);
  }
  Connection& c = *it->second;
  c.writing->DidConsume(result);
  if (c.writing->BytesRemaining() == 0) {
    c.writing.reset();
  }
  WriteMore(link);
}

void FlowRunner::Close(int link) {
  const auto it = connections_.find(link);
  if (it == connections_.end() || it->second->closing) {
    return;
  }
  Connection& c = *it->second;
  c.closing = true;
  c.closing_since = base::TimeTicks::Now();
  if (!c.connected || (!c.writing && c.queue.empty())) {
    // Not from inside this call: the caller may be reading from it.
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE,
        base::BindOnce(&FlowRunner::End, weak_factory_.GetWeakPtr(), link));
  }
}

void FlowRunner::End(int link) {
  const auto it = connections_.find(link);
  if (it == connections_.end()) {
    return;
  }
  const bool asked_for = it->second->closing;
  connections_.erase(it);
  if (!asked_for) {
    engine_->Closed(link);
  }
}

// ---- Finding devices ------------------------------------------------------

void FlowRunner::Look() {
  searches_.clear();
  ++round_;
  net::NetworkInterfaceList networks;
  net::GetNetworkList(&networks, net::EXCLUDE_HOST_SCOPE_VIRTUAL_INTERFACES);
  std::set<uint32_t> asked;
  for (const net::NetworkInterface& n : networks) {
    if (!n.address.IsIPv4() || n.address.IsLoopback() ||
        !asked.insert(n.interface_index).second || asked.size() > 8) {
      continue;
    }
    auto search = std::make_unique<Search>();
    search->socket = std::make_unique<net::UDPSocket>(
        net::DatagramSocket::DEFAULT_BIND, nullptr, net::NetLogSource());
    search->buffer = base::MakeRefCounted<net::IOBufferWithSize>(size_t{9000});
    net::UDPSocket& socket = *search->socket;
    if (socket.Open(net::ADDRESS_FAMILY_IPV4) != net::OK ||
        socket.SetMulticastInterface(n.interface_index) != net::OK ||
        socket.Bind(net::IPEndPoint(n.address, 0)) != net::OK) {
      continue;
    }
    const Bytes question = FinderQuestion();
    auto packet = base::MakeRefCounted<net::VectorIOBuffer>(question);
    net::IPAddress group;
    if (!group.AssignFromIPLiteral(kMulticastAddress)) {
      continue;
    }
    const int sent = socket.SendTo(
        packet.get(), static_cast<int>(question.size()),
        net::IPEndPoint(group, kMulticastPort), base::DoNothing());
    if (sent < 0 && sent != net::ERR_IO_PENDING) {
      continue;
    }
    searches_.push_back(std::move(search));
  }
  for (size_t i = 0; i < searches_.size(); ++i) {
    ReadAnswers(i);
  }
}

void FlowRunner::ReadAnswers(size_t search) {
  Search& s = *searches_[search];
  const int result = s.socket->RecvFrom(
      s.buffer.get(), s.buffer->size(), &s.from,
      base::BindOnce(&FlowRunner::OnAnswer, weak_factory_.GetWeakPtr(), search,
                     round_));
  if (result != net::ERR_IO_PENDING) {
    base::SingleThreadTaskRunner::GetCurrentDefault()->PostTask(
        FROM_HERE,
        base::BindOnce(&FlowRunner::OnAnswer, weak_factory_.GetWeakPtr(),
                       search, round_, result));
  }
}

void FlowRunner::OnAnswer(size_t search, uint32_t round, int result) {
  // The sockets of an earlier round are gone, and their places taken.
  if (round != round_ || search >= searches_.size() || result <= 0) {
    return;
  }
  const auto got = searches_[search]->buffer->span().first(
      static_cast<size_t>(result));
  engine_->Saw(ReadFinderAnswer(Bytes(got.begin(), got.end())));
  ReadAnswers(search);
}

}  // namespace slick::flow
