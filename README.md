# Slick for iPhone: blocking rules

Slick on iPhone fetches these files to keep its blocking up to date. They hold only blocking rules, and Slick uses them only if `manifest.sig` matches its own signing key.

They are generated from EasyList and EasyPrivacy (GPL-3.0 or CC BY-SA 3.0, https://easylist.to), uBlock Origin's filter lists (GPL-3.0, https://github.com/uBlockOrigin/uAssets) and Brave's lists (MPL-2.0, https://github.com/brave/adblock-lists), changed into the format iOS needs, with a few addresses added by Slick. The source lists' licenses apply to them.

This branch holds no app code.
