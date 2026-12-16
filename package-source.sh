#!/bin/zsh
set -eu
cd "$(dirname "$0")"

files=(package-dmg.sh Language.hpp localize.py English.json main.mm Usage.hpp Calibration.hpp History.hpp Projects.hpp MenuBar.hpp Export.hpp MCP.hpp Showcase.hpp AIHandoff.hpp index.html night.css icon.m Info.plist build.sh package-source.sh README.md README.en.md preview.png cli-preview.png LICENSE .gitignore)
name="codex-meter-$(plutil -extract CFBundleShortVersionString raw Info.plist)"
archive="$name-source.zip"
mkdir -p build
stage="$(mktemp -d "$PWD/build/source.XXXXXXXX")"
trap 'rm -rf "$stage"' EXIT

# Assemble a fresh archive so older entries and macOS extended attributes stay out.
mkdir "$stage/$name"
entries=()
for file in "${files[@]}"; do
  cp -X "$file" "$stage/$name/$file"
  entries+=("$name/$file")
done
(cd "$stage" && /usr/bin/zip -qX "$archive" "${entries[@]}")
mv "$stage/$archive" "build/$archive"
print "build/$archive"
