#!/bin/bash
# Runs `spot` through the pretended Spotify: every line must say ok. First: setup.sh. `test.sh long` adds two minutes
# of keeping a line alive. The sign-in is a file in a folder of its own.
W=${W:-$(cd "$(dirname "$0")/../.." && pwd)/out/fake}; cd "$W" || exit 1; W=$PWD; fake=$W/patched/fake/target/debug/fake
export FAKE_VAULT=$W/vault; rm -f $FAKE_VAULT
export FAKE_KEY=$(xxd -p patched/fake/n.bin | tr -d '\n') FAKE_OGG=$W/song.ogg; bad=0
# Ends a command that takes more than $1 seconds, and with itself when it is ended.
lim() { perl -e 'my $t=shift; my $p=fork; if(!$p){exec @ARGV or die} $SIG{TERM}=$SIG{ALRM}=sub{kill "KILL",$p; exit 124}; alarm $t; waitpid $p,0; exit($?>>8)' "$@"; }
sid() { python3 -c "
n=int('11'*15+'%02x'%$1,16);s=''
while n: s='0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ'[n%62]+s;n//=62
print('spotify:track:'+s.rjust(22,'0'))"; }
# with NAME=VALUE.. -- FUNCTION: a fresh Spotify with these manners
with() {
  ( while [ "$1" != -- ]; do export "$1"; shift; done; shift
    t=$(mktemp -d); export FAKE_LOG=$t/log; lim 400 "$fake" serve > $t/ports 2> $t/err & local server=$!
    for i in $(seq 100); do [ -s $t/ports ] && break; sleep 0.05; done
    read FAKE_PORT ap < $t/ports; export FAKE_PORT t; "$@"; r=$?; { pkill -P $server; wait $server; } 2>/dev/null; rm -rf $t; exit $r ); }
# says NAME WANTED COMMAND..: its output must hold WANTED
says() { local name=$1 want=$2; shift 2; local out; out=$(lim ${LIM:-60} "$@" 2>&1); case "$out" in *"$want"*) echo "ok    $name";; *) echo "BAD   $name: $out"; return 1;; esac; }
login() { # curl is the browser
  lim 60 ./spotfake login --no-browser > $t/out 2>&1 & local p=$!
  for i in $(seq 50); do grep -q '^https' $t/out && break; sleep 0.1; done
  local url=$(grep '^https' $t/out)
  [ -n "$EARLY" ] && python3 - "$url" "$FAKE_PORT" <<'P'
# A browser that opens a line and says nothing, and one that asks and leaves without reading the answer.
import socket,sys,http.client
idle=socket.create_connection(("127.0.0.1",8898))
c=http.client.HTTPConnection("127.0.0.1",int(sys.argv[2])); c.request("GET","/"+sys.argv[1][8:]); to=c.getresponse().getheader("Location")
s=socket.create_connection(("127.0.0.1",8898)); s.sendall(("GET "+to.split(":8898")[1]+" HTTP/1.1\r\nHost: x\r\n\r\n").encode()); s.close()
P
  [ -z "$EARLY" ] && curl -s -m 20 -L "http://127.0.0.1:$FAKE_PORT/${url#https://}" -o /dev/null
  wait $p; tail -1 $t/out; }
logs() { says "$1" "$2" login; }; export -f login lim
sign() { local name=$1 want=$2; local out=$(login); case "$out" in *"$want"*) echo "ok    $name";; *) echo "BAD   $name: $out"; return 1;; esac; }
song() { local name=$1; rm -f $t/o.ogg; lim 60 ./spotfake get $(sid 1) -o $t/o.ogg > $t/o 2>&1; cmp -s $t/o.ogg song.ogg && echo "ok    song: $name" || { echo "BAD   song: $name: $(cat $t/o)"; return 1; }; }
try() { with "$@" || bad=1; }

try FAKE_BAD_SIGNATURE=1 -- sign "a wrong signature" "is not Spotify's"
try FAKE_FREE=1 -- sign "an account without Premium" "needs Spotify Premium"
try FAKE_LOGIN_ERROR=11 -- sign "Premium asked for by the access point" "needs Spotify Premium"
try FAKE_LOGIN_ERROR=12 -- sign "a sign-in that is not valid" "not valid any more"
try FAKE_DECLINE=1 -- sign "declined in the browser" "declined in the browser"
try FAKE_BAD_GRANT=1 -- sign "a code that is too old" "was not valid any more"
try FAKE_AP_DEAD=99 -- sign "no access point at all" "No answer while greeting"
try FAKE_TRY_ANOTHER=2 -- sign "sent on to other access points" "Signed in as fakeuser"
try FAKE_AP_DEAD=3 -- sign "the first access points dead" "Signed in as fakeuser"
try EARLY=1 -- sign "a silent and a hasty browser" "Signed in as fakeuser"
try FAKE_CHALLENGE=1 -- sign "sign in" "Signed in as fakeuser (premium, DE)"
all() {
  local r=0
  says status "premium, DE" ./spotfake status || r=1
  says track "First Artist, Second Artist" ./spotfake track $(sid 1) || r=1
  says lyrics '0:04  Zwei é ♪' ./spotfake lyrics $(sid 1) || r=1
  says "no lyrics" "does not have words" ./spotfake lyrics $(sid 8) || r=1
  says playlists "My Folder/Release Radar" ./spotfake playlists || r=1
  says playlist "5. " ./spotfake playlist spotify:playlist:37i9dQZF1DXbIbVYph0Zr5 || r=1
  says "a playlist that is gone" "does not have that playlist" ./spotfake playlist spotify:playlist:0000000000000000000009 || r=1
  says liked "3 liked songs" ./spotfake liked || r=1
  says search "Found 20 two words" ./spotfake search two words || r=1
  says "another release" "o.ogg" ./spotfake get $(sid 2) -o $t/o.ogg || r=1
  says "not in this country" "not offered in DE" ./spotfake get $(sid 3) -o $t/o.ogg || r=1
  says "not out yet" "not out yet" ./spotfake get $(sid 4) -o $t/o.ogg || r=1
  says "no Vorbis" "format we do not play" ./spotfake get $(sid 5) -o $t/o.ogg || r=1
  says "no such song" "does not have that track" ./spotfake get $(sid 99) -o $t/o.ogg || r=1
  says "seeking" "all the same" ./spotfake seek $(sid 1) song.ogg || r=1
  grep canonical=false $FAKE_LOG | grep -qv connect-state && { echo "BAD   a message is not encoded as Rust does"; r=1; }
  return $r; }
try FAKE_CHALLENGE=1 -- all
try A=1 -- song plain
try FAKE_NO_RESOLVE=0 FAKE_401=1 -- song "a token that is refused once"
try FAKE_DROP_KEY=1 -- song "the line drops while the key is asked"
try FAKE_REFUSE_KEY=1 -- song "a key refused once"
try FAKE_CDN_FAIL=3 -- song "a server error in the middle"
try FAKE_CDN_CUT=2 -- song "a load cut off"
try FAKE_CDN_SLOW=5 -- song "a slow server"
try FAKE_REFUSE_KEY=9 -- says "a key refused for good" "refused the key" ./spotfake get $(sid 1) -o /dev/null
try FAKE_LINE_LIFE=2 -- says "a line made again" "connecting again" ./spotfake hold 8 -v
if [ "$1" = long ]; then
  two() { lim 200 ./spotfake hold 130; [ $(grep -c "AP pong" $FAKE_LOG) = 2 ] && [ $(grep -c "AP hello" $FAKE_LOG) = 1 ] && echo "ok    a line kept for 130 s"; }
  try A=1 -- two
  try FAKE_NO_ACK=1 LIM=100 -- says "a line that fell silent" "silent for too long" ./spotfake hold 85 -v
fi
# A song of 11 MB is never in memory as a whole.
[ -f $W/long.ogg ] || cat song.ogg song.ogg song.ogg song.ogg song.ogg song.ogg song.ogg > long.ogg
long_song() { login > /dev/null; says "a long song in pieces" "all the same" ./spotfake seek $(sid 1) long.ogg; }
try FAKE_OGG=$W/long.ogg -- long_song
try FAKE_OGG=$W/long.ogg FAKE_CDN_CUT=5 -- long_song
# ---- songs on the disk
kept() { # NAME WORDS MANNER: the network goes ten seconds into a song of 12 MB
  export FAKE_GONE=$t/gone; [ -n "$OWN" ] || export FAKE_DISK=$t/disk; login > /dev/null; says "$1" "$2" ./spotfake keep $(sid 1) ${FILE:-long.ogg} $3; }
try FAKE_OGG=$W/long.ogg -- kept "the network goes, the song plays on, repeats and opens again" "kept well"
try FAKE_OGG=$W/long.ogg -- kept "clearing while a song plays" "kept well" clear
try FAKE_OGG=$W/long.ogg FAKE_CDN_CUT=4 -- kept "a load for the disk cut off" "kept well"
part() { # what the disk has from an earlier run is used, and what is damaged there is not
  export FAKE_DISK=$t/disk FAKE_GONE=$t/none LIM=60; login > /dev/null; ./spotfake keep $(sid 1) long.ogg part > /dev/null 2>&1
  local f=$(ls $t/disk/*.song); [ $(stat -f %Lp $f) = 600 ] || { echo "BAD   others may read $f"; return 1; }
  # Sealed as it came: nothing in it looks like Ogg.
  LC_ALL=C grep -qa OggS $f && { echo "BAD   the song lies open on the disk"; return 1; }
  python3 -c 'import sys; sys.exit(bytes.fromhex("0123456789abcdef") in open(sys.argv[1],"rb").read())' $f || { echo "BAD   the key is on the disk"; return 1; }
  local before=$(grep -c "audio/" $FAKE_LOG)
  says "a song from an earlier run" "all the same" ./spotfake seek $(sid 1) long.ogg || return 1
  [ $(grep -c "audio/" $FAKE_LOG) = $before ] || { echo "BAD   it was loaded again"; return 1; }
  python3 - $f <<'P'
import sys,random,os
f=open(sys.argv[1],"r+b"); n=os.path.getsize(sys.argv[1]); random.seed(4)
for i in range(40): f.seek(random.randrange(8192,n)); f.write(b"noise")
f.truncate(n*2//3)
P
  says "a damaged and cut file" "all the same" ./spotfake seek $(sid 1) long.ogg || return 1
  printf 'rubbish' | dd of=$f conv=notrunc 2> /dev/null
  says "a file with a damaged head" "all the same" ./spotfake seek $(sid 1) long.ogg || return 1
  : > $f; says "an empty file" "all the same" ./spotfake seek $(sid 1) long.ogg || return 1
  chmod 500 $t/disk; rm -f $f 2> /dev/null; chmod 400 $f; says "a disk that can not be written" "all the same" ./spotfake seek $(sid 1) long.ogg; local r=$?; chmod 700 $t/disk; return $r; }
try FAKE_OGG=$W/long.ogg -- part
two() { # two programs with the same song and folder
  export FAKE_DISK=$t/disk FAKE_GONE=$t/none; login > /dev/null
  ./spotfake keep $(sid 1) long.ogg part > $t/a 2>&1 & local p=$!; ./spotfake seek $(sid 1) long.ogg > $t/b 2>&1; local x=$?; wait $p && [ $x = 0 ] && says "two programs at once" "kept well" ./spotfake keep $(sid 1) long.ogg; }
try FAKE_OGG=$W/long.ogg -- two
most() { # 30 MB at most: older songs go, other files stay
  export FAKE_DISK=$t/disk FAKE_DISK_MOST=30000000 FAKE_GONE=$t/none; mkdir -p $t/disk; echo mine > $t/disk/notes.txt; login > /dev/null
  python3 - $t/disk <<'P'
import sys,os
for i in range(9):
    p="%s/%040x.song"%(sys.argv[1],i); open(p,"wb").write(b"x"*6000000); os.utime(p,(1000+i,1000+i))
P
  ./spotfake keep $(sid 1) long.ogg part > $t/a 2>&1; sleep 0.5; local k=$(cat $t/disk/*.song | wc -c)
  [ $k -lt 30000000 ] && [ -f $t/disk/notes.txt ] && [ ! -f $t/disk/$(printf %040x 0).song ] && [ -f $t/disk/$(printf %040x 8).song ] && grep -q "whole true" $t/a && echo "ok    at most so much on the disk, the oldest goes" || { echo "BAD   the limit: $k $(ls $t/disk) $(cat $t/a)"; return 1; }
  export FAKE_DISK_MOST=4000000; rm $t/disk/*.song; ./spotfake seek $(sid 1) long.ogg > $t/b 2>&1 && k=$(du -k $t/disk | cut -f1) && [ $k -lt 4000 ] && echo "ok    a song larger than the limit" || { echo "BAD   larger than the limit: $k $(cat $t/b)"; return 1; }; }
try FAKE_OGG=$W/long.ogg -- most
# ---- the first song after a start
# asked: what the pretended Spotify was asked for since line N of its journal
asked() { tail -n +$(($1 + 1)) $FAKE_LOG | sed -nE 's/^HTTP [A-Z]+ ([a-z0-9.-]+)\/([a-z0-9-]*).*/\1:\2/p; s/^AP (login|key).*/\1/p' | sort -u | tr '\n' ' '; }
early() { # after a first run that filled the disk; the lines of the first run are 0 to 2
  export FAKE_DISK=$t/disk; login > /dev/null; lim 60 ./spotfake start $(sid 1) first fill > $t/a 2>&1; local n=$(wc -l < $FAKE_LOG) f=$t/disk/$(printf %040d 0).fact
  grep -qE "point 127.0.0.1 [0-9]+" $f || { echo "BAD   the access point is not remembered: $(cat $t/a $f)"; return 1; }
  cat $t/disk/*.fact | LC_ALL=C grep -qaE "http|verify|Bearer|stored" && { echo "BAD   a secret among the facts"; return 1; }
  $1 "$n" "$f"; }
quick() { says "the first song from the disk" "first bytes" ./spotfake start $(sid 1) first || return 1; [ "$(asked $1)" = "key login " ] && echo "ok    it asks for the key only" || { echo "BAD   it asked for $(asked $1)"; return 1; }; }
plain() { says "the same without telling the session" "premium, DE" ./spotfake start $(sid 1) || return 1; [ "$(asked $1)" = "key login " ] || { echo "BAD   it asked for $(asked $1)"; return 1; }; }
moved() { sed -i '' -E 's/^point .*/point 127.0.0.1 1/' $2; says "the access point of the last time is gone" "first bytes" ./spotfake start $(sid 1) first && says "and the new one is remembered" "point 127.0.0.1 $(cut -d' ' -f2 $t/ports)" cat $2; }
stale() { sed -i '' -E 's/^day .*/day 5/' $2; says "servers of another day" "first bytes" ./spotfake start $(sid 1) first; }
torn() { for x in $t/disk/*.fact; do head -c 100 $x > $t/x; cat $t/x > $x; done; says "damaged facts" "first bytes" ./spotfake start $(sid 1) first; }
fails() { says "$2" "it failed" ./spotfake start $(sid 1) first -v && says "  and says why" "$3" ./spotfake start $(sid 1) first -v; }
free() { fails x "a plan that ended meanwhile" "signed in"; }
abroad() { fails x "another country now, where the song does not play" "in another country now"; }
try A=1 -- early quick
try A=1 -- early plain
try A=1 -- early moved
try A=1 -- early stale
try A=1 -- early torn
try FAKE_FREE_FROM=3 -- early free
try FAKE_ABROAD_FROM=3 -- early abroad
try FAKE_CHALLENGE=1 -- early quick
try FAKE_DROP_KEY=1 -- early quick
try FAKE_REFUSE_KEY=1 -- early quick
# ---- the library
own_app() {
  rm -f $t/app; lim 60 ./spotfake app $(printf 'a%.0s' $(seq 32)) --no-browser > $t/app 2>&1 & local p=$!
  for i in $(seq 50); do grep -q '^https' $t/app 2>/dev/null && break; sleep 0.1; done
  local url=$(grep '^https' $t/app); curl -s -m 20 -L "http://127.0.0.1:$FAKE_PORT/${url#https://}" -o /dev/null; wait $p; tail -1 $t/app; }
state() { ./spotfake playlists; ./spotfake playlist Mine; ./spotfake liked; for k in albums artists shows episodes; do ./spotfake saved $k; done; }
# selftest NAME LINE: `spot selftest` by both ways ends with LINE, and leaves everything as it was
selftest() {
  login > /dev/null; own_app > /dev/null; state > $t/before 2>&1; lim 120 ./spotfake selftest > $t/self 2>&1; state > $t/after 2>&1
  grep -q "$2" $t/self && cmp -s $t/before $t/after && ! grep -q "  BAD" $FAKE_LOG && echo "ok    selftest: $1" || { echo "BAD   selftest: $1: $(grep -v '^ok' $t/self; grep '  BAD' $FAKE_LOG; diff $t/before $t/after | head -5)"; return 1; }; }
words() { login > /dev/null; own_app > /dev/null; lim 60 ./spotfake selftest rename > $t/w 2>&1; grep -q "$1" $t/w && ! grep -q "  BAD" $FAKE_LOG && echo "ok    selftest rename $2" || { echo "BAD   selftest rename $2: $(cat $t/w)"; return 1; }; }
reading() { login > /dev/null; lim 60 ./spotfake selftest reading > $t/w 2>&1; for w in "1 of four albums, 0 of one, 0 without any; as one picture from Spotify: HTTP 200" " 0 failed"; do grep -q "$w" $t/w || { echo "BAD   selftest reading: $(cat $t/w)"; return 1; }; done; echo "ok    selftest reading"; }
rows() { ./spotfake playlist Mine | tail -n +2 | awk '{print $2}' | sed 's/spotify:track:0wcFtOGNXQnQFZ8QRh12U//;s/spotify:local.*/L/' | tr '\n' ' '; }
# edit NAME ROWS WORDS..: after `spot WORDS` the playlist "Mine" (songs 1 6 1 L 8 1 9) holds ROWS
edit() { local name=$1 want=$2; shift 2; login > /dev/null; [ -n "$APP" ] && own_app > /dev/null; local out=$(lim 60 ./spotfake "$@" 2>&1); [ "$(rows)" = "$want " ] && echo "ok    edit: $name" || { echo "BAD   edit: $name: $out: $(rows)"; return 1; }; }
x=$(sid 20) # shows as k
try A=1 -- selftest "as it should be" "63 ok, 0 failed"
try FAKE_NO_MARKS=1 -- selftest "rows without marks" "63 ok, 0 failed"
try FAKE_NO_QUERIES=1 -- selftest "no named query known any more" "57 ok, 0 failed"
try FAKE_OLD_QUERY=1 -- selftest "one named query not known any more" "59 ok, 0 failed"
for i in 3 9 20; do
  try FAKE_LOST_ANSWER=$i -- selftest "change $i done, its answer lost" "63 ok, 0 failed"
  try FAKE_LOST_BEFORE=$i -- selftest "change $i lost on the way" "63 ok, 0 failed"
done
for i in 4; do try FAKE_SLOW_DOWN=$i -- selftest "too many requests at change $i" "63 ok, 0 failed"; done
for i in 20; do try FAKE_WEB_SLOW=$i -- selftest "too many requests at Web API question $i" "63 ok, 0 failed"; done
try FAKE_LOST_LIKE=1 FAKE_UNPACKED=1 FAKE_RELATED=1 FAKE_NO_MIX=1 -- selftest "other forms of answers" "63 ok, 0 failed"
try FAKE_WEB_QUOTA=1 -- selftest "the app's quota used up" "wait 3600 s"
try A=1 -- words "10 ok, 0 failed" "as it should be"
try FAKE_NAMELESS_NEW=1 FAKE_OPEN_NEW=1 -- words "10 ok, 0 failed" "when a new one comes nameless and open"
only() { login > /dev/null; state > $t/before 2>&1; lim 60 ./spotfake selftest $1 > $t/w 2>&1; state > $t/after 2>&1; grep -q "$2" $t/w && cmp -s $t/before $t/after && ! grep -q "  BAD" $FAKE_LOG && echo "ok    selftest $1 $3" || { echo "BAD   selftest $1 $3: $(cat $t/w; grep '  BAD' $FAKE_LOG)"; return 1; }; }
try A=1 -- only library "0 failed"
try FAKE_NO_MARKS=1 -- only library "0 failed" "without marks"
try FAKE_NO_QUERIES=1 -- only library "move it in the library, and undo: " "without named queries"
try FAKE_FULL_PINS=1 -- only library "left out: Spotify allows 2 pins" "with all pins used"
try A=1 -- only folder " 0 failed"
try FAKE_NO_MARKS=1 -- only folder " 0 failed" "without marks"
for i in 4; do try FAKE_LOST_ANSWER=$i -- only folder " 0 failed" "change $i done, its answer lost"; done
try FAKE_OTHER_EDIT=4 -- only folder "ok      client  put the playlist into it" "while someone else edits"
try A=1 -- reading
try A=1 -- edit "remove one of three copies" "1 6 L 8 1 9" remove Mine 3
try A=1 -- edit "add in the middle" "1 k 6 1 L 8 1 9" add Mine $x --at 2
try A=1 -- edit "move, in the order given" "8 1 1 6 1 L 9" move Mine 5-6 --at 1
try FAKE_OTHER_EDIT=1 -- edit "remove while someone else edits" "5 1 6 L 8 1 9" remove Mine 3
try FAKE_OTHER_EDIT=1 -- edit "add while someone else edits" "5 1 6 k 1 L 8 1 9" add Mine $x --at 3
try FAKE_OTHER_EDIT=1 -- edit "move while someone else edits" "L 5 1 6 1 8 1 9" move Mine 4 --at 1
try FAKE_OTHER_EDIT=1 FAKE_NO_MARKS=1 -- edit "the same without marks" "5 1 1 6 L 8 1 9" move Mine 3 --at 1
try FAKE_OTHER_EDIT=1 FAKE_LOST_ANSWER=1 -- edit "someone else edits and the answer is lost" "5 1 6 k 1 L 8 1 9" add Mine $x --at 3
try FAKE_LISTS_DOWN=1 APP=1 -- edit "by the Web API when the first way is closed" "1 k 6 1 L 8 1 9" add Mine $x --at 2
try FAKE_LISTS_DOWN=1 APP=1 -- edit "what the Web API can not do exactly is left alone" "1 6 1 L 8 1 9" remove Mine 3
big() { login > /dev/null; ./spotfake add Big $x --at 5000 > /dev/null; ./spotfake remove Big 1-300 > /dev/null; says "a playlist of 10,000 songs" "9701 songs" ./spotfake playlist Big; }
try A=1 -- big
asks() { login > /dev/null; echo n | ./spotfake delete Mine > /dev/null; says "a deletion asks first" "(7 songs" ./spotfake playlists; }
try A=1 -- asks
other() { login > /dev/null; FAKE_OTHER_ACCOUNT=1; says "an app of another account" "another account" bash -c "$(declare -f own_app lim); own_app"; }
try FAKE_OTHER_ACCOUNT=1 -- other
devices() { login > /dev/null; lim 30 ./spotfake connect > $t/c 2>&1; for w in "playlist spotify" "^library" "U9 false" "VN true" "told volume 20" "A TV (tv" "told pause" "told seek 5000" "Zr5  2 7" "U8 0 4321" "A Mac (computer, 20%, active, me)"; do grep -q "$w" $t/c || { echo "BAD   devices: no \"$w\""; return 1; }; done
  grep "a command librespot" $FAKE_LOG && { echo "BAD   a command to a device"; return 1; }
  [ $(grep -c "player/command/from" $FAKE_LOG) = 10 ] && echo "ok    changes elsewhere, devices and their commands" || { echo "BAD   devices: $(grep -c command $FAKE_LOG) commands"; return 1; }; }
try FAKE_PUSH=1 -- devices

secrets() { login > /dev/null; ./spotfake get $(sid 1) -o $t/o.ogg -v > $t/v 2>&1; ./spotfake lyrics $(sid 1) -v >> $t/v 2>&1; own_app > /dev/null; ./spotfake selftest -v >> $t/v 2>&1
  grep -qE "oauth-|login5-|app-access|app-refresh|access_token|the-client-token|stored|AQ-code|verify=|hmac|0123456789abcdef" $t/v && { echo "BAD   a secret in the journal"; return 1; }; echo "ok    no secret in the journal"; }
try FAKE_CHALLENGE=1 -- secrets
export FAKE_PORT=1; lim 20 ./spotfake logout > /dev/null; says "signed out" "not signed in" ./spotfake status || bad=1
exit $bad
