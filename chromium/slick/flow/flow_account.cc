// Copyright 2026 Redline Development
// Use of this source code is governed by the GPL-3.0 license that can be
// found in the LICENSE file.

#include "chrome/browser/slick/flow/flow_account.h"

#include <optional>
#include <string_view>
#include <utility>

#include "base/base64.h"
#include "base/functional/bind.h"
#include "base/location.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "chrome/browser/slick/account/account_id.h"

namespace slick::flow {

namespace {

using browser_sync::kSlickAccountProviderId;
using browser_sync::kSlickShiftObject;
using browser_sync::kSlickShiftVault;

constexpr size_t kMostList = 256 * 1024;
constexpr size_t kMostMessage = 4 * 1024 * 1024;
constexpr base::TimeDelta kSoon = base::Seconds(5);
constexpr base::TimeDelta kLater = base::Seconds(60);

std::string Object(std::string_view what) {
  return std::string(kSlickShiftObject).append(what);
}

// One computer per line: whether it is this one (me or other), the server's
// name for it, its name and its card, the last two in base64. A card is "-"
// while a computer hasn't written one.
bool ReadList(const Bytes& data,
              std::vector<AccountDevice>* others,
              Bytes* mine) {
  const std::string text(data.begin(), data.end());
  for (std::string_view line : base::SplitStringPiece(
           text, "\n", base::KEEP_WHITESPACE, base::SPLIT_WANT_NONEMPTY)) {
    const std::vector<std::string_view> parts = base::SplitStringPiece(
        line, " ", base::KEEP_WHITESPACE, base::SPLIT_WANT_ALL);
    if (parts.size() != 4 || parts[1].empty()) {
      return false;
    }
    if (parts[3] == "-") {
      continue;
    }
    std::string name;
    std::optional<std::vector<uint8_t>> card = base::Base64Decode(parts[3]);
    if (!card || !base::Base64Decode(parts[2], &name)) {
      return false;
    }
    if (parts[0] == "me") {
      *mine = *std::move(card);
      continue;
    }
    AccountDevice device;
    device.device = std::string(parts[1]);
    device.name = std::move(name);
    device.card = *std::move(card);
    others->push_back(std::move(device));
  }
  return true;
}

}  // namespace

FlowAccount::FlowAccount(Delegate* delegate) : delegate_(delegate) {}
FlowAccount::~FlowAccount() = default;

void FlowAccount::Look(base::WeakPtr<Host> host) {
  if (!host || (host_ && host_.get() != host.get() && signed_in_)) {
    return;
  }
  if (host_.get() != host.get()) {
    host_ = std::move(host);
    after_ = 0;
    held_.clear();
  }
  if (busy_) {
    again_ = true;
    return;
  }
  Begin();
}

void FlowAccount::SetCard(Bytes card) {
  // New keys: what the old ones could open is no use any more.
  card_ = std::move(card);
  after_ = 0;
  held_.clear();
  if (host_) {
    Look(host_);
  }
}

void FlowAccount::Begin() {
  if (!host_ || card_.empty()) {
    return;
  }
  busy_ = true;
  again_ = false;
  reread_ = false;
  retry_.Stop();
  ReadDevices();
}

void FlowAccount::ReadDevices() {
  if (!host_) {
    return End(false);
  }
  host_->ReadObject(kSlickAccountProviderId, kSlickShiftVault,
                    Object("devices"), kMostList,
                    base::BindOnce(&FlowAccount::OnDevices,
                                   weak_factory_.GetWeakPtr()));
}

void FlowAccount::OnDevices(Host::Response response) {
  if (!response.has_value()) {
    if (response.error().error == Host::Error::kAuthRequired) {
      return SignedOut();
    }
    return End(false);
  }
  std::vector<AccountDevice> devices;
  Bytes mine;
  if (!ReadList(response->data, &devices, &mine)) {
    return End(false);
  }
  signed_in_ = true;
  if (mine == card_) {
    delegate_->SetAccount(std::move(devices));
    return ReadNext();
  }
  if (!host_) {
    return End(false);
  }
  host_->WriteObject(
      kSlickAccountProviderId, kSlickShiftVault, Object("card"), card_,
      std::nullopt, std::nullopt,
      base::BindOnce(&FlowAccount::OnCardWritten, weak_factory_.GetWeakPtr(),
                     std::move(devices)));
}

void FlowAccount::OnCardWritten(std::vector<AccountDevice> devices,
                                Host::Response response) {
  if (!response.has_value()) {
    return End(false);
  }
  delegate_->SetAccount(std::move(devices));
  ReadNext();
}

void FlowAccount::ReadNext() {
  if (!host_) {
    return End(false);
  }
  host_->ReadObject(
      kSlickAccountProviderId, kSlickShiftVault,
      Object("next-" + base::NumberToString(after_)), kMostMessage,
      base::BindOnce(&FlowAccount::OnNext, weak_factory_.GetWeakPtr()));
}

void FlowAccount::OnNext(Host::Response response) {
  if (!response.has_value()) {
    if (response.error().error == Host::Error::kAuthRequired) {
      return SignedOut();
    }
    return End(response.error().error == Host::Error::kNotFound);
  }
  // The number the server gave the message, a dot, and who sent it.
  const size_t dot = response->revision.find('.');
  uint64_t number = 0;
  if (dot == std::string::npos ||
      !base::StringToUint64(
          std::string_view(response->revision).substr(0, dot), &number) ||
      number <= after_) {
    return End(false);
  }
  delegate_->TakeRelayed(
      std::move(response->data),
      base::BindOnce(&FlowAccount::OnTaken, weak_factory_.GetWeakPtr(), number,
                     response->revision.substr(dot + 1)));
}

void FlowAccount::OnTaken(uint64_t number,
                          std::string sender,
                          Engine::Taken taken) {
  switch (taken) {
    case Engine::Taken::kUnknown:
      // Perhaps it joined after the list was read. If it still isn't there,
      // it was signed out, and what it sent is dropped.
      if (!std::exchange(reread_, true)) {
        return ReadDevices();
      }
      break;
    case Engine::Taken::kMore:
      reread_ = false;
      after_ = number;
      held_[sender].push_back(number);
      return ReadNext();
    case Engine::Taken::kFailed:
      after_ = 0;
      held_.clear();
      return End(false);
    case Engine::Taken::kDone:
      break;
  }
  reread_ = false;
  after_ = number;
  std::vector<uint64_t> numbers = std::move(held_[sender]);
  held_.erase(sender);
  numbers.push_back(number);
  FinishWith(std::move(numbers));
}

void FlowAccount::FinishWith(std::vector<uint64_t> numbers) {
  if (numbers.empty()) {
    return ReadNext();
  }
  if (!host_) {
    return End(false);
  }
  const uint64_t number = numbers.back();
  numbers.pop_back();
  host_->WriteObject(
      kSlickAccountProviderId, kSlickShiftVault,
      Object("done-" + base::NumberToString(number)), {1}, std::nullopt,
      std::nullopt,
      base::BindOnce(&FlowAccount::OnFinished, weak_factory_.GetWeakPtr(),
                     std::move(numbers)));
}

void FlowAccount::OnFinished(std::vector<uint64_t> numbers,
                             Host::Response response) {
  // One that couldn't be cleared comes again after a restart, and is then
  // recognized.
  if (!response.has_value()) {
    return End(false);
  }
  FinishWith(std::move(numbers));
}

void FlowAccount::SignedOut() {
  signed_in_ = false;
  after_ = 0;
  held_.clear();
  delegate_->SetAccount({});
  End(true);
}

void FlowAccount::End(bool ok) {
  busy_ = false;
  if (!ok) {
    Retry(kLater);
  } else if (again_) {
    Begin();
  }
}

void FlowAccount::Retry(base::TimeDelta delay) {
  if (host_ && !retry_.IsRunning()) {
    retry_.Start(FROM_HERE, delay,
                 base::BindOnce(&FlowAccount::Look,
                                weak_factory_.GetWeakPtr(), host_));
  }
}

void FlowAccount::Relay(const std::string& device,
                        const std::string& file,
                        Bytes envelope) {
  if (!host_) {
    return delegate_->Relayed(file, false);
  }
  host_->WriteObject(kSlickAccountProviderId, kSlickShiftVault,
                     Object("to-" + device), std::move(envelope), std::nullopt,
                     std::nullopt,
                     base::BindOnce(&FlowAccount::OnRelayed,
                                    weak_factory_.GetWeakPtr(), file));
}

void FlowAccount::OnRelayed(std::string file, Host::Response response) {
  delegate_->Relayed(file, response.has_value());
  if (!response.has_value()) {
    // The engine sends nothing more until the list was read again. Soon, if
    // the other computer just left.
    Retry(response.error().error == Host::Error::kNotFound ? kSoon : kLater);
  }
}

}  // namespace slick::flow
