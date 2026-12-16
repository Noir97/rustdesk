#!/bin/bash
set -euo pipefail
cd "$(dirname "$0")"
build="${1:-build}"
opus="${OPUS_PREFIX:-/opt/homebrew/opt/opus}"
test -f "$opus/include/opus/opus.h" && test -f "$opus/lib/libopus.a" || { echo "Existing Opus development files required"; exit 1; }
mkdir -p "$build"
ulimit -c 0
xcrun clang -mmacosx-version-min="$(sw_vers -productVersion)" -std=c11 -Wall -Wextra -Werror -I"$opus/include" tests/offline.c "$opus/lib/libopus.a" -framework CoreFoundation -o "$build/offline"
"$build/offline" "$(cd "$build" && pwd)/RDMicLab.driver"
