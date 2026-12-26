#!/bin/sh
# Builds and runs the Flow tests outside the browser.
#   run-flow-tests.sh <boringssl checkout> <library built from it> <Flow test vector.json> [sample to write]
# The library: compile the files listed under "bcm", "crypto" and "ssl" in
# boringssl/gen/sources.json with -DOPENSSL_NO_ASM and put them in an archive.
# Set KEEP to a folder to also get flow_net_test there, which talks over real
# sockets to a program built from the iPhone app's Flow files.
set -e
here="$(cd "$(dirname "$0")" && pwd)"
work="$(mktemp -d)"
mkdir -p "$work/chrome/browser/slick" "$work/third_party/boringssl" "$work/base/memory"
ln -s "$here" "$work/chrome/browser/slick/flow"
ln -s "$1" "$work/third_party/boringssl/src"
printf '#pragma once\ntemplate <class T> using raw_ptr = T*;\n' > "$work/base/memory/raw_ptr.h"
cd "$here"
build() {
  clang++ -std=c++20 -Wall -Wextra -Wno-missing-braces -g -fsanitize=address,undefined \
    -I "$work" -isystem "$1/include" \
    flow_core.cc flow_session.cc flow_tls.cc flow_finder.cc flow_engine.cc "$3" "$2" -o "$4"
}
build "$1" "$2" flow_core_test.cc "$work/core"
build "$1" "$2" flow_engine_test.cc "$work/engine"
"$work/core" "$3" ${4:+"$4"}
"$work/engine"
if [ -n "$KEEP" ]; then build "$1" "$2" flow_net_test.cc "$KEEP/flow_net_test"; fi
rm -rf "$work"
