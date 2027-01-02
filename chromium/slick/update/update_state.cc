// Copyright 2026 Redline Development
// Use of this source code is governed by the GPL-3.0 license that can be
// found in the LICENSE file.

#include "chrome/browser/slick/update/update_state.h"

#include <utility>

#include "base/functional/bind.h"
#include "base/functional/callback.h"
#include "base/no_destructor.h"
#include "chrome/browser/lifetime/application_lifetime.h"
#include "content/public/browser/browser_thread.h"

namespace slick::update {

namespace {

struct State {
  base::RepeatingClosure install;
  base::RepeatingClosureList changed;
};

State& GetState() {
  DCHECK_CURRENTLY_ON(content::BrowserThread::UI);
  static base::NoDestructor<State> state;
  return *state;
}

}  // namespace

void SetReady(base::RepeatingClosure install) {
  GetState().install = std::move(install);
  GetState().changed.Notify();
}

void SetReadyToReopen() {
  SetReady(base::BindRepeating(&chrome::AttemptRelaunch));
}

void SetNotReady() {
  if (IsReady()) {
    SetReady(base::RepeatingClosure());
  }
}

bool IsReady() {
  return !GetState().install.is_null();
}

void Install() {
  // A copy: installing may change the state while it runs.
  base::RepeatingClosure install = GetState().install;
  if (install) {
    install.Run();
  }
}

base::CallbackListSubscription AddChangedCallback(
    base::RepeatingClosure callback) {
  return GetState().changed.Add(std::move(callback));
}

}  // namespace slick::update
