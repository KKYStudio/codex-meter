#!/bin/zsh
set -eu
cd "$(dirname "$0")"
app="Codex 用量计.app"
version="$(plutil -extract CFBundleShortVersionString raw Info.plist)"
name="Codex-Meter-$version-$(uname -m).dmg"
stage="$(mktemp -d "$PWD/build/dmg.XXXXXXXX")"
trap 'rm -rf "$stage"' EXIT
mkdir "$stage/root"
ditto --noextattr --norsrc "$app" "$stage/root/$app"
codesign --verify --strict "$stage/root/$app"
ln -s /Applications "$stage/root/Applications"
cp -X LICENSE "$stage/root/LICENSE.txt"
cat > "$stage/root/安装说明 - Install.txt" <<'TXT'
将 Codex 用量计拖到 Applications，推出磁盘映像，再从「应用程序」启动。
测试版仅做本地签名，未经 Apple 公证。请核实来源和校验值。
需在此 Mac 上使用过 Codex 才能读取本地记录。

Drag Codex 用量计 into Applications. Eject this image and open the app from Applications.
This beta is ad hoc signed and has no Apple notarization. Verify its source and checksum.
Use Codex locally first so Meter can read its logs.

https://github.com/weekendartists/codex-meter/releases
https://support.apple.com/102445
TXT
hdiutil create -quiet -volname "Codex Meter" -srcfolder "$stage/root" -fs HFS+ -format UDZO "$stage/$name"
mv "$stage/$name" "build/$name"
(cd build && shasum -a 256 "$name" > "$name.sha256")
print "build/$name"
