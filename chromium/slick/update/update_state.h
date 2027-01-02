// Copyright 2026 Redline Development
// Use of this source code is governed by the GPL-3.0 license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_SLICK_UPDATE_UPDATE_STATE_H_
#define CHROME_BROWSER_SLICK_UPDATE_UPDATE_STATE_H_

#include "base/callback_list.h"
#include "base/functional/callback_forward.h"

// What the "Install update" button needs to know. The updaters (Sparkle on the
// Mac, WinSparkle on Windows) download an update and check its signature, then
// say so here. UI thread only.
namespace slick::update {

// An update is ready. `install` finishes it and reopens Slick.
void SetReady(base::RepeatingClosure install);

// Ready, with nothing left to do but reopen Slick. Tabs come back.
void SetReadyToReopen();

// The update went away, for example because installing it failed.
void SetNotReady();

bool IsReady();

// What the button does.
void Install();

// Runs when any of the above changes.
base::CallbackListSubscription AddChangedCallback(
    base::RepeatingClosure callback);

}  // namespace slick::update

#endif  // CHROME_BROWSER_SLICK_UPDATE_UPDATE_STATE_H_
