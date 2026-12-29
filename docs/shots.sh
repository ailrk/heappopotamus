#!/bin/sh
# docs/shots.sh: the page's film and pictures, taken again (docs/img/live.mp4, live-poster.png,
# editor.png, objects.png, spread.png, c-chunk.png, shape.png, growing.png, py-objects.png, hs-types.png). From the repository's top, after `just build`:
#   LOPAN_APP=/path/to/lopan-app docs/shots.sh
# Needs ffmpeg and ImageMagick, python3, and for hs-types.png `just toy-hs` (a ghc). It takes about two
# minutes, most of it the layer `growing` waiting to see growth.
set -eu
app=${LOPAN_APP:?LOPAN_APP: where lopan-app is}
hp=dist/heappopotamus
t=$(mktemp -d)
trap 'rm -rf "$t"' EXIT
cc -std=c11 -D_GNU_SOURCE -O1 -g -fno-omit-frame-pointer -o "$t/toy-shape" toys/shape.c

shoot() { # PROGRAM, then lopan's arguments: a window of its own state and settings each time
    rm -rf "$t/state" "$t/config"
    XDG_STATE_HOME="$t/state" XDG_CONFIG_HOME="$t/config" timeout 200 "$app" "$@" > "$t/log" 2>&1 || { cat "$t/log"; exit 1; }
}
png() { magick "$1" ${3:+-resize "$3"} -strip -define png:compression-level=9 "$2"; }
settle="set stats open; refresh; sh sleep 1; refresh; fit; refresh; sh sleep 1; refresh"

# the film: a C program as it opens, by type, then into its types, where each object has a box of its own and what
# changes lights up. `look` asks twice; `wait 4` after it lets the line that says so go, and keeps the marks
cc -std=c11 -D_GNU_SOURCE -O1 -g -fno-omit-frame-pointer -o "$t/bank" toys/bank.c
look="refresh; sh sleep 1; refresh; wait 1"
i=0
film="set minimap off; $look; sh sleep 3; $look; fit; $look; dclick 200 270; wait 3; $look; key escape; wait 3; drag 900 640 640 640; wait 12"
frames() { # TIMES
    for _ in $(seq "$1"); do i=$((i + 1)); film="$film; sh sleep 0.5; refresh; wait 4; shot $t/$(printf 'f%02d' $i).png"; done
}
frames 6
film="$film; dclick 612 292; wait 3; key escape; $look; wait 12"
frames 9
shoot "$t/bank" --with "$hp" --size 1120x688 --script "$film"
ffmpeg -y -loglevel error -framerate 2 -i "$t/f%02d.png" -c:v libx264 -pix_fmt yuv420p -crf 26 -movflags +faststart docs/img/live.mp4
png "$t/f12.png" docs/img/live-poster.png

# a box for each object: the bank's customers and accounts, the accounts that a payment changed lit
shoot "$t/bank" --with "$hp" --size 1040x640 --script "set minimap off; $look; sh sleep 3; $look; fit; $look; dclick 190 250; wait 3; $look; key escape; wait 3; dclick 566 274; wait 3; $look; key escape; drag 700 600 320 505; $look; wheel 310 330 1; wait 2; $look; sh sleep 1; refresh; wait 4; sh sleep 1; refresh; wait 4; shot $t/o0.png; $look; sh sleep 1; refresh; wait 4; shot $t/objects.png"
png "$t/objects.png" docs/img/objects.png

# the layer `spread`, by call site: lists laid out on purpose (toys/spread.c)
cc -std=c11 -D_GNU_SOURCE -O1 -g -fno-omit-frame-pointer -o "$t/spread" toys/spread.c
shoot "$t/spread" --with "$hp" --grain site --size 1040x640 --script "set minimap off; $look; sh sleep 3; $look; fit; $look; wait 2; layer spread; $look; sh sleep 1; refresh; wheel 300 320 1; wait 2; $look; drag 30 560 130 575; wait 2; $look; wait 12; shot $t/spread.png"
png "$t/spread.png" docs/img/spread.png

# the editor beside the map: an account's bytes and fields, its last payment folded open (needs a lopan after 0.9.0)
shoot "$t/bank" --with "$hp" --grain site --size 1400x860 --script "$look; sh sleep 3; $look; fit; $look; goto site-account_new; $look; type o; wait 2; $look; key escape; type \\; click 1327 516; wait 2; $look; fit; wait 2; $look; click 834 582; $look; wait 12; shot $t/editor.png"
png "$t/editor.png" docs/img/editor.png

# a shape: a tree of 127, nothing selected
shoot "$t/toy-shape" --with "$hp" --grain site --size 1040x640 --script "$settle; pick site-up_first_new; type g; type 4; $settle; type \\; fit; refresh; key escape; refresh; sh sleep 1; refresh; fit; refresh; wait 12; shot $t/shape.png"
png "$t/shape.png" docs/img/shape.png 650x400

# the layer `growing`, after 45 seconds of the toy
script="$settle"
for i in 1 2 3 4 5 6 7 8 9; do script="$script; sh sleep 5; refresh"; done
shoot dist/toy --with "$hp" --grain site --size 1300x800 --script "$script; fit; refresh; layer growing; refresh; sh sleep 1; refresh; wait 12; shot $t/growing.png"
png "$t/growing.png" docs/img/growing.png 650x400

# chunks of the toy's list, near: one selected, its pointers' lines (the toy's addresses are the same each run)
chunk=0x55555555d280
bucket=$(python3 - "$hp" "$(realpath dist/toy)" "$chunk" <<'PY'
import os, subprocess, sys, tempfile, time
p = subprocess.Popen([sys.argv[1], "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL,
                     env=dict(os.environ, XDG_STATE_HOME=tempfile.mkdtemp()))
def ask(w, b=""):
    b = b.encode(); p.stdin.write(f"{w}\t{len(b)}\n".encode() + b); p.stdin.flush()
    h = p.stdout.readline().decode().rstrip("\n"); return p.stdout.read(int(h.split("\t")[1])).decode(errors="replace")
ask("hello", "3"); ask("open", sys.argv[2] + "\taddress"); time.sleep(1)
ask("refresh", "\n" + "\t".join(["0", "0", "30000", "30000", "0.05", "", "150"]))
at = int(sys.argv[3], 16)
for line in ask("index-delta", "0").split("\n"):
    f = line.split("\t")
    if f[0] == "n" and f[1].startswith("heap/") and "+" in f[1]:
        lo, span = f[1].split("/")[1].split("+")
        if int(lo, 16) <= at < int(lo, 16) + int(span, 16):
            print(f[1])
p.stdin.close(); p.wait(20)
PY
)
[ -n "$bucket" ] || { echo "shots: no bucket holds $chunk" >&2; exit 1; }
shoot dist/toy --with "$hp" --grain address --size 1400x860 --script "$settle; goto $bucket; refresh; sh sleep 1; refresh; goto $chunk; refresh; sh sleep 1; refresh; pick $chunk; refresh; sh sleep 1; refresh; wait 12; shot $t/c-chunk.png"
png "$t/c-chunk.png" docs/img/c-chunk.png
# where a chunk of a name is: `BUCKET CHUNK`, of the third of those named so (the first ones lie where they lay
# at the last start; later ones move with the length of the environment)
where() { # NAME PROGRAM [ARG...]
    rm -rf "$t/state" "$t/config"
    XDG_STATE_HOME="$t/state" XDG_CONFIG_HOME="$t/config" timeout 200 python3 - "$hp" "$@" << 'PY'
import re, subprocess, sys, time
hp, name, argv = sys.argv[1], sys.argv[2], sys.argv[3:]
# (the environment as the window's program will have it, down to `_`, which the shell sets to the command it
# starts, here as there `timeout`: Python's heap is laid out by what is in it, and by the program's name)
p = subprocess.Popen([hp, "serve"], stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
def ask(w, b=""):
    b = b.encode(); p.stdin.write(f"{w}\t{len(b)}\n".encode() + b); p.stdin.flush()
    h = p.stdout.readline().decode().rstrip("\n"); return p.stdout.read(int(h.split("\t")[1])).decode(errors="replace")
ask("hello", "3"); ask("open", "\t".join([argv[0], "address"] + argv[1:])); time.sleep(3)
for _ in range(3):
    ask("refresh", "\n" + "\t".join(["0", "0", "300000", "300000", "3", "", "150"])); time.sleep(0.3)
found = [f for f in (l.split("\t") for l in ask("index-delta", "0").split("\n")) if f[0] == "n" and f[3] == "chunk" and re.fullmatch(name, f[7])]
if found:
    print(found[min(2, len(found) - 1)][2], found[min(2, len(found) - 1)][1])
p.stdin.close(); p.wait(20)
PY
}
near() { # BUCKET CHUNK: the window's script that goes to a chunk and selects it
    echo "$settle; goto $1; refresh; sh sleep 1; refresh; goto $2; refresh; sh sleep 1; refresh; pick $2; refresh; sh sleep 1; refresh"
}

# Python's objects, each named by its type (each one a chunk of malloc's: PYTHONMALLOC=malloc). The python3 on
# the PATH has to be the program itself: nix's with packages is a wrapper, and what it starts isn't tapped
py=$(realpath "$(command -v python3)") # (as lopan names it: the file, not a link to it)
export PYTHONMALLOC=malloc PYTHONHASHSEED=0 # (and its heap the same at each start)
at=$(where 'Person' "$py" "$(realpath toys/toy.py)")
[ -n "$at" ] || { echo "shots: no Person among Python's objects" >&2; exit 1; }
shoot "$py" --with "$hp" --grain address --size 1040x640 --script "$(near $at); type \\; wait 12; shot $t/py.png" -- "$(realpath toys/toy.py)"
unset PYTHONMALLOC PYTHONHASHSEED
png "$t/py.png" docs/img/py-objects.png 650x400

# a Haskell program's map by type, as it opens
if [ -x dist/toy-hs-types ]; then
    shoot dist/toy-hs-types --with "$hp" --size 1040x640 --script "$look; sh sleep 3; $look; type \\; fit; $look; fit; $look; wait 12; shot $t/hs.png"
    png "$t/hs.png" docs/img/hs-types.png
else
    echo "shots: no dist/toy-hs-types (just toy-hs): docs/img/hs-types.png is left as it was" >&2
fi
ls -la docs/img/objects.png docs/img/spread.png docs/img/editor.png docs/img/hs-types.png docs/img/py-objects.png docs/img/live.mp4 docs/img/live-poster.png docs/img/shape.png docs/img/growing.png docs/img/c-chunk.png
