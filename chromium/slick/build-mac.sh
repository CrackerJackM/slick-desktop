#!/usr/bin/env bash
# Builds Slick for Mac from a clean Helium checkout plus the Slick layer.
#
#   ./build-mac.sh /Volumes/SomeDrive/slick-build            build in a folder on an APFS drive
#   ./build-mac.sh --image /Volumes/Thumb/slick.sparsebundle  build inside a disk image file
#                                                             (for drives that are not APFS; nothing on the drive is erased)
#
# Needs about 110 GB free. The first build takes hours. Re-running continues where it stopped.
set -euo pipefail

here="$(cd "$(dirname "$0")" && pwd)"
pinned_macos="b15ddb202e766a91063d7f1ea81e554bebc7225e"
need_gb=110
arch="${SLICK_ARCH:-arm64}"

if [ "${1:-}" = "--image" ]; then
  image="${2:?give the path for the disk image file}"
  if [ ! -e "$image" ]; then
    echo "Creating a growable APFS disk image at $image (up to 220 GB, starts small)"
    hdiutil create -type SPARSEBUNDLE -fs APFS -size 220g -volname SlickBuild "$image"
  fi
  if [ ! -d /Volumes/SlickBuild ]; then hdiutil attach "$image" -nobrowse; fi
  work="/Volumes/SlickBuild/slick-build"
else
  work="${1:?usage: build-mac.sh <work folder> | --image <path.sparsebundle>}"
fi
mkdir -p "$work"

free_gb=$(df -g "$work" | awk 'NR==2 {print $4}')
if [ ! -d "$work/helium-macos/build/src" ] && [ "$free_gb" -lt "$need_gb" ]; then
  echo "Only $free_gb GB free at $work. A Chromium build needs about $need_gb GB." >&2
  exit 1
fi

echo "== Tools"
for formula in python@3.13 wget zstd coreutils readline quilt; do
  brew list --formula "$formula" >/dev/null 2>&1 || brew install "$formula"
done
python3 -c 'import requests, PIL' 2>/dev/null || pip3 install --user --break-system-packages requests pillow
xcodebuild -showComponent MetalToolchain 2>/dev/null | grep -q "Status: installed" || xcodebuild -downloadComponent MetalToolchain

echo "== Helium sources (build scripts and patches only; Chromium itself is downloaded by Helium's build)"
if [ ! -d "$work/helium-macos/.git" ]; then
  git clone https://github.com/imputnet/helium-macos.git "$work/helium-macos"
  git -C "$work/helium-macos" checkout "$pinned_macos"
  git -C "$work/helium-macos" submodule update --init --recursive
  python3 "$here/layer.py" --platform-repo "$work/helium-macos"
  touch "$work/helium-macos/.slick-layered"
elif [ ! -e "$work/helium-macos/.slick-layered" ]; then
  echo "$work/helium-macos exists but the Slick layer was not applied. Remove it and run again." >&2
  exit 1
fi

echo "== Build ($arch). This is the long part."
cd "$work/helium-macos"
caffeinate -dimsu ./build.sh "$arch"
echo "== Done. The app is in $work/helium-macos/build/src/out/Default/Slick.app and a .dmg is in $work/helium-macos/build/"
