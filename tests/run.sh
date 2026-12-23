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
check "serve: after a while, something changed, and a refresh says so" 'grep -aq "^1ok${tab}" "$t/wire" && grep -aq "^1${tab}[0-9]*${tab}[0-9]*ok" "$t/wire"'
check "serve: a word it does not know is refused" 'grep -aq "does not know .nonsense." "$t/wire"'
check "serve: the program is gone after quit" '! pgrep -f "^$toy" > /dev/null'

{
    msg open "/no/such/program$tab"
    msg open "12345$tab"
} | "$hp" serve > "$t/wire2" 2>/dev/null
check "serve: a program that cannot be run is said so" 'grep -aq "could not run /no/such/program" "$t/wire2"'
check "serve: a pid is refused for now, with what to do instead" 'grep -aq "heap:./prog" "$t/wire2"'

# ---- in a lopan window ----
if [ -n "${LOPAN_APP:-}" ] && [ -x "$LOPAN_APP" ]; then
    mkdir -p "$t/config/lopan" "$t/state"
    printf 'remote.heap env\nremote.heap.lopan %s\n' "$(realpath "$hp")" > "$t/config/lopan/settings"
    chunk=$(field n | awk -F"$tab" '$4 == "chunk" && $8 == "list_push"' | sed -n 100p | cut -f2)
    out=$(XDG_CONFIG_HOME="$t/config" XDG_STATE_HOME="$t/state" "$LOPAN_APP" "heap:$toy" --size 1200x800 \
        --script "goto $chunk; state" 2>/dev/null) || true
    check "lopan: the window goes to a chunk (same address every run: no ASLR)" \
        'echo "$out" | grep -qx "selected $chunk"'
    want=$(field b | awk -F"$tab" -v id="$chunk" '$2 == id { printf "%.2f %.2f %.2f %.2f", $3, $4, $5, $6 }')
    check "lopan: at the box heappopotamus gave it ($want)" 'echo "$out" | grep -qx "sel_box $want"'
fi

echo "$((checks - fails)) of $checks passed"
[ "$fails" = 0 ]
