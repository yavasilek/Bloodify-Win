#!/bin/bash
# Builds out/Bloodify.app: the program, its fonts, its icon, and a signature that stays the same from build to build.
set -e
cd "$(dirname "$0")/../.."; source env.sh
if [ "$1" = swap ]; then
  [ -d out/Bloodify-next.app ] || { echo "nothing waits to be put in place"; exit 1; }
  if pgrep -x Bloodify > /dev/null; then echo "Bloodify is still running"; exit 1; fi
  rm -rf out/Bloodify.app; mv out/Bloodify-next.app out/Bloodify.app; echo "out/Bloodify.app is the new one"; exit
fi
id=com.awesamarth.bloodify; version=0.2.4; new=out/.Bloodify.app; app=out/Bloodify.app; tmp=$(mktemp -d); trap 'rm -rf "$tmp" "$new"' EXIT
rm -rf "$new"; mkdir -p "$new/Contents/MacOS" "$new/Contents/Resources/fonts"
# Optimized as a whole: a tenth less work while scrolling than module by module, and half a megabyte smaller.
blood build --release --opt 2 --lto full bloodify.main -o "$new/Contents/MacOS/Bloodify"
cp app/bloodify/fonts/*.ttf app/bloodify/fonts/*.txt "$new/Contents/Resources/fonts/"

# Every licence of what is built in, in one file; the About window says in short what this is.
{ cat NOTICE; for f in LICENSE librespot/NOTICE vorbis/NOTICE app/bloodify/NOTICE app/bloodify/fonts/*-OFL.txt licenses/*; do printf '\n\n======== %s ========\n\n' "$f"; cat "$f"; done; } > "$new/Contents/Resources/NOTICES.txt"
cp app/bloodify/mac/Credits.rtf "$new/Contents/Resources/"

# The icon is drawn once and kept; delete it to draw it again.
icon=app/bloodify/icon.icns
if [ ! -f $icon ]; then
  blood build --release bloodify.icon.main -o "$tmp/icon"; "$tmp/icon" "$tmp/1024.png"; mkdir "$tmp/i.iconset"
  for s in 16 32 128 256 512; do
    sips -z $s $s "$tmp/1024.png" --out "$tmp/i.iconset/icon_${s}x$s.png" > /dev/null
    sips -z $((s * 2)) $((s * 2)) "$tmp/1024.png" --out "$tmp/i.iconset/icon_${s}x$s@2x.png" > /dev/null
  done
  iconutil -c icns "$tmp/i.iconset" -o $icon
fi
cp $icon "$new/Contents/Resources/Bloodify.icns"

cat > "$new/Contents/Info.plist" <<P
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
  <key>CFBundleIdentifier</key><string>$id</string>
  <key>CFBundleName</key><string>Bloodify</string>
  <key>CFBundleDisplayName</key><string>Bloodify</string>
  <key>CFBundleExecutable</key><string>Bloodify</string>
  <key>CFBundleIconFile</key><string>Bloodify</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>CFBundleShortVersionString</key><string>$version</string>
  <key>CFBundleVersion</key><string>$version</string>
  <key>LSMinimumSystemVersion</key><string>15.0</string>
  <!-- macOS keeps memory that was given back unless it is told not to: 128 MB while a song plays, 80 with this. -->
  <key>LSEnvironment</key><dict><key>MallocSpaceEfficient</key><string>1</string></dict>
  <key>LSApplicationCategoryType</key><string>public.app-category.music</string>
  <key>LSMultipleInstancesProhibited</key><true/>
  <key>NSHighResolutionCapable</key><true/>
  <key>NSAudioCaptureUsageDescription</key><string>Bloodify plays the sound of Spotify's own player through its equalizer and visualizers. Nothing is recorded or saved.</string>
  <key>NSAppTransportSecurity</key><dict><key>NSAllowsLocalNetworking</key><true/></dict>
  <key>NSHumanReadableCopyright</key><string>© 2026 Awesamarth. MIT License.</string>
</dict></plist>
P

# macOS lets a program read its own Keychain entry when it meets the requirement the entry was made under. Signed without
# a certificate that is usually this very build; here it is the name, so that a new build isn't asked for a password.
# With a certificate called "Bloodify Local" in the Keychain it is that one, which no other program can claim.
sign() { # sign ID FILE
  if security find-identity -p codesigning | grep -q '"Bloodify Local"'; then codesign --force --sign "Bloodify Local" --identifier "$1" "$2"
  else codesign --force --sign - --identifier "$1" -r="designated => identifier \"$1\"" "$2"; fi
}
sign $id "$new"
[ -f out/music ] && sign com.awesamarth.blood-music out/music
codesign --verify --strict "$new"
# A running app is not pulled away from under itself: the new one waits beside it, and the next run of this puts it in place.
if pgrep -x Bloodify > /dev/null; then
  rm -rf out/Bloodify-next.app; mv "$new" out/Bloodify-next.app
  echo "Bloodify is running: the new one is out/Bloodify-next.app. Close Bloodify and run: $0 swap"; exit
fi
rm -rf "$app" out/Bloodify-next.app; mv "$new" "$app"
echo "$app  $(du -sh "$app" | cut -f1)"
