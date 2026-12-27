// Copyright 2026 Redline Development
// Use of this source code is governed by the GPL-3.0 license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_SLICK_ACCOUNT_ACCOUNT_ID_H_
#define CHROME_BROWSER_SLICK_ACCOUNT_ACCOUNT_ID_H_

namespace browser_sync {

// The built-in extension behind the Slick account. The id follows from the key
// in resources/slick_account/manifest.json.
inline constexpr char kSlickAccountProviderId[] =
    "bmlkhidmjepedlocpbcloekncoaodioo";
inline constexpr char kSlickAccountPage[] =
    "chrome-extension://bmlkhidmjepedlocpbcloekncoaodioo/account.html";

// What that extension passes as a changed vault when the person signed in to
// another account, so that the browser lets go of the old one. Also in
// worker.js.
inline constexpr char kSlickStartOver[] =
    "00000000-0000-4000-8000-736c69636b00";
// The browser reads this object, which doesn't exist, to tell the extension
// how sync is doing: active, starting, paused or blocked is added to it.
inline constexpr char kSlickStatusObject[] = "slick-status-";

}  // namespace browser_sync

#endif  // CHROME_BROWSER_SLICK_ACCOUNT_ACCOUNT_ID_H_
