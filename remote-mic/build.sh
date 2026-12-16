#!/bin/bash
# Offline build only. Never installs or loads the bundle into Core Audio.
set -euo pipefail
cd "$(dirname "$0")"
build="${1:-build}"
d="$build/RDMicLab.driver"
mkdir -p "$d/Contents/MacOS"
plutil -lint hal/Info.plist
cp hal/Info.plist "$d/Contents/"
xcrun clang -std=c11 -Wall -Wextra -Werror -Wno-unused-parameter -fvisibility=hidden -O2 \
  -arch arm64 -arch x86_64 -mmacosx-version-min=12.3 -bundle hal/driver.c \
  -framework CoreFoundation -o "$d/Contents/MacOS/RDMicLab"
codesign --force --sign - --timestamp=none "$d"
codesign --verify --strict --verbose=2 "$d"
lipo -archs "$d/Contents/MacOS/RDMicLab"
