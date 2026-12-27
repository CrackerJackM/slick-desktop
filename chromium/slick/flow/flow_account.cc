// Copyright 2026 Redline Development
// Use of this source code is governed by the GPL-3.0 license that can be
// found in the LICENSE file.

#include "chrome/browser/slick/flow/flow_account.h"

#include <algorithm>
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
// while a computer hasn't written one. Whoever wrote theirs last comes last;
// an old sign-in of this computer can still be there with the same card.
bool ReadList(const Bytes& data,
              std::vector<AccountDevice>* others,
              Bytes* mine,
              const Bytes& card_here,
              bool* mine_is_last) {
  const std::string text(data.begin(), data.end());
  for (std::string_view line : base::SplitStringPiece(
           text, "\n", base::KEEP_WHITESPACE, base::SPLIT_WANT_NONEMPTY)) {
    const std::vector<std::string_view> parts = base::SplitStringPiece(
        line, " ", base::KEEP_WHITESPACE, base::SPLIT_WANT_ALL);
    if (parts.size() != 4 || parts[1].size() != 32 ||
        parts[1].find_first_not_of("0123456789abcdef") !=
            std::string_view::npos) {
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
    if (*card == card_here) {
      *mine_is_last = parts[0] == "me";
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
  if (!host) {
    return;
  }
  nobody_.Stop();
  const bool counts = signed_in_ && host_;
  const bool this_one = host_.get() == host.get();
  if (std::ranges::none_of(hosts_, [&](const base::WeakPtr<Host>& h) {
        return h.get() == host.get();
      })) {
    hosts_.push_back(std::move(host));
  }
  if (counts && !this_one) {
    return;
  }
  if (busy_) {
    again_ = true;
    return;
  }
  Begin();
}

bool FlowAccount::Choose() {
  if (signed_in_ && host_) {
    return true;
  }
  std::erase_if(hosts_,
                [](const base::WeakPtr<Host>& h) { return !h; });
  signed_in_ = false;
  claimed_ = false;
  after_ = 0;
  held_.clear();
  if (hosts_.empty()) {
    host_ = nullptr;
    return false;
  }
  host_ = hosts_.front();
  // The next one gets its turn if this one can't answer.
  std::ranges::rotate(hosts_, hosts_.begin() + 1);
  return true;
}

void FlowAccount::SetCard(Bytes card) {
  // New keys: what the old ones could open is no use any more.
  card_ = std::move(card);
  after_ = 0;
  held_.clear();
  claimed_ = false;
  if (busy_) {
    again_ = true;
  } else {
    Begin();
  }
}

void FlowAccount::Begin() {
  if (card_.empty() || !Choose()) {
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
  bool mine_is_last = false;
  if (!ReadList(response->data, &devices, &mine, card_, &mine_is_last)) {
    return End(false);
  }
  signed_in_ = true;
  nobody_.Stop();
  // Claimed once only, or two copies of one profile would take turns forever.
  if (mine == card_ && (mine_is_last || claimed_)) {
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
  claimed_ = true;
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
  std::erase_if(hosts_, [&](const base::WeakPtr<Host>& h) {
    return h.get() == host_.get();
  });
  if (std::exchange(signed_in_, false)) {
    delegate_->SetAccount({});
  } else if (hosts_.empty()) {
    // The account may be another profile's that hasn't opened yet. If none
    // speaks up, it was signed out while Slick was closed.
    nobody_.Start(FROM_HERE, kLater,
                  base::BindOnce(&Delegate::SetAccount,
                                 base::Unretained(delegate_.get()),
                                 std::vector<AccountDevice>()));
  }
  host_ = nullptr;
  if (!hosts_.empty()) {
    again_ = true;
  }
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
  if (!retry_.IsRunning()) {
    retry_.Start(FROM_HERE, delay,
                 base::BindOnce(
                     [](base::WeakPtr<FlowAccount> self) {
                       if (self && !self->busy_) {
                         self->Begin();
                       }
                     },
                     weak_factory_.GetWeakPtr()));
  }
}

void FlowAccount::Relay(const std::string& device,
                        const std::string& file,
                        Bytes envelope) {
  if (!host_ || !signed_in_) {
    delegate_->Relayed(file, Engine::Relay::kFailed);
    return Retry(kSoon);
  }
  host_->WriteObject(kSlickAccountProviderId, kSlickShiftVault,
                     Object("to-" + device), std::move(envelope), std::nullopt,
                     std::nullopt,
                     base::BindOnce(&FlowAccount::OnRelayed,
                                    weak_factory_.GetWeakPtr(), file));
}

void FlowAccount::OnRelayed(std::string file, Host::Response response) {
  if (response.has_value()) {
    return delegate_->Relayed(file, Engine::Relay::kSent);
  }
  // The engine tries again once the list was read again. Soon, if the other
  // computer just left.
  const Host::Error error = response.error().error;
  const bool gone = error == Host::Error::kNotFound;
  delegate_->Relayed(file, gone || error == Host::Error::kQuotaExceeded
                               ? Engine::Relay::kNotThisOne
                               : Engine::Relay::kFailed);
  Retry(gone ? kSoon : kLater);
}

}  // namespace slick::flow
