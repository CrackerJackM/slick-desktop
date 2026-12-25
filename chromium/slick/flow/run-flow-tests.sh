#!/bin/sh
# Builds and runs the Flow core test outside the browser.
#   run-flow-tests.sh <boringssl checkout> <libcrypto.a built from it> <Flow test vector.json> [sample to write]
# libcrypto.a: compile the files listed under "bcm" and "crypto" in
# boringssl/gen/sources.json with -DOPENSSL_NO_ASM and put them in an archive.
set -e
here="$(cd "$(dirname "$0")" && pwd)"
work="$(mktemp -d)"
mkdir -p "$work/chrome/browser/slick" "$work/third_party/boringssl"
ln -s "$here" "$work/chrome/browser/slick/flow"
ln -s "$1" "$work/third_party/boringssl/src"
clang++ -std=c++20 -Wall -Wextra -Werror -O1 -I "$work" -I "$1/include" \
  "$here/flow_core.cc" "$here/flow_core_test.cc" "$2" -o "$work/flow_core_test"
"$work/flow_core_test" "$3" ${4:+"$4"}
rm -rf "$work"
