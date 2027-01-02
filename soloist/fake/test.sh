#!/bin/bash
# Runs `Soloist` against a pretended one: every line must say ok. No sound, no Spotify, no real key. It uses the Keychain
# entry "Blood music test", and removes it. `NOTES=1 test.sh SCENE` runs one scene and prints its journal.
here=$(cd "$(dirname "$0")" && pwd); W=${W:-$(mktemp -d)}; bad=0
cd "$here/../.."; source env.sh; if [ -z "$FAKE" ]; then FAKE=$W/solofake; blood build soloist.fake.main -o "$FAKE" > "$W/build" 2>&1 || { cat "$W/build"; exit 1; }; fi
cd "$W" || exit 1; mkdir -p new old web pids
lim() { perl -e 'my $t=shift; my $p=fork; if(!$p){exec @ARGV or die} $SIG{ALRM}=sub{kill "KILL",$p; exit 124}; alarm $t; waitpid $p,0; exit($?>>8)' "$@"; }
now=$(date +%s)
clang -w -o new/soloist "$here/soloist.c" && clang -w -DBUILD=$((now - 80 * 86400)) -o old/soloist "$here/soloist.c" || exit 1
pack() { touch $1/CHANGELOG.md $1/THIRD_PARTY_LICENSES.txt; tar -czf web/$1.tar.gz -C $1 soloist CHANGELOG.md THIRD_PARTY_LICENSES.txt; }
pack new
# A download in small pieces, so that there is progress to see. SHORT: it breaks off.
cat > web.py <<'P'
import http.server,sys,time,os
class H(http.server.BaseHTTPRequestHandler):
    def log_message(*a): pass
    def do_GET(s):
        if not os.path.exists("web/on"): s.send_error(503); return
        b=open("web/on","rb").read(); s.send_response(200); s.send_header("Content-Length",str(len(b))); s.end_headers()
        for i in range(0,len(b),4000): s.wfile.write(b[i:i+4000]); s.wfile.flush(); time.sleep(0.03)
h=http.server.ThreadingHTTPServer(("127.0.0.1",0),H); print(h.server_port,flush=True); h.serve_forever()
P
lim 280 python3 web.py > port 2> /dev/null & web=$!
trap '{ pkill -P $web; wait $web; } 2>/dev/null; pkill -f "$W/" 2>/dev/null; security delete-generic-password -s "Blood music test" > /dev/null 2>&1; true' EXIT
for i in $(seq 100); do [ -s port ] && break; sleep 0.05; done; port=$(cat port)
# With REAL=soloist_release_osx_arm64.tar.gz, only Spotify's own one is unpacked, checked and given a made-up key; it is not started.
if [ -n "$REAL" ]; then mkdir -p real; cp "$REAL" real/real.tar.gz; lim 60 "$FAKE" real "$W/real" 0; exit; fi
# scene NAME MANNER have|paired|- : in a folder of its own, with the program there already, or paired too
scene() {
  [ -n "$ONLY" ] && [ "$ONLY" != "$1" ] && return
  local at=$W/$1; rm -rf "$at"; mkdir -p "$at"
  if [ "$3" != - ]; then mkdir -p "$at/s/program" "$at/s/data"; chmod 700 "$at/s/data"; cp ${4:-new}/soloist "$at/s/program/"; [ "$3" = paired ] && touch "$at/s/data/paired"; fi
  local out; out=$(SOLO=$2 lim 60 "$FAKE" "$1" "$at" "$port" 2>&1)
  case "$out" in *"${WANT:-good}"*) echo "ok    $1";; *) echo "BAD   $1: $out"; bad=1;; esac
  if pgrep -f "$at/s/program" > /dev/null; then echo "BAD   $1: it still runs"; bad=1; pkill -9 -f "$at/s/program"; fi
}
ONLY=$1; cp web/new.tar.gz web/on
scene key "" -
scene download "" -
scene play "" paired
scene slow slow paired
scene crash "" paired
scene broken broken paired
scene badkey badkey paired
scene passing passing paired
scene denied denied paired
scene expired expired paired
scene rest "" paired
scene renew "" paired old
# Lists from a row need the pretended Spotify too: librespot/fake/setup.sh builds it, SPOTIFY is its folder.
SPOTIFY=${SPOTIFY:-$here/../../out/fake}; fake=$SPOTIFY/patched/fake/target/debug/fake
row() { # row MANNER
  [ -n "$ONLY" ] && [ "$ONLY" != row ] && return
  local at=$W/row t; rm -rf "$at"; mkdir -p "$at/s/program" "$at/s/data"; cp new/soloist "$at/s/program/"; touch "$at/s/data/paired"
  export FAKE_OGG=$SPOTIFY/song.ogg FAKE_KEY=$(xxd -p "$SPOTIFY/patched/fake/n.bin" | tr -d '\n')
  FAKE_BRIDGE=$at/s/data/connect FAKE_LOG=$at/log lim 60 "$fake" serve > "$at/ports" 2> /dev/null & local serve=$!
  for i in $(seq 100); do [ -s "$at/ports" ] && break; sleep 0.05; done; read FAKE_PORT t < "$at/ports"; export FAKE_PORT
  lim 30 "$FAKE" row login "$FAKE_PORT" > "$at/out" 2>&1 & local login=$!
  for i in $(seq 50); do grep -q '^https' "$at/out" && break; sleep 0.1; done; t=$(grep '^https' "$at/out")
  curl -s -m 20 -L "http://127.0.0.1:$FAKE_PORT/${t#https://}" -o /dev/null; wait $login
  local out; out=$(SOLO=$1 lim 60 "$FAKE" row "$at" "$FAKE_PORT" 2>&1)
  grep "a command librespot" "$at/log" && bad=1
  case "$out" in *good*) echo "ok    a list from a row${1:+, $1}";; *) echo "BAD   row $1: $out"; tail -20 "$at/s/debug.log"; bad=1;; esac
  { pkill -P $serve; wait $serve; } 2>/dev/null; [ -n "$SHOW" ] && cat "$at/s/debug.log"; rm -f "$at/s/data/connect"
}
if [ -x "$fake" ]; then for m in "" norow nolist nothing; do row $m; done; else echo "      (lists from a row are left out: no $fake)"; fi
rm web/on; WANT="HTTP 503" scene offline "" -
mkdir -p evil; ln -sf /etc/hosts evil/soloist; touch evil/CHANGELOG.md evil/THIRD_PARTY_LICENSES.txt; tar -czf web/on -C evil soloist CHANGELOG.md THIRD_PARTY_LICENSES.txt; WANT=NotSpotifys scene unsigned "" -
echo "no archive" > web/on; WANT=NotSpotifys scene unsigned "" -
# Killed outright, we take it along; one that will not go is ended at the next start.
for m in "" deaf; do
  [ -n "$ONLY" ] && [ "$ONLY" != hold ] && continue
  at=$W/hold; rm -rf "$at"; mkdir -p "$at/s/program" "$at/s/data"; cp new/soloist "$at/s/program/"; touch "$at/s/data/paired"
  SOLO=$m "$FAKE" hold "$at" "$port" > pid 2>&1 & us=$!; for i in $(seq 200); do [ -s pid ] && break; sleep 0.05; done
  p=$(head -1 pid); kill -9 $us; wait $us 2>/dev/null; sleep 0.5
  if [ -z "$m" ]; then kill -0 $p 2>/dev/null && { echo "BAD   it outlives us"; bad=1; } || echo "ok    ends with us, however we end"
  else kill -0 $p 2>/dev/null || { echo "BAD   the deaf one was to stay"; bad=1; }
    SOLO= "$FAKE" hold "$at" "$port" > pid2 2>&1 & us=$!; for i in $(seq 200); do [ -s pid2 ] && break; sleep 0.05; done
    kill -0 $p 2>/dev/null && { echo "BAD   a leftover stays"; bad=1; } || { [ "$(head -1 pid2)" -gt 0 ] 2>/dev/null && echo "ok    ends a leftover first" || { echo "BAD   leftover: $(cat pid2)"; bad=1; }; }
    kill -9 $us; wait $us 2>/dev/null; sleep 0.3; fi
done
exit $bad
