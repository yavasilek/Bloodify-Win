#!/bin/bash
# The check before a release: `check.sh` against the pretended Spotify, `check.sh mine` also against the real one, with
# the sign-in of this Mac (it only reads, and nothing is heard). One line for all that is well, and what is not in full.
# `check.sh keep` makes the pictures of now the ones to compare with; after a release.
cd "$(dirname "$0")/../.." || exit 1; source env.sh; W=$PWD/out/fake; O=$PWD/out/check; mkdir -p "$O"; bad=0
part() { # NAME COMMAND..: all its lines go to a file, those that begin with BAD here
  local name=$1 t=$SECONDS; shift; "$@" > "$O/$name.txt" 2>&1; local r=$?
  if [ $r = 0 ] && ! grep -q "^BAD" "$O/$name.txt"; then echo "ok    $name ($((SECONDS - t)) s)"; else echo "BAD   $name ($((SECONDS - t)) s), all of it in out/check/$name.txt"; grep "^BAD" "$O/$name.txt" | cut -c1-300 || tail -5 "$O/$name.txt"; bad=1; fi; }
lim() { perl -e 'my $t=shift; my $p=fork; if(!$p){exec @ARGV or die} $SIG{TERM}=sub{kill "KILL",$p; exit 143}; $SIG{ALRM}=sub{kill "KILL",$p; print "BAD   took too long\n"; exit 124}; alarm $t; waitpid $p,0; exit($?>>8)' "$@"; }

tests() { lim 900 blood test librespot sound sound.tone vorbis visuals visuals.metal soloist bloodify bloodify.wire bloodify.engine; }
build() {
  [ -x "$W/patched/fake/target/debug/fake" ] && [ -z "$(find librespot/fake/src -newer "$W/patched/fake/target/debug/fake")" ] || bash librespot/fake/setup.sh || return 1
  blood build --release librespot.fake.main -o "$W/spotfake" && blood build --release bloodify.shots.main -o "$W/shots" && blood build --release --opt 2 --lto full bloodify.real.main -o "$W/real"; }
connection() { W=$W bash librespot/fake/test.sh; }
# app MANNERS WORDS..: the real app in a window nobody sees, with real clicks and keys, against a fresh pretended Spotify
app() { (
  H=$(mktemp -d); trap 'kill $F 2> /dev/null; rm -rf "$H"' EXIT; for v in $1; do export "$v"; done; shift
  export FAKE_KEY=$(xxd -p "$W/patched/fake/n.bin" | tr -d '\n') FAKE_OGG=${OGG:-$W/song.ogg} FAKE_LOG=$H/log FAKE_PICS=$PWD/app/bloodify/pretend/covers MallocSpaceEfficient=1
  # A sign-in as the pretended Spotify gives it.
  [ "$1" = first ] || printf '\010\001\022\010fakeuser\030\001"\014\000stored\377blob*(0123456789012345678901234567890123456789' > "$H/vault"
  "$W/patched/fake/target/debug/fake" serve > "$H/ports" 2> "$H/err" & F=$!
  for i in $(seq 100); do [ -s "$H/ports" ] && break; sleep 0.05; done; read -r FAKE_PORT _ < "$H/ports"; export FAKE_PORT
  if [ "$1" = first ]; then # curl is the browser
    (for i in $(seq 300); do [ -s "$H/browse" ] && break; sleep 0.1; done; sleep 1; url=$(cat "$H/browse"); curl -s -m 20 -L "http://127.0.0.1:$FAKE_PORT/${url#https://}" -o /dev/null) & fi
  lim 180 "$W/real" "$H" "$@"
); }
pictures() { # as they were at the last release, to the pixel
  rm -rf "$O/new"; mkdir -p "$O/new/1x" "$O/new/2x"; ONE=1 "$W/shots" "$O/new/1x" > /dev/null 2>&1; "$W/shots" "$O/new/2x" > /dev/null 2>&1
  [ -d "$O/kept" ] || { cp -R "$O/new" "$O/kept"; echo "the first pictures are kept"; return; }
  local n=0 f; for f in $(cd "$O/new"; ls */*.png); do cmp -s "$O/new/$f" "$O/kept/$f" || { echo "BAD   $f looks different: look at it"; n=1; }; done; return $n; }
mine() {
  local was=; if pgrep -x Bloodify > /dev/null; then
    [ "$(pmset -g assertions | grep -c audio-out)" = 0 ] || { echo "BAD   Bloodify is playing: not disturbed"; return 1; }
    was=1; osascript -e 'tell application "System Events" to tell process "Bloodify" to click menu item "Quit Bloodify" of menu 1 of menu bar item 2 of menu bar 1' > /dev/null; for i in $(seq 40); do pgrep -x Bloodify > /dev/null || break; sleep 0.5; done; fi
  [ -n "$was" ] && trap "open -g /Applications/Bloodify.app" EXIT # also when this is stopped halfway
  # The sign-in in the Keychain opens to Bloodify only, so that is its name. macOS asks for the password once for a new build.
  local H; H=$(mktemp -d); cp "$W/real" "$H/real"; codesign --force --sign "Bloodify Local" --identifier com.awesamarth.bloodify "$H/real" 2> /dev/null
  MallocSpaceEfficient=1 lim 170 "$H/real" "$H" mine; local r=$?; rm -rf "$H"; return $r; }

[ "$1" = keep ] && { rm -rf "$O/kept"; mv "$O/new" "$O/kept" && echo "kept"; exit; }
if [ -n "$2" ] || [ "$1" = only ]; then part "$2" "$2"; exit $bad; fi
part build build; [ $bad = 0 ] || exit 1
part tests tests
part pictures pictures
part limits app "FAKE_MANY=1 FAKE_PIECES=60 FAKE_NET=40" limits
part connection connection & c=$!
part first app "FAKE_MANY=1 FAKE_BUSY=2 FAKE_PIECES=30 FAKE_NET=40" first
part search app "FAKE_PIECES=30 FAKE_NET=40" asking
part hands app "FAKE_PIECES=30 FAKE_NET=40" go
wait $c; grep -q "^BAD" "$O/connection.txt" && bad=1
[ "$1" = mine ] && part mine mine
[ $bad = 0 ] && echo "all is well" || echo "NOT READY"
exit $bad
