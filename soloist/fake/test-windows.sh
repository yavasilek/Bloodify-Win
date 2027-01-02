#!/bin/bash
# `test.sh` for Windows, in Git Bash: runs `Soloist` against the pretended one, every line must say ok. No sound, no Spotify,
# no real key. `test-windows.sh SCENE` runs one scene with its journal. It needs Blood, clang and Python on the PATH.
# REAL=soloist_release_windows_x86_64.zip: only Spotify's own one is unpacked, checked and given a made-up key.
here=$(cd "$(dirname "$0")" && pwd); W=${W:-$(mktemp -d)}; cd "$here/../.."
if [ -z "$FAKE" ]; then FAKE=$W/solofake.exe; blood build soloist.fake.main -o "$(cygpath -m "$FAKE")" > "$W/build" 2>&1 || { cat "$W/build"; exit 1; }; fi
cd "$W" || exit 1; mkdir -p new old web homes; ONLY=$1
for v in new "old -DBUILD=$(($(date +%s) - 80 * 86400))"; do set -- $v; clang -w -D_CRT_SECURE_NO_WARNINGS $2 -o $1/soloist.exe "$(cygpath -m "$here/soloist.c")" -lws2_32 -lbcrypt || exit 1; done
touch new/CHANGELOG.md new/THIRD_PARTY_LICENSES.txt
tar=$(cygpath "$SYSTEMROOT")/System32/tar.exe; (cd new && "$tar" -a -cf ../web/new.zip soloist.exe CHANGELOG.md THIRD_PARTY_LICENSES.txt)
if [ -n "$REAL" ]; then mkdir -p real; cp "$REAL" real/real.tar.gz; LOCALAPPDATA=$(cygpath -w "$W/homes") timeout 60 "$FAKE" real "$(cygpath -m "$W/real")" 0; exit; fi
# A download in small pieces, so that there is progress to see.
cat > web.py <<'P'
import http.server,sys,time,os
class H(http.server.BaseHTTPRequestHandler):
    def log_message(*a): pass
    def do_GET(s):
        if not os.path.exists(sys.argv[1]): s.send_error(503); return
        b=open(sys.argv[1],"rb").read(); s.send_response(200); s.send_header("Content-Length",str(len(b))); s.end_headers()
        for i in range(0,len(b),4000): s.wfile.write(b[i:i+4000]); s.wfile.flush(); time.sleep(0.03)
h=http.server.ThreadingHTTPServer(("127.0.0.1",0),H); print(h.server_port,flush=True); h.serve_forever()
P
echo "no archive" > web/bad.zip; cp /c/Windows/System32/whoami.exe web/soloist.exe; (cd web && touch CHANGELOG.md THIRD_PARTY_LICENSES.txt && "$tar" -a -cf other.zip soloist.exe CHANGELOG.md THIRD_PARTY_LICENSES.txt)
webs=(); for x in new bad other none; do python -I web.py web/$x.zip > port.$x 2> /dev/null & webs+=($!); done
trap 'kill "${webs[@]}" 2>/dev/null' EXIT
for x in new bad other none; do for i in $(seq 100); do [ -s port.$x ] && break; sleep 0.05; done; done
left() { powershell -NoProfile -c "@(Get-Process soloist -ErrorAction SilentlyContinue | Where-Object { \$_.Path -like '$(cygpath -w "$1")\\*' }).Count"; }
# scene NAME MANNER have|paired|- [WEB [BUILD]] : in a folder and a home of its own, with the program there already, or paired too
scene() {
  [ -n "$ONLY" ] && [ "$ONLY" != "$1" ] && return
  local at=$W/$1${4:+-$4} port=$(tr -d '\r' < port.${4:-new}); rm -rf "$at"; mkdir -p "$at/home"
  if [ "$3" != - ]; then mkdir -p "$at/s/program" "$at/s/data"; cp ${5:-new}/soloist.exe "$at/s/program/"; [ "$3" = paired ] && touch "$at/s/data/paired"; fi
  local out; out=$(SOLO=$2 NOTES=${ONLY:+1} LOCALAPPDATA=$(cygpath -w "$at/home") timeout 90 "$FAKE" "$1" "$(cygpath -m "$at")" "$port" 2>&1)
  [ -n "$ONLY" ] && echo "$out"
  case "$out" in *"${WANT:-good}"*) echo "ok    $1${4:+ $4}";; *) echo "BAD   $1: $out";; esac
  [ "$(left "$at" | tr -d '\r')" = 0 ] || echo "BAD   $1: it still runs"
}
{
  scene key "" - & scene download "" - & scene play "" paired & scene slow slow paired & scene crash "" paired & scene broken broken paired & scene badkey badkey paired &
  scene passing passing paired & scene denied denied paired & scene expired expired paired & scene rest "" paired & scene renew "" paired new old &
  WANT="HTTP 503" scene offline "" - none & WANT=NotSpotifys scene unsigned "" - bad & WANT=NotSpotifys scene unsigned "" - other &
  # Killed outright, we take it along.
  if [ -z "$ONLY" ] || [ "$ONLY" = hold ]; then
    at=$W/hold; rm -rf "$at"; mkdir -p "$at/home" "$at/s/program" "$at/s/data"; cp new/soloist.exe "$at/s/program/"; touch "$at/s/data/paired"
    LOCALAPPDATA=$(cygpath -w "$at/home") "$FAKE" hold "$(cygpath -m "$at")" "$(tr -d '\r' < port.new)" > pid 2>&1 & us=$!
    for i in $(seq 200); do [ -s pid ] && break; sleep 0.05; done; had=$(left "$at" | tr -d '\r'); kill -9 $us; sleep 1
    [ "$had" = 1 ] && [ "$(left "$at" | tr -d '\r')" = 0 ] && echo "ok    ends with us, however we end" || echo "BAD   it outlives us ($had)"
  fi
  wait $(jobs -p | grep -vxF "$(printf '%s\n' "${webs[@]}")")
} 2>/dev/null | tee result
! grep -q BAD result
