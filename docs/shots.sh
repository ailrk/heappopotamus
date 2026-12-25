#!/bin/sh
# docs/shots.sh: the page's film and pictures, taken again (docs/img/live.mp4, live-poster.png,
# c-chunk.png, shape.png, growing.png, py-objects.png, hs-block.png). From the repository's top, after `just build`:
#   LOPAN_APP=/path/to/lopan-app docs/shots.sh
# Needs ffmpeg and ImageMagick, python3, and for hs-block.png `just toy-hs` (a ghc). It takes about two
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

# the film: the map as it is met first, by call site; twelve looks half a second apart. The window is
# taken bigger than the page shows it: at 1120x688 the sites are closed boxes
script="$settle; fit; refresh; sh sleep 2; refresh"
for i in 01 02 03 04 05 06 07 08 09 10 11 12; do script="$script; sh sleep 0.5; refresh; shot $t/f$i.png"; done
shoot dist/toy --with "$hp" --size 1500x920 --script "$script"
ffmpeg -y -loglevel error -framerate 2 -i "$t/f%02d.png" -vf "scale=1120:688:flags=lanczos" -c:v libx264 \
    -pix_fmt yuv420p -crf 26 -movflags +faststart docs/img/live.mp4
png "$t/f08.png" docs/img/live-poster.png '1120x688!'

# a shape: a tree of 127, nothing selected
shoot "$t/toy-shape" --with "$hp" --size 1300x800 --script "$settle; pick site-up_first_new; type g; type 3; $settle; fit; refresh; key escape; refresh; sh sleep 1; refresh; sh sleep 1; refresh; shot $t/shape.png"
png "$t/shape.png" docs/img/shape.png 650x400

# the layer `growing`, after 45 seconds of the toy
script="$settle"
for i in 1 2 3 4 5 6 7 8 9; do script="$script; sh sleep 5; refresh"; done
shoot dist/toy --with "$hp" --size 1300x800 --script "$script; fit; refresh; layer growing; refresh; sh sleep 1; refresh; shot $t/growing.png"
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
shoot dist/toy --with "$hp" --grain address --size 1400x860 --script "$settle; goto $bucket; refresh; sh sleep 1; refresh; goto $chunk; refresh; sh sleep 1; refresh; pick $chunk; refresh; sh sleep 1; refresh; shot $t/c-chunk.png"
png "$t/c-chunk.png" docs/img/c-chunk.png
# where a chunk of a name is: `BUCKET CHUNK`, of the one in the middle of those named so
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
    print(found[len(found) // 2][2], found[len(found) // 2][1])
p.stdin.close(); p.wait(20)
PY
}
near() { # BUCKET CHUNK: the window's script that goes to a chunk and selects it
    echo "$settle; goto $1; refresh; sh sleep 1; refresh; goto $2; refresh; sh sleep 1; refresh; pick $2; refresh; sh sleep 1; refresh"
}

# Python's objects, each named by its type (each one a chunk of malloc's: PYTHONMALLOC=malloc)
py=$(realpath "$(command -v python3)") # (as lopan names it: the file, not a link to it)
export PYTHONMALLOC=malloc PYTHONHASHSEED=0 # (and its heap the same at each start)
at=$(where 'Person' "$py" "$(realpath toys/toy.py)")
[ -n "$at" ] || { echo "shots: no Person among Python's objects" >&2; exit 1; }
shoot "$py" --with "$hp" --grain address --size 1300x800 --script "$(near $at); shot $t/py.png" -- "$(realpath toys/toy.py)"
unset PYTHONMALLOC PYTHONHASHSEED
png "$t/py.png" docs/img/py-objects.png 650x400

# a block of GHC's heap, its closures by constructor (dist/toy-hs: `just toy-hs`, where there is a ghc)
if [ -x dist/toy-hs ]; then
    at=$(where 'gen 0: Main\.Node x[0-9]+' "$(realpath dist/toy-hs)")
    [ -n "$at" ] || { echo "shots: no block of Main.Node in GHC's heap" >&2; exit 1; }
    shoot dist/toy-hs --with "$hp" --grain address --size 1300x800 --script "$(near $at); shot $t/hs.png"
    png "$t/hs.png" docs/img/hs-block.png 650x400
else
    echo "shots: no dist/toy-hs (just toy-hs): docs/img/hs-block.png is left as it was" >&2
fi
ls -la docs/img/hs-block.png docs/img/py-objects.png docs/img/live.mp4 docs/img/live-poster.png docs/img/shape.png docs/img/growing.png docs/img/c-chunk.png
