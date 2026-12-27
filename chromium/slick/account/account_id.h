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

}  // namespace browser_sync

#endif  // CHROME_BROWSER_SLICK_ACCOUNT_ACCOUNT_ID_H_
