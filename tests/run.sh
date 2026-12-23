#!/bin/sh
# End to end: the toy's heap as heappopotamus sees it, and the protocol as
# lopan speaks it. `sh tests/run.sh dist` (just test). With LOPAN_APP set
# to a lopan-app (0.6.0 or later, with layout-given), the map is also
# opened in a lopan window, without a screen.
set -u
LC_ALL=C
export LC_ALL
dist=${1:-dist}
hp=$dist/heappopotamus
toy=$(realpath "$dist/toy")
t=$(mktemp -d)
trap 'rm -rf "$t"' EXIT
tab=$(printf '\t')
fails=0
checks=0

check() {
    checks=$((checks + 1))
    if eval "$2"; then
        echo "ok    $1"
    else
        echo "FAIL  $1"
        fails=$((fails + 1))
    fi
}

field() { # the records of type $1
    grep "^$1$tab" "$t/idx" || true
}

# ---- the index ----
"$hp" index --after 600 --texts "$toy" > "$t/all" 2> "$t/err"
sed '/^# text /,$d' "$t/all" > "$t/idx"
chunks=$(field n | awk -F"$tab" '$4 == "chunk"' | wc -l)
check "index: the toy's some 10^4 chunks are on the map (got $chunks)" '[ "$chunks" -gt 10000 ]'
check "index: it starts as lopan's format does" '[ "$(head -1 "$t/idx")" = "lopan${tab}1" ]'
check "index: one root" '[ "$(field n | awk -F"$tab" "\$3 == \"\"" | wc -l)" = 1 ]'
check "index: every node has a box (layout-given needs them all)" '[ "$(field n | wc -l)" = "$(field b | wc -l)" ]'
for site in list_push tree_insert table_put leak_some worker big_buffer; do
    check "index: chunks from $site" 'field n | awk -F"$tab" "\$4 == \"chunk\" && \$8 == \"$site\"" | grep -q .'
done
check "index: the main heap, a thread's arena, and a chunk mmapped on its own" \
    'field n | cut -f2 | grep -qx heap && field n | cut -f2 | grep -q "^arena-" && field n | cut -f2 | grep -qx mmapped'
edges=$(field e | wc -l)
check "index: pointers between chunks are edges (got $edges)" '[ "$edges" -gt 5000 ]'
check "index: and mentions, marked as guesses" '[ "$(field r | grep -c "${tab}g$")" -gt 5000 ]'
check "index: every edge and mention ends at a node" \
    '[ -z "$( { field e | cut -f3,4 | tr "$tab" "\n"; field r | cut -f3,7 | tr "$tab" "\n"; } | sort -u | comm -23 - "$(field n | cut -f2 | sort -u > "$t/ids"; echo "$t/ids")")" ]'
check "index: no free of a chunk never seen allocated" 'grep -q " 0 unknown frees" "$t/err"'

# boxes: each inside its parent, a text leaf as tall as its lines (lopan: h = 2 lines + 2)
bad=$(awk -F"$tab" '
    $1 == "n" { parent[$2] = $3; kind[$2] = $4; lines[$2] = $7 - $6 + 1 }
    $1 == "b" { x[$2] = $3; y[$2] = $4; w[$2] = $5; h[$2] = $6 }
    END {
        for (id in parent) {
            p = parent[id]
            if (p != "" && (x[id] < x[p] || y[id] < y[p] || x[id] + w[id] > x[p] + w[p] + 0.01 || y[id] + h[id] > y[p] + h[p] + 0.01)) bad++
            if (kind[id] == "chunk" && h[id] != 2 * lines[id] + 2) bad++
        }
        print bad + 0
    }' "$t/idx")
check "index: boxes nest, and leaves fit their text (bad: $bad)" '[ "$bad" = 0 ]'

# texts: a bucket's text has the lines its node says
bad=$(awk -F"$tab" -v idx="$t/idx" '
    BEGIN { while ((getline l < idx) > 0) { split(l, f, "\t"); if (f[1] == "n" && f[4] == "file") want[f[2]] = f[7] } }
    /^# text / { if (cur != "" && got != want[cur]) bad++; cur = substr($0, 8); got = 0; next }
    cur != "" { got++ }
    END { if (cur != "" && got != want[cur]) bad++; print bad + 0 }' "$t/all")
check "texts: each bucket's text is as long as its node says (bad: $bad)" '[ "$bad" = 0 ]'
check "texts: a list node points to its name" 'grep -A3 "^list_push  24 B" "$t/all" | grep -q -- "-> 0x"'
check "texts: what the program wrote is there" 'grep -q "lost buffer" "$t/all" && grep -q "node-1" "$t/all"'

# the site view
"$hp" index --after 400 --site "$toy" > "$t/site" 2>/dev/null
check "index --site: groups are call sites" 'grep -q "^n${tab}site-list_push${tab}" "$t/site" && grep -q "^n${tab}site-tree_insert${tab}" "$t/site"'

# a program that ends waits to be looked at: its leaks are still there
"$hp" index --after 2500 "$toy" 200 exit > "$t/ended" 2>/dev/null
check "hold: a program that ended is still on the map, its leaks with it" \
    'grep "^n$tab.$tab" "$t/ended" | grep -q ", ended" && grep -q "${tab}leak_some$" "$t/ended"'

# ---- the protocol ----
msg() { # word body
    n=$(printf '%s' "$2" | wc -c)
    printf '%s\t%d\n%s' "$1" $((n)) "$2"
}
{
    msg changed ""
    msg open "$toy$tab"
    msg index ""
    sleep 1.2
    msg changed ""
    msg refresh ""
    msg text "heap/does-not-exist"
    msg nonsense ""
    msg quit ""
} | "$hp" serve > "$t/wire" 2>/dev/null
check "serve: nothing before open" 'head -2 "$t/wire" | grep -q "no program open"'
check "serve: open says layout-given no-frontends" 'grep -aq "${tab}1${tab}0${tab}${tab}layout-given no-frontends" "$t/wire"'
check "serve: the root is the program asked for (lopan opens it again with it, at another grain)" 'grep -aqF "$toy${tab}toy (pid" "$t/wire"'
check "serve: the index comes" 'grep -aq "^lopan${tab}1$" "$t/wire"'
check "serve: after a while, something changed, and a refresh says so" 'grep -aq "^1ok${tab}" "$t/wire" && grep -aq "^1${tab}[0-9]*${tab}[0-9]*\(ok\)\?$" "$t/wire"'
check "serve: a word it does not know is refused" 'grep -aq "does not know .nonsense." "$t/wire"'
served=$(grep -ao "toy (pid [0-9]*" "$t/wire" | head -1 | sed "s/.*pid //")
sleep 0.2
check "serve: the program it started is gone after quit (pid $served)" '[ -n "$served" ] && ! kill -0 "$served" 2>/dev/null'

# index-delta: whole the first time, then what changed; applied to the first, it is the second whole
{
    msg open "$toy$tab"
    msg index-delta ""
    sleep 1.2
    msg changed ""
    msg refresh ""
    msg index-delta "1"
    msg index-delta "77"
    msg quit ""
} | "$hp" serve > "$t/dwire" 2>/dev/null
awk -v dir="$t" '/ok\t[0-9]+$/ { n++; next } { print > (dir "/d" n) }' "$t/dwire"
check "delta: the first is whole" '[ "$(head -1 "$t/d2")" = "full 1" ]'
check "delta: then what changed" '[ "$(head -1 "$t/d5")" = "delta 1 2" ]'
check "delta: a version never sent gets it whole" '[ "$(head -1 "$t/d6")" = "full 3" ]'
check "delta: smaller than the whole" '[ "$(wc -c < "$t/d5")" -lt "$(( $(wc -c < "$t/d6") / 4 ))" ]'
owner='function owner(l,  f) { split(l, f, "\t"); return (f[1] == "e" || f[1] == "r") ? f[3] : f[2] }'
awk "$owner"' FNR == 1 { next }
    FILENAME ~ /d5$/ { if ($0 ~ /^(node|drop|shown|hidden)\t/) { split($0, f, "\t"); named[f[2]] = 1 } else rec[++nr] = $0; next }
    /^lopan\t/ { next }
    { base[++nb] = $0 }
    END { for (i = 1; i <= nb; i++) if (!(owner(base[i]) in named)) print base[i]; for (i = 1; i <= nr; i++) print rec[i] }' \
    "$t/d5" "$t/d2" | sort > "$t/applied"
tail -n +2 "$t/d6" | grep -v "^lopan$tab" | sort > "$t/whole"
check "delta: the first with the delta applied is the whole index, line for line" 'cmp -s "$t/applied" "$t/whole"'

# the source describes itself: its grains, switched in place (the same program); news for the log
{
    msg open "$toy$tab"
    msg news ""
    msg index-delta ""
    msg grain "site"
    msg index-delta "1"
    msg news ""
    msg quit ""
} | "$hp" serve > "$t/gwire" 2>/dev/null
check "grains: open lists heappopotamus's own, and says it has news" 'grep -aq "says one-look${tab}address site" "$t/gwire"'
check "news: the window is told the program was started" 'grep -aq "^say${tab}${tab}started toy (pid" "$t/gwire"'
check "grain: switched in place, the next index is whole and by call site" \
    'grep -aq "^full 1$" "$t/gwire" && grep -aq "^n${tab}site-list_push${tab}" "$t/gwire"'
pids=$(grep -a "^n$tab.$tab$tab" "$t/gwire" | sed "s/.*(pid \([0-9]*\).*/\1/" | sort -u | wc -l)
check "grain: the same program before and after (one pid, got $pids)" '[ "$pids" = 1 ]'

# one-look: refresh brings the view and answers with the news after its first line
{
    msg open "$toy$tab"
    msg refresh "0${tab}0${tab}4000${tab}4000${tab}1${tab}${tab}150"
    msg quit ""
} | "$hp" serve > "$t/owire" 2>/dev/null
check "one-look: refresh with a view builds it, and its answer carries the news" \
    'grep -aq "^ok${tab}[0-9]*$" "$t/owire" && grep -aA1 "^1${tab}[0-9]*${tab}[0-9]*$" "$t/owire" | grep -aq "^say${tab}${tab}started toy (pid"'

{
    msg open "/no/such/program$tab"
    msg open "999999$tab"
} | "$hp" serve > "$t/wire2" 2>/dev/null
check "serve: a program that cannot be run is said so" 'grep -aq "could not run /no/such/program" "$t/wire2"'
check "serve: a pid that is no process is said so" 'grep -aq "there is no process 999999" "$t/wire2"'

# ---- the heap walk: what a running program already had, against what the tap saw ----
"$hp" walkcheck --after 800 "$toy" > "$t/walk" 2>/dev/null
check "walk: every chunk the tap saw, found in the heap ($(cat "$t/walk"))" 'grep -q " only-tap 0 " "$t/walk"'
check "walk: and few it did not (allocated before the tap was in)" '[ "$(sed "s/.*only-walk \([0-9]*\).*/\1/" "$t/walk")" -lt 20 ]'
check "walk: chunks malloc keeps aside (tcache) are not taken for live ones" '! grep -q " cached 0 " "$t/walk"'
check "walk: a big chunk with a mapping of its own" 'grep -q " mmapped 1 " "$t/walk"'

# ---- attaching to a running program (eBPF): needs `just caps` ----
"$toy" > /dev/null 2>&1 &
running=$!
sleep 0.5
if getcap "$hp" 2>/dev/null | grep -q cap_bpf; then
    "$hp" index --after 1500 --texts --pid "$running" > "$t/att" 2> "$t/atterr"
    sed '/^# text /,$d' "$t/att" > "$t/attidx"
    achunks=$(grep "^n$tab" "$t/attidx" | awk -F"$tab" '$4 == "chunk"' | wc -l)
    check "attach: a running program's chunks, found by walking its heap (got $achunks)" '[ "$achunks" -gt 10000 ]'
    check "attach: those from before are marked so" 'grep -q "^(before attach)  .*born before" "$t/att"'
    check "attach: those allocated since come with their call site, from the probes" 'grep -q "^table_put  .*born [0-9]" "$t/att"'
    check "attach: no event lost" 'grep -q " 0 events lost" "$t/atterr"'
    check "attach: the program goes on after (it is not ours to end)" 'kill -0 "$running"'
else
    "$hp" index --pid "$running" > /dev/null 2> "$t/atterr"
    check "attach: without the privileges, it says what to do" 'grep -q "just caps" "$t/atterr"'
    echo "skip  attaching for real: run \`just caps\` first"
fi
kill "$running" 2>/dev/null

# ---- in a lopan window ----
if [ -n "${LOPAN_APP:-}" ] && [ -x "$LOPAN_APP" ]; then
    mkdir -p "$t/config/lopan" "$t/state"
    printf 'remote.heap env\nremote.heap.lopan %s\n' "$(realpath "$hp")" > "$t/config/lopan/settings"
    chunk=$(field n | awk -F"$tab" '$4 == "chunk" && $8 == "list_push"' | sed -n 100p | cut -f2)
    bucket=$(field n | awk -F"$tab" -v id="$chunk" '$2 == id { print $3 }')
    win() {
        XDG_CONFIG_HOME="$t/config" XDG_STATE_HOME="$t/state" "$LOPAN_APP" "heap:$toy" --size 1200x800 --script "$1" 2>/dev/null || true
    }
    # the window shows the outline first: a bucket as one box, its chunks not yet nodes
    out=$(win "fit; goto $chunk; print")
    check "lopan: at first, the outline alone (a chunk is not a node yet)" '[ -z "$(echo "$out" | sed -n 1p)" ]'
    # gone to, the bucket is in sight and open: told so (view), heappopotamus shows its chunks
    out=$(win "goto $bucket; refresh; goto $chunk; state; sh sleep 1.2; refresh; goto $chunk; state")
    check "lopan: told what is in sight, the window gets that bucket's chunks (no ASLR: the same chunk every run)" \
        '[ "$(echo "$out" | grep -c "^selected $chunk$")" = 2 ]'
    want=$(field b | awk -F"$tab" -v id="$chunk" '$2 == id { printf "%.2f %.2f", $5, $6 }')
    boxes=$(echo "$out" | grep "^sel_box" | cut -d" " -f2- | tr "\n" "|")
    check "lopan: the chunk as big as it is ($want; got $boxes)" '[ "$(echo "$boxes" | cut -d"|" -f1 | cut -d" " -f3,4)" = "$want" ]'
    check "lopan: and after another refresh, by delta, where it was" '[ "$(echo "$boxes" | cut -d"|" -f1)" = "$(echo "$boxes" | cut -d"|" -f2)" ]'
    # the picker offers heappopotamus's grains; s (site) groups by call site, on the same connection
    out=$(win "type g; type s; refresh; goto site-list_push; print")
    check "lopan: the grain picker's site groups the chunks by call site" '[ "$(echo "$out" | tail -1)" = "site-list_push" ]'
    # zoomed in to read, the texts come with the delta (t records): the window asks for none
    printf 'remote.heap env HEAPPOPOTAMUS_TRACE=%s/trace\nremote.heap.lopan %s\n' "$t" "$(realpath "$hp")" > "$t/config/lopan/settings"
    out=$(win "goto $bucket; refresh; goto $chunk; zoom 2; refresh; print")
    asked=$(cut -f3 "$t/trace" | grep -cxE "text|file|paint|hunks")
    check "lopan: zoomed in to read, the window asks for no text: it came with the delta (asked $asked)" \
        '[ "$asked" = 0 ] && grep -q "${tab}index-delta${tab}" "$t/trace" && [ "$(echo "$out" | tail -1)" = "$chunk" ]'
    printf 'remote.heap env\nremote.heap.lopan %s\n' "$(realpath "$hp")" > "$t/config/lopan/settings"
    # a bucket opened by the view is shown, not changed: the follow log does not fill with its chunks
    out=$(win "type f; goto $bucket; refresh; state")
    feed=$(echo "$out" | sed -n "s/^feed \([0-9]*\)$/\1/p")
    check "lopan: chunks that only came into sight are no change to follow (log: $feed)" '[ "$feed" -lt 10 ]'
fi

echo "$((checks - fails)) of $checks passed"
[ "$fails" = 0 ]
