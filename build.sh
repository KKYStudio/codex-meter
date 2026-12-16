#!/bin/zsh
set -eu
cd "$(dirname "$0")"
zstd_prefix="${ZSTD_PREFIX:-$(brew --prefix zstd)}"
if [[ ! -f "$zstd_prefix/lib/libzstd.a" ]]; then
  print -u2 "需要 Homebrew 的静态 libzstd。请先安装 Homebrew 并运行 brew install zstd。"
  exit 1
fi

app="Codex 用量计.app/Contents"
mkdir -p build/Meter.iconset "$app/MacOS" "$app/Resources"
export MACOSX_DEPLOYMENT_TARGET=14.0
export TMPDIR="$PWD/build"
python3 localize.py
install -m 644 build/index.en.html "$app/Resources/index.en.html"
xcrun --sdk macosx clang++ -std=c++17 -O2 -fobjc-arc -Wall \
  -I"$zstd_prefix/include" main.mm "$zstd_prefix/lib/libzstd.a" -lsqlite3 \
  -framework AppKit -framework WebKit -framework UniformTypeIdentifiers -o build/Meter
xcrun --sdk macosx clang -fobjc-arc -framework AppKit icon.m -o build/icon
build/icon
iconutil -c icns build/Meter.iconset -o "$app/Resources/Meter.icns"
install -m 755 build/Meter "$app/MacOS/Meter"
install -m 644 Info.plist "$app/Info.plist"
install -m 644 "$zstd_prefix/LICENSE" "$app/Resources/ZSTD-LICENSE"
install -m 644 night.css "$app/Resources/night.css"
install -m 644 index.html "$app/Resources/index.html"
codesign --force --sign - "Codex 用量计.app"
codesign --verify "Codex 用量计.app"
