#!/bin/sh
# End to end: the toy's heap as heappopotamus sees it, and the protocol as
# lopan speaks it. `sh tests/run.sh dist` (just test). With LOPAN_APP set
# to a lopan-app (0.6.0 or later, with layout-given), the map is also
# opened in a lopan window, without a screen.
ulimit -c 0 # no cores from the programs crashed and killed here: they hold the runner's environment
set -u
# a part of it: `ONLY="go node" sh tests/run.sh dist` runs the lines from each `section=` of these names to the next, with those
# before the first (tests/parts.py: which there are, and which a change touches)
if [ -n "${ONLY:-}" ]; then
    part=$(mktemp)
    case " $ONLY " in *" window "*) ONLY="$ONLY index" ;; esac # (looks at the index made there)
    case " $ONLY " in *" sites "*) ONLY="$ONLY allocators" ;; esac # (its helper)
    awk -v only=" $ONLY " 'BEGIN { on = 1 }
        /^section=/ { name = substr($0, 9); on = name == "start" || name == "end" || index(only, " " name " ") }
        on' "$0" > "$part"
    status=0
    for name in $ONLY; do
        grep -qx "section=$name" "$part" && continue
        echo "no part is called $name; there are: $(sed -n 's/^section=//p' "$0" | grep -vx -e start -e end | sort -u | tr '\n' ' ')" >&2
        status=2
    done
    [ "$status" != 0 ] || { echo "only a part of the suite: $ONLY" && ONLY='' sh "$part" "$@"; } || status=$?
    rm -f "$part"
    exit "$status"
fi
LC_ALL=C
export LC_ALL
dist=${1:-dist}
hp=$dist/heappopotamus
toy=$(realpath "$dist/toy")
t=$(mktemp -d)
trap 'rm -rf "$t"' EXIT
# what heappopotamus keeps between runs (the log of what each program printed) goes with the test, not
# among the user's own
mkdir -p "$t/state"
export XDG_STATE_HOME="$t/state"
tab=$(printf '\t')
nl='
'
# all of heappopotamus's own code, for the tests in C that are built with it
globals_srcs=$(sed -n 's/^base *:= "\(.*\)"$/\1/p; s/^archs *:= "\(.*\)"$/\1/p' justfile; ls src/heap_*.c | grep -v bpf.bpf)
fails=0
failed=""
checks=0
skipped=""
left_out="" # the same, in full

# whose_address NAME RUNTIME WORD=ROW PROGRAM...: runtimes/NAME.c says of any word of an object whose it is (tests/objects_at.py), and
# what is looked for in the memory is told by that (tests/found_type.py)
whose_address() {
    name=$1 runtime=$2 row=$3
    shift 3
    if ${CC:-cc} -std=c11 -fPIC -shared -fvisibility=hidden -Isrc -DRUNTIME_FILE="\"../runtimes/$name.c\"" -DRUNTIME_IS="$runtime" \
        tests/at_any_rt.c -o "$t/at-$name.so" 2> "$t/at.err"; then
        out=$(python3 tests/objects_at.py "$hp" "$name" "$t/at-$name.so" "" 0 "$@" 2>&1)
        check "$name: whose an address is, wherever in the object, and in which field ($out)" '[ -z "$out" ]'
    else
        check "$name: whose an address is: the test is built ($(grep -m1 error "$t/at.err"))" false
    fi
    out=$(python3 tests/found_type.py "$hp" "$row" "$@" 2>&1)
    check "$name: what is looked for in its memory is told by the object it is in ($out)" '[ -z "$out" ]'
}

# each pattern (an extended regular expression) is on some line of a file: what is missing, said
has_all() {
    file=$1
    shift
    for pattern in "$@"; do
        grep -Eq -- "$pattern" "$file" || printf 'no line says %s; ' "$pattern"
    done
}

# The runtimes' tests run against what this machine has installed. Which versions each decoder reads is
# said here, in one place; another version is skipped with why, not failed (it is not what is tested).
#   reads NAME VERSION MIN [MAX]: true if VERSION's first number is in MIN..MAX; else says the skip
reads() {
    major=$(printf '%s' "$2" | grep -o '[0-9][0-9]*' | head -1)
    if [ -n "$major" ] && [ "$major" -ge "$3" ] && [ "$major" -le "${4:-999999}" ]; then
        return 0
    fi
    skip "$1: version ${major:-unknown} here; ${4:+$3 to $4}${4:-$3 on} is read"
    return 1
}

# what is not checked here, and why: said where it is left out, and again in the last line, so a run
# that passes is not read as one that checked everything
skip() {
    took "$1"
    echo "skip  $1"
    skipped="$skipped${skipped:+, }${1%%:*}"
    left_out="$left_out${left_out:+; }$1"
}

# how long each took, from the one before it, building its program and running it with it: said at the end, by section and the
# longest, for whoever wants the suite shorter
section=start
since=$(date +%s)
took() {
    till=$(date +%s)
    printf '%s\t%s\t%s\n' $((till - since)) "$section" "$1" | tr '\n' ' ' >> "$t/times"
    echo >> "$t/times"
    since=$till
}

check() {
    checks=$((checks + 1))
    ok=0
    eval "$2" || ok=1
    took "$1"
    if [ "$ok" = 0 ]; then
        echo "ok    $1"
    else
        echo "FAIL  $1"
        # (on GitHub a note on the run as well: those can be read without the log)
        [ -z "${GITHUB_ACTIONS:-}" ] || echo "::error title=$(uname -m)::$(printf '%s' "$1" | tr '\n' ' ' | cut -c1-900)"
        fails=$((fails + 1))
        failed="$failed
  $1"
    fi
}

# unbuilt LOG NAME: a test of ours did not build. If the compiler says that it, or our source, is wrong, that is a failure: skipped,
# nobody would run it again. Else this machine lacks something for it (a header, a library, the sanitizers)
unbuilt() {
    why=$(grep -E '^(tests|src)/[^:]*:[0-9]+:[0-9]+: error:' "$1" | head -1)
    [ -z "$why" ] || { check "$2: its test does not build any more ($why)" false; return; }
    skip "$2: the test did not build ($(grep error "$1" | head -1))"
}

msg() { # word body: a question of lopan's protocol
    n=$(printf '%s' "$2" | wc -c)
    printf '%s\t%d\n%s' "$1" $((n)) "$2"
}

field() { # the records of type $1
    grep "^$1$tab" "$t/idx" || true
}

# of a heap too big to be held while it is counted by type the map says that it doesn't tell what leads to what: the runtime's
# plugin built once more, to hold 64 KB at the most; and as it is it says nothing of it
#   unlinked RUNTIME PROGRAM ARG...
unlinked() {
    runtime=$1
    shift
    mkdir -p "$t/held-$runtime/heappopotamus/runtimes"
    out="it does not build"
    if ${CC:-cc} -std=c11 -fPIC -shared -fvisibility=hidden -Isrc '-DHELD_MOST=(64u << 10)' "runtimes/$runtime.c" \
        -o "$t/held-$runtime/heappopotamus/runtimes/$runtime.so" 2> "$t/cut.err"; then
        out="$(XDG_CONFIG_HOME="$t/held-$runtime" "$hp" index --after 3000 --by-type "$@" 2>/dev/null | grep -o "What leads to what isn't told: this heap has more than 64 KB" | sort -u)"
        out="$out|$("$hp" index --after 3000 --by-type "$@" 2>/dev/null | grep -c "What leads to what isn't told")"
    fi
    check "$runtime: by type: of a heap too big to be held it is said that what leads to what isn't told ($out)" \
        '[ "$out" = "What leads to what isn'"'"'t told: this heap has more than 64 KB|0" ]'
}

# of a heap too big to be read whole the map says at its top how much is left out, and shows the rest: the runtime's plugin
# built once more, to read 2 MB at the most
#   left_out RUNTIME LANGUAGE REGION PROGRAM ARG...
left_out() {
    runtime=$1 language=$2 region=$3
    shift 3
    mkdir -p "$t/cut-$runtime/heappopotamus/runtimes"
    if ${CC:-cc} -std=c11 -fPIC -shared -fvisibility=hidden -Isrc '-DWALK_READ_MAX=(2u << 20)' "runtimes/$runtime.c" \
        -o "$t/cut-$runtime/heappopotamus/runtimes/$runtime.so" 2> "$t/cut.err"; then
        XDG_CONFIG_HOME="$t/cut-$runtime" "$hp" index --after $after "$@" > "$t/cut" 2>/dev/null
        out=$(awk -F"$tab" '$1 == "n" && $2 == "." { print $8 }' "$t/cut")
        check "$runtime: of a heap too big to be read whole the map says at its top how much is left out ($out)" \
            'echo "$out" | grep -q "; [0-9]* [KM]B of its $language heap are left out: it is too big to be read whole" && grep -qF "$region" "$t/cut"'
    else
        check "$runtime: its plugin is built with a small limit ($(grep -m1 error "$t/cut.err"))" false
    fi
}

# heappopotamus as it is without the languages' plugins: said to be so, and each type is told by its members
unplugged="$t/bare/heappopotamus"
mkdir -p "$t/bare" && cp -r "$hp" "$(dirname "$hp")/libheappopotamus.so" "$(dirname "$hp")/runtimes" "$t/bare/" && mv "$t/bare/runtimes/lang" "$t/bare/away"
bare_is() { # PROGRAM TYPE COUNT NUMBER: without them it ends well, has so many of a type of the program's own, and says what is missing; else why not
    "$unplugged" index --after 1000 --by-type "$1" > "$t/bare.map" 2> "$t/bare.err" || echo "it ended with $?;"
    awk -F"$tab" '$1 == "n" && $2 ~ /^type\// { print $8 }' "$t/bare.map" | grep -q "^$2  x$3  " || echo "no $3 $2;"
    grep -q "No plugin knows the library of a language it is written in (DW_AT_language 0x$4)" "$t/bare.map" ||
        echo "it isn't said, but: $(grep -o -m1 "No plugin knows[^)]*)" "$t/bare.map" || echo nothing);"
}

# ---- a program behind a wrapper ----
section=wrapper
# (one that the tap doesn't go along into, as fexecve starts it: what it gets from malloc, nobody sees given out)
if command -v python3 > /dev/null; then
    out=$(python3 tests/moves.py "$hp" "^\[heap\]" "$(command -v python3)" -c 'import os, sys
os.execve(os.open(sys.argv[1], os.O_RDONLY), sys.argv[1:], os.environ)' "$toy" 2>&1)
    check "behind a wrapper that isn't followed: nothing malloc gave out unseen can be changed, and that is said ($out)" '[ -z "$out" ]'
fi

# ---- memory of the program's own in a gap between a file's segments ----
section=gap
# (two ways to lay it out: with a page of the file for each segment; and so small that both are in its first page)
for layout in "-O1" "-Os -fno-asynchronous-unwind-tables -Wl,--build-id=none,-z,common-page-size=0x10000"; do
    # shellcheck disable=SC2086
    if command -v python3 > /dev/null && ${CC:-cc} -std=c11 -D_GNU_SOURCE $layout -g \
        -Wl,-z,max-page-size=0x10000,-z,noseparate-code,-z,norelro toys/gap.c -o "$t/toy-gap" 2> "$t/gap.log"; then
        out=$(python3 tests/moves.py "$hp" "^mapped by main" "$t/toy-gap" 2>&1)
        check "a gap between a file's segments ($layout): what lies in it isn't taken for the file's variables ($out)" '[ -z "$out" ]'
    else
        skip "a gap between a file's segments: it could not be built ($(head -1 "$t/gap.log"))"
    fi
done

# ---- a program whose file is gone ----
section=no-file
cp "$toy" "$t/gone"
(sleep 0.4; rm -f "$t/gone") &
"$hp" index --after 1500 "$t/gone" > "$t/goneix" 2> /dev/null
check "a program deleted while it runs keeps its functions' names" '[ ! -e "$t/gone" ] && grep -q table_put "$t/goneix"'
cp "$(dirname "$toy")/toy-typed" "$t/gone"
(sleep 0.4; rm -f "$t/gone") &
"$hp" index --after 1500 --fields fruit_new "$t/gone" > "$t/goneix" 2> /dev/null
check "... and its types" '[ ! -e "$t/gone" ] && grep -aq "Fruit.weight = 0.1" "$t/goneix"'

# ---- the source ----
section=source
out=$(sh tests/agnostic.sh 2>&1)
check "src/ names no language ($out)" '[ -z "$out" ]'
out=$(sh tests/arch.sh 2>&1)
check "source: what differs by the machine is asked of arch.h alone ($out)" '[ -z "$out" ]'
out=$(sh tests/layers.sh 2>&1)
check "source: each part asks of the others what it may, and no more ($out)" '[ -z "$out" ]'
# (many a test leaves its program out where that doesn't build, as a compiler or a header may be missing: so none may be broken itself.
# at_any_rt.c and callers_lib.c are given what they lack)
out=$(ls toys/*.c tests/*.c | grep -v 'at_any_rt\|callers_lib' | xargs -P 8 -I{} sh -c '"$0" -std=gnu11 -D_GNU_SOURCE -DMARK=0 -Isrc -I"$1" -w -fsyntax-only "$2" 2> /dev/null || echo "$2"' "${CC:-cc}" "$dist" {})
check "source: each program of the tests in C compiles ($out)" '[ -z "$out" ]'

if command -v python3 > /dev/null; then # (a runtime without one would never be asked for by a change to it)
    out=$(for f in runtimes/*.c; do python3 tests/parts.py | grep -qw "$(basename "$f" .c)" || echo "$f"; done)
    check "source: each runtime has a part of the suite with its name ($out)" '[ -z "$out" ]'
    out=$({ python3 tests/parts.py | tr ' ' '\n'; for n in 1 2 3; do python3 tests/parts.py share $n 3; done | tr ' ' '\n' | sort -u; } | sort | uniq -c | grep -v '^ *2 ')
    check "source: three shares of the suite are all of it ($out)" '[ -z "$out" ]'
fi

# the version, and the protocol it speaks: the number `hello` answers, not one of its own
said=$(printf 'hello\t1\n3' | "$hp" serve 2> /dev/null | tail -1 | cut -f1)
version=$("$hp" version)
check "version: with lopan's protocol, the one hello answers ($version; hello: $said)" \
    '[ "$version" = "heappopotamus $(sh tools/version.sh) (lopan protocol $said)" ]'
# what it calls itself: the number alone at its tag and in an archive, with the commit between releases
if command -v git > /dev/null; then
    vt=$t/version
    mkdir -p "$vt/tools" && cp tools/version.sh "$vt/tools/" && echo 1.2.3 > "$vt/VERSION"
    calls_itself() { env -u HEAPPOPOTAMUS_VERSION sh "$vt/tools/version.sh"; }
    by_git() { git -C "$vt" -c user.name=t -c user.email=t@t -c commit.gpgsign=false -c tag.gpgsign=false -c core.hooksPath=/dev/null "$@" > /dev/null 2>&1; }
    git init -q "$t" 2> /dev/null # (an archive unpacked in somebody's repository is still an archive)
    archive=$(calls_itself)
    rm -rf "$t/.git"
    by_git init && by_git add . && by_git commit -m one
    between=$(calls_itself)
    by_git tag v1.2.2 && other=$(calls_itself)
    by_git tag -a v1.2.3 -m v1.2.3 && tagged=$(calls_itself)
    one=$(git -C "$vt" rev-parse --short=7 HEAD)
    check "version: $archive from an archive, $between between releases, $tagged at its tag" \
        '[ "$archive $between $other $tagged" = "1.2.3 1.2.3+$one 1.2.3+$one 1.2.3" ]'
fi

# ---- the index ----
section=index
# (again, later, if the toy was not done making its heap yet: its worker is the last to)
for after in 600 3000 12000; do
    "$hp" index --after $after --texts "$toy" > "$t/all" 2> "$t/err"
    sed '/^# text /,$d' "$t/all" > "$t/idx"
    grep -q "${tab}worker$" "$t/idx" && grep -q "${tab}big_buffer$" "$t/idx" && break
done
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
# the rest of its memory: each mapping without chunks, named for what it is
mapname() { field n | awk -F"$tab" '$2 ~ /^map-/' | cut -f8; }
check "mappings: what it mapped itself, with where from, less what it gave back" \
    'mapname | grep -qx "mapped by make_pool  768 KB  rw-"'
# the stacks: each thread's a region of its own, before the others, its frames chunks named by their
# functions (a thread seen waiting in a system call; one that runs keeps its mapping, named)
check "stacks: a thread's stack is a region, first on the map, its frames by their functions" \
    'field n | awk -F"$tab" "\$3 == \".\"" | sed -n 2p | grep -q "${tab}Stack: " &&
     field n | grep -q "${tab}Stack: thread toy ([0-9]*)  [0-9]* [KM]\?B, [0-9]* chunks\?" && field n | grep -q "${tab}chunk${tab}.*${tab}worker$" &&
     (field n | grep -q "${tab}Stack: main thread  " || mapname | grep -q "^\[stack\]  the main thread.s stack  ")'
# a library's parts as one box, in whatever order its file has them (code first on arm64); its zeroed
# data a box of its own where it is a mapping of its own (x86_64; on arm64 it may sit in the last page)
check "mappings: a library, its parts as one" 'mapname | grep -q "^libc.so.6  [0-9]* [KM]B  r.. r.. r.."'
if [ "$(uname -m)" = x86_64 ]; then
    check "mappings: a library's zeroed data" 'mapname | grep -q "^lib.*s zeroed data (.bss)"'
fi
check "mappings: the end of the heap moved by the program itself" \
    'field n | grep "^n${tab}heap$tab" | grep -q "its end moved by make_pool too, 2 times"'
# ---- allocators: the specs, and runtimes known from the inside ----
section=allocators
"$hp" allocators > "$t/allocs" 2>&1
check "allocators: the built-in specs" \
    '(for a in jemalloc mimalloc python ghc go; do grep -q "^$a " "$t/allocs" || exit 1; done)'
mkdir -p "$t/xdg/heappopotamus/allocators"
cat > "$t/xdg/heappopotamus/allocators/mine.spec" <<'SPEC'
# a spec of the user's: the toy's table as an allocator of its own
allocator toytable
detect table_put
alloc table_put size=16 addr=ret
free table_drop addr=nonsense
SPEC
XDG_CONFIG_HOME="$t/xdg" "$hp" allocators "$toy" > "$t/mine" 2>&1
check "allocators: one of the user's is read, and found in the program its detect names" \
    'grep -q "^toytable  *1 probes" "$t/mine" && grep -q ": toytable; started with" "$t/mine"'
check "allocators: what is wrong in a spec is said, with where" 'grep -q "mine.spec:5: not understood: addr=nonsense" "$t/mine"'
# a helper of the user's: a program run with the pid, which names a region and adds a chunk
cat > "$t/help.sh" <<'HELP'
#!/bin/sh
sed -n -e 's/^\([0-9a-f]*\)-\([0-9a-f]*\) .*\[vvar\]$/region \1 \2 the clock s page, says the helper/p' \
    -e 's/^\([0-9a-f]*\)-.*\[vdso\]$/chunk \1 64 the vdso s start/p' "/proc/$1/maps"
HELP
chmod +x "$t/help.sh"
mkdir -p "$t/xdg2/heappopotamus/allocators"
printf 'allocator toyhelp\ndetect table_put\nhelper %s\n' "$t/help.sh" > "$t/xdg2/heappopotamus/allocators/help.spec"
XDG_CONFIG_HOME="$t/xdg2" "$hp" index --after 500 "$toy" > "$t/helped" 2>/dev/null
check "helper: what it says is on the map: a region's name, a chunk of its own with its name" \
    'grep -q "${tab}the clock s page, says the helper  " "$t/helped" && grep -q "${tab}chunk${tab}.*${tab}the vdso s start$" "$t/helped"'
# the runtimes, each a plugin, all found beside heappopotamus and loaded
"$hp" runtimes > "$t/rts" 2>&1
check "runtimes: each a plugin, found and loaded" \
    '(for r in ghc:Haskell python:Python go:Go ocaml:OCaml jvm:Java dotnet:.NET php:PHP beam:Erlang node:JavaScript stack:stacks; do grep -q "^${r%%:*}  *${r#*:}  */.*/${r%%:*}.so$" "$t/rts" || exit 1; done)'
check "languages: each a plugin, found and loaded" \
    '(for l in cpp:C++ go:Go rust:Rust; do grep -q "^${l%%:*}  *${l#*:}  */.*/lang/${l%%:*}.so$" "$t/rts" || exit 1; done) && ! grep -q "^problems" "$t/rts"'
check "languages: C++, which takes what nobody claims, is asked last" '[ "$(grep -o "lang/[a-z]*.so$" "$t/rts" | tail -1)" = lang/cpp.so ]'
# a runtime of the user's: a plugin built apart (src/heap_rt.h alone), in their runtimes directory,
# named by a spec of theirs, says what the toy's chunks are
mkdir -p "$t/xdg3/heappopotamus/allocators" "$t/xdg3/heappopotamus/runtimes"
printf 'allocator toyrt\ndetect table_put\ndescribe mine\n' > "$t/xdg3/heappopotamus/allocators/mine.spec"
cat > "$t/mine.c" <<'RT'
#include "heap_rt.h"
static void mine_describe(Proc *p, Chunk const *chunks, u8 *const *bytes, u32 const *got, u32 n, Arena *arena,
                          Described *out) {
    (void)p, (void)bytes, (void)got, (void)arena;
    for (u32 i = 0; i < n; i++)
        out[i].kind = chunks[i].size == 48 ? Str8Lit("lost, says mine") : Str8(0, 0);
}
static Runtime const Runtime_Mine = { .name = "mine", .language = "Mine", .describe = mine_describe, .also_malloc = 1 };
HEAP_RUNTIME_EXPORT(Runtime_Mine);
RT
${CC:-cc} -std=c11 -fPIC -shared -fvisibility=hidden -Isrc "$t/mine.c" -o "$t/xdg3/heappopotamus/runtimes/mine.so" 2>"$t/mine.err"
XDG_CONFIG_HOME="$t/xdg3" "$hp" runtimes > "$t/rts3" 2>&1
XDG_CONFIG_HOME="$t/xdg3" "$hp" index --after 500 "$toy" > "$t/mined" 2>/dev/null
check "runtimes: one of the user's is built apart, found in their directory, and says what chunks are" \
    'grep -q "^mine  *Mine  *$t/xdg3/heappopotamus/runtimes/mine.so$" "$t/rts3" && grep -q "${tab}lost, says mine$" "$t/mined"'
printf 'int x;\n' > "$t/bad.c" && ${CC:-cc} -shared -fPIC "$t/bad.c" -o "$t/xdg3/heappopotamus/runtimes/mine.so" 2>/dev/null
XDG_CONFIG_HOME="$t/xdg3" "$hp" runtimes > "$t/rts4" 2>&1
check "runtimes: a plugin that is not one is said, and why" 'grep -q "^runtime mine: .*mine.so exports no heappopotamus_runtime" "$t/rts4"'
# a plugin built for another interface (an older heappopotamus's) is not loaded, and said to need building again
sed 's/^HEAP_RUNTIME_EXPORT/#undef HEAP_RUNTIME_ABI\n#define HEAP_RUNTIME_ABI 1\nHEAP_RUNTIME_EXPORT/' "$t/mine.c" > "$t/old.c"
${CC:-cc} -std=c11 -fPIC -shared -fvisibility=hidden -Isrc "$t/old.c" -o "$t/xdg3/heappopotamus/runtimes/mine.so" 2>/dev/null
XDG_CONFIG_HOME="$t/xdg3" "$hp" runtimes > "$t/rts5" 2>&1
check "runtimes: a plugin built for another interface is not loaded, and why" \
    'grep -q "^runtime mine: .*was built for another heappopotamus (ABI 1, this one.s [0-9]*): build it again" "$t/rts5"'
# nor is one of this number whose structs are of other sizes (built from this heappopotamus's code of another day)
sed 's/^HEAP_RUNTIME_EXPORT/#undef HEAP_RUNTIME_SIZES\n#define HEAP_RUNTIME_SIZES (u32)sizeof(Runtime)\nHEAP_RUNTIME_EXPORT/' "$t/mine.c" > "$t/day.c"
${CC:-cc} -std=c11 -fPIC -shared -fvisibility=hidden -Isrc "$t/day.c" -o "$t/xdg3/heappopotamus/runtimes/mine.so" 2>/dev/null
XDG_CONFIG_HOME="$t/xdg3" "$hp" runtimes > "$t/rts6" 2>&1
check "runtimes: nor one built with structs of other sizes" \
    'grep -q "^runtime mine: .*was built for another heappopotamus" "$t/rts6"'
# call sites as people read them
names=$("$hp" name _ZN2os6mallocEm8MEMFLAGSRK15NativeCallStack)\|$("$hp" name _ZN6AnyObjnwEm)\|$("$hp" name new_keys_object.isra.0)\|$("$hp" name _RNvCsg899DppFvEh_7___rustc12___rust_alloc)\|$("$hp" name _ZN4node10cares_wrap9QueryWrapINS0_10AaaaTraitsEE10ParseErrorEi)\|$("$hp" name _ZN12v8_inspector12V8DebuggerIdC2Ev)
check "names: C++ and Rust demangled, the compiler's clones' suffixes dropped ($names)" \
    '[ "$names" = "os::malloc|AnyObj::operator new|new_keys_object|__rustc::__rust_alloc|node::cares_wrap::QueryWrap::ParseError|v8_inspector::V8DebuggerId::V8DebuggerId" ]'
section=python
if py=$(command -v python3); then
    # what its own allocator gives out lies in memory it maps, where nobody watches it (by which function, a Python
    # without all its symbols doesn't say: Ubuntu's)
    out=$(python3 tests/moves.py "$hp" "^mapped by " "$(readlink -f "$py")" toys/toy.py 2>&1)
    check "python: nothing its own allocator gave out unseen can be changed, and that is said ($out)" '[ -z "$out" ]'
    printf 'import time\nclass Person:\n    pass\npeople = [Person() for i in range(500)]\ntime.sleep(90)\n' > "$t/toy.py"
    for after in 1500 6000 20000; do
        PYTHONMALLOC=malloc "$hp" index --after $after "$py" "$t/toy.py" > "$t/py" 2>/dev/null
        [ "$(grep -c "${tab}Person$" "$t/py")" -ge 500 ] && break
    done
    check "python: objects are named by their type, the program's classes too" \
        '[ "$(awk -F"$tab" "\$1 == \"n\" && \$4 == \"chunk\" && \$8 == \"Person\"" "$t/py" | wc -l)" -ge 500 ] && grep -q "${tab}str$" "$t/py"'
    # what each field is, from the interpreter's own table of its objects' layouts (3.13 on)
    if "$py" -c 'import sys; sys.exit(sys.version_info < (3, 13))'; then
        PYTHONMALLOC=malloc "$hp" index --after $after --fields Person --fields float --fields tuple --fields dict --fields int \
            "$py" toys/toy.py > "$t/py-fields" 2>/dev/null
        out=$(has_all "$t/py-fields" 'Person\.name -> str "person-[0-9]+"' 'Person\.age -> int [0-9]+' 'float [0-9.]+' \
            'item [0-9]+ -> ' 'entry [0-9]+: key -> str' 'int: 1 digit, positive; its value [0-9]+')
        check "python: a page says what each field is: refcount, type, values, items, a class's attributes by name ($out)" '[ -z "$out" ]'
    fi
fi
section=ghc
if [ -x dist/toy-hs ]; then
    "$hp" index --after 1000 --texts dist/toy-hs > "$t/hs" 2>/dev/null
    check "ghc: its heap is walked, without probes: block groups, and the closures in them by constructor" \
        'grep -q "Data.Map.Internal.Bin x" "$t/hs" && grep -q "Main.Person" "$t/hs"'
    check "ghc: its heap in parts: the young (gen 0, the nursery), the old, large objects" \
        'grep -q "^n${tab}alloc-ghc-gen0${tab}.${tab}dir${tab}.*GHC gen 0, young (the nursery)  [0-9]* [KM]\?B, \(about [1-9]0% filled\|full\|hardly filled\), [0-9]* chunks\?" "$t/hs" &&
         grep -q "^n${tab}alloc-ghc-gen1${tab}.${tab}dir${tab}.*GHC gen 1, old  [0-9.]* [KM]\?B, \([a-z0-9% ]*, \)\?[0-9]* chunk" "$t/hs" && grep -q "^n${tab}alloc-ghc-large${tab}" "$t/hs"'
    # started by a script that puts it in its own place (exec), as nix's wrappers do: its heap is read all the same
    printf '#!/bin/sh\nexec %s "$@"\n' "$(realpath dist/toy-hs)" > "$t/hs-wrapper" && chmod +x "$t/hs-wrapper"
    "$hp" index --after 1000 "$t/hs-wrapper" > "$t/hs-wrapped" 2> /dev/null
    check "ghc: started by a wrapper that execs it, its heap is read as before" 'grep -q "^n${tab}alloc-ghc-gen0${tab}" "$t/hs-wrapped"'
    out=$(python3 tests/fields.py "$hp" dist/toy-hs 'info: Main.Node, 2 pointers' 'pointer [0-9] -> 0x[0-9a-f]+ Main.Leaf' \
        'evaluated to -> ' '-> 0x[0-9a-f]+ Int [0-9]+' 2>&1)
    check "ghc: a page says what each word is: info (constructor), pointers (to what), a boxed Int's value ($out)" '[ -z "$out" ]'
    # built with the info table map: each closure's type, the binding that made it, where in the source
    if command -v ghc > /dev/null && ghc -O -threaded -rtsopts -finfo-table-map -fdistinct-constructor-tables \
        -outputdir "$t/hs-ipe" -o "$t/toy-hs-ipe" toys/hs/Toy.hs > "$t/hs-ipe.log" 2>&1; then
        out=$(python3 tests/fields.py "$hp" "$t/toy-hs-ipe" 'info: Main.Node, 2 pointers 1 word, type Tree, made in insert at [a-z/]*Toy.hs:[0-9]+' 2>&1)
        check "ghc: with the info table map, each closure's type, the binding that made it, where ($out)" '[ -z "$out" ]'
    fi
    # one that collects all the time, with much more that is new than what stays: what stays is read between two collections
    unlinked ghc dist/toy-hs
    if command -v ghc > /dev/null && ghc -O -threaded -rtsopts -outputdir "$t/hs-threads" -o "$t/toy-hs-threads" toys/hs/Threads.hs > "$t/hs-threads.log" 2>&1; then
        # (a look may still fall into a collection; the map looks again each second: here, too, till it came twice)
        for nursery in 32 4; do # (4 MB is what a program has by itself: hundreds of collections a second)
            came=0 looks=0 out=
            while [ $came -lt 2 ] && [ $looks -lt 15 ] && [ -z "$out" ]; do
                looks=$((looks + 1))
                people=$("$hp" index --after 1500 --types "$t/toy-hs-threads" +RTS -N2 -A${nursery}m 2>/dev/null | awk -F"$tab" '$1 == "type" && $3 == "value" && $9 == "Person" { print $4 }')
                case $people in
                3000) came=$((came + 1)) ;;
                ?*) out="$people of 3000" ;;
                esac
            done
            check "ghc: by type, of a program with a nursery of $nursery MB and threads that come and go ($came of $looks looks $out)" '[ $came = 2 ]'
        done
    fi
    # and one that makes ByteStrings: thousands of collections a second, and most of what outlives one is passing. Each person's name
    # says their number, on every one shown
    if command -v ghc > /dev/null && ghc -O -threaded -rtsopts -outputdir "$t/hs-pinned" -o "$t/toy-hs-pinned" toys/hs/Pinned.hs > "$t/hs-pinned.log" 2>&1; then
        came=0 looks=0 shown=0 wrong=0
        while [ $came -lt 3 ] && [ $looks -lt 9 ]; do
            looks=$((looks + 1))
            "$hp" index --after 1000 --types --values Main.Person "$t/toy-hs-pinned" > "$t/pinned" 2>/dev/null
            grep -q "^type${tab}own${tab}value${tab}1000${tab}.*Main.Person" "$t/pinned" && came=$((came + 1))
            shown=$((shown + $(grep -cE '^value.Person "n([0-9]+)" \1' "$t/pinned")))
            wrong=$((wrong + $(grep '^value.Person ' "$t/pinned" | grep -cvE '^value.Person "n([0-9]+)" \1')))
        done
        check "ghc: by type, of a program that makes ByteStrings all the time, and each one's own values ($came of $looks looks, $shown right, $wrong wrong)" '[ $came = 3 ] && [ $shown -ge 20 ] && [ $wrong = 0 ]'
    fi
    # one that works out the fields of old objects while it collects many times a second
    if command -v ghc > /dev/null && command -v python3 > /dev/null &&
        ghc -O -threaded -rtsopts -outputdir "$t/hs-cells" -o "$t/toy-hs-cells" toys/hs/Cells.hs > "$t/hs-cells.log" 2>&1; then
        for nursery in 32 4; do
            out=$(python3 tests/cells.py "$hp" "$t/toy-hs-cells" 30 -A${nursery}m -N3 2>&1)
            code=$?
            check "ghc: no value is another object's, in a program that collects all the time, with a nursery of $nursery MB ($(echo "$out" | tr '\n' ' '))" '[ $code = 0 ]'
        done
    fi
    # near a type, each object has a box of its own, which stays with it though the collector moves it
    if command -v ghc > /dev/null && command -v python3 > /dev/null &&
        ghc -O -threaded -rtsopts -outputdir "$t/hs-orders" -o "$t/toy-hs-orders" toys/hs/Orders.hs > "$t/hs-orders.log" 2>&1; then
        out=$(python3 tests/boxes.py "$hp" Main.Order 12 "$t/toy-hs-orders" 2> "$t/boxes.seen")
        check "ghc: near a type a box for each object, which stays with it wherever it is moved ($(cat "$t/boxes.seen") $out)" '[ -z "$out" ]'
        if ${CC:-cc} -O1 -fPIC -shared tests/slow_reads.c -o "$t/slow_reads.so" -ldl 2> "$t/slow_reads.err"; then
            out=$(python3 tests/listed.py "$hp" "$t/slow_reads.so" "$t/toy-hs-orders" +RTS -I0.002 2> "$t/listed.seen")
            check "ghc: what lives isn't told as gone, however long the readings take ($(cat "$t/listed.seen") $out)" '[ -z "$out" ]'
        fi
    fi
    # the lines of one object that is chosen, all of them moved while one looks
    if command -v ghc > /dev/null && command -v python3 > /dev/null &&
        ghc -O -threaded -rtsopts -outputdir "$t/hs-chosen" -o "$t/toy-hs-chosen" toys/hs/Chosen.hs > "$t/hs-chosen.log" 2>&1; then
        for flags in "" -c; do
            out=$(python3 tests/chosen.py "$hp" --still "$t/toy-hs-chosen" +RTS $flags -RTS 2>&1)
            check "ghc${flags:+ ($flags)}: by type: a chosen object's lines, to what it leads to and from who holds it, wherever they are moved ($out)" '[ -z "$out" ]'
        done
    fi
    # its heap by type: so many of each, as many as there are known to be
    if [ -x dist/toy-hs-types-map ] && command -v python3 > /dev/null; then
        out=$(python3 tests/hs_types.py "$hp" dist/toy-hs-types dist/toy-hs-types-map 2>&1)
        check "ghc: by type: each constructor's number, what was put off and where, what holds what ($out)" '[ -z "$out" ]'
        out=$(python3 tests/moves.py "$hp" "^GHC (gen|large|pinned|nonmoving|compact)" "$PWD/dist/toy-hs-types" 2>&1)
        check "ghc: nothing in a heap that moves its objects can be changed, and that is said ($out)" '[ -z "$out" ]'
    fi
    if [ -x dist/toy-hs-records ] && command -v python3 > /dev/null; then
        out=$(python3 tests/records.py "$hp" dist/toy-hs-records 2>&1)
        check "ghc: a record's fields by their names, of every shape, as declared; none where it isn't certain ($out)" '[ -z "$out" ]'
    fi
else
    skip "ghc: build dist/toy-hs first (just toy-hs)"
fi
section=ocaml
if [ -x dist/toy-ml ]; then
    person='String "person-'
    "$hp" index --after 1500 --texts dist/toy-ml > "$t/ml" 2>/dev/null
    check "ocaml: the young (the minor heap, walked) and the major heap's pools, without probes" \
        'grep -q "^n${tab}alloc-ocaml-minor${tab}.${tab}dir${tab}.*OCaml minor heap (young)" "$t/ml"'
    check "ocaml: blocks by kind: records by tag, strings with their text, closures by their code" \
        'grep -q "tag 0, 3 fields x" "$t/ml" && grep -qF "$person" "$t/ml" && grep -q "Closure camlToy" "$t/ml"'
    # its debug info is that of the C code in its runtime, which says nothing of the program: it doesn't open by that
    {
        msg open "$(realpath dist/toy-ml)${tab}"
        sleep 1.2
        msg refresh ""
        msg index-delta "0"
        msg quit ""
    } | "$hp" serve > "$t/mlopen" 2>/dev/null
    check "ocaml: opens by call site or by address, not by the types of its runtime's C code" \
        'grep -aq "^n${tab}\(site-\|alloc-ocaml\)" "$t/mlopen" && ! grep -aq "^n${tab}typeless" "$t/mlopen"'
    # the young keep their pieces from one look to the next (on fixed windows): little changes
    {
        msg open "$(realpath dist/toy-ml)${tab}address"
        msg index-delta ""
        sleep 1.2
        msg refresh ""
        msg index-delta "1"
        msg quit ""
    } | "$hp" serve > "$t/mlwire" 2>/dev/null
    moved=$(awk '/^delta /{p=1} p && /^node\t/' "$t/mlwire" | wc -l)
    check "ocaml: from one look to the next, the young pieces stay as they were (nodes changed: $moved)" '[ "$moved" -le 8 ]'
    out=$(python3 tests/fields.py "$hp" dist/toy-ml 'header: String' 'String "[^"]+" \(' \
        'Float array, float [0-9]+ of [0-9]+: [0-9]' 'field [0-9]+ of a block of tag 0, [0-9]+ fields: int|field [0-9]+ of tag 0, [0-9]+ fields: int' 'pool: size class' 2>&1)
    check "ocaml: a page says what each word is: headers, fields by tag (ints, strings, floats), pools ($out)" '[ -z "$out" ]'
    out=$(python3 tests/moves.py "$hp" "^OCaml (minor|major) heap" "$PWD/dist/toy-ml" 2>&1)
    check "ocaml: nothing in a heap that moves its objects can be changed, and that is said ($out)" '[ -z "$out" ]'
    # its symbols stripped: the young are found by whose the pools are
    strip -o "$t/ml-bare" dist/toy-ml 2> /dev/null && "$hp" index --after 1500 "$t/ml-bare" > "$t/ml-bare-idx" 2> /dev/null
    check "ocaml: stripped, the young blocks are on the map all the same" 'grep -q "OCaml minor heap (young)" "$t/ml-bare-idx"'
    # all of the major heap: as many live blocks in its pools as OCaml's own collector counts
    if [ -x dist/toy-ml-old ]; then
        timeout 2 dist/toy-ml-old 2> "$t/ml-counted" > /dev/null
        "$hp" index --after 1500 --texts dist/toy-ml-old 2> /dev/null | sed 's/\\n/\n/g' > "$t/ml-old"
        # (a pool is told of more than once: by its address, at the end of the line before)
        live=$(awk '/^a pool of [0-9]*-word blocks: [0-9]* live/ && !told[at]++ { n += $6 } { at = $NF } END { print n + 0 }' "$t/ml-old")
        check "ocaml: the major heap whole: live blocks $live, OCaml counts $(cat "$t/ml-counted")" '[ "$live" = "$(cat "$t/ml-counted")" ]'
        check "ocaml: read whole, it is not said to be a part" 'grep -q "OCaml major heap (pools)" "$t/ml-old"'
        # without its symbols the sizes of 5.2 on are taken: whole by them, or (5.0, 5.1) said to be a part
        if command -v strip > /dev/null && strip -o "$t/ml-stripped" dist/toy-ml-old 2> /dev/null; then
            timeout 2 "$t/ml-stripped" 2> "$t/ml-counted" > /dev/null
            "$hp" index --after 1500 --texts "$t/ml-stripped" 2> /dev/null | sed 's/\\n/\n/g' > "$t/ml-part"
            live=$(awk '/^a pool of [0-9]*-word blocks: [0-9]* live/ && !told[at]++ { n += $6 } { at = $NF } END { print n + 0 }' "$t/ml-part")
            check "ocaml: stripped, it is whole or said to be a part ($live of $(cat "$t/ml-counted") blocks)" \
                '[ "$live" = "$(cat "$t/ml-counted")" ] || grep -q "OCaml major heap (part of it: [0-9]* pools could not be read" "$t/ml-part"'
            check "ocaml: stripped, its young blocks are on the map, or it says that they are not" \
                'grep -q "OCaml minor heap (young)\|; the young blocks could not be found" "$t/ml-part"'
        fi
    else
        skip "ocaml, the major heap whole: build dist/toy-ml-old first (just toy-ml)"
    fi
else
    skip "ocaml: build dist/toy-ml first (just toy-ml)"
fi
section=jvm
java=${JAVA_HOME:+$JAVA_HOME/bin/java}
[ -x "$java" ] || java=$(command -v java || true)
if [ -n "$java" ] && [ -x "$(dirname "$(readlink -f "$java")")/javac" ] && [ -x "$(dirname "$(readlink -f "$java")")/jcmd" ] &&
    reads jvm "$("$java" -version 2>&1 | head -1 | sed 's/^[^"]*"//')" 21; then
    jbin=$(dirname "$(readlink -f "$java")")
    mkdir -p "$t/java" && cp toys/java/Toy.java "$t/java/" && "$jbin/javac" -d "$t/java" "$t/java/Toy.java"
    {
        msg open "$jbin/java${tab}address${tab}-cp$tab$t/java${tab}Toy"
        msg index-delta ""
        sleep 3
        msg refresh ""
        msg index-delta "1"
        msg quit ""
    } | "$hp" serve > "$t/jwire" 2>/dev/null
    check "jvm: the Java heap named, by the JVM itself (its jcmd, from heappopotamus's helper)" \
        'grep -q "${tab}Java heap (.*heap)  " "$t/jwire"'
    check "jvm: the classes that take the most of it, in the stats panel" \
        'grep -q "^stat${tab}Java classes${tab}Person${tab}" "$t/jwire"'
    # what each field is, from the JVM's own description of itself (gHotSpotVMStructs): with references
    # 4 bytes and 8, and with compact object headers (JDK 24 on) and without, if it has them
    for flags in "" "-XX:-UseCompressedOops" "-XX:+UseCompactObjectHeaders" "-XX:-UseCompactObjectHeaders"; do
        [ -n "$flags" ] && ! "$jbin/java" $flags -version > /dev/null 2>&1 && continue
        out=$(python3 tests/fields.py "$hp" "$jbin/java $flags -cp $t/java Toy" 'Toy\$Person\.name -> String "person-[0-9]+"' \
            'Toy\$Person\.age = [0-9]+' 'HashMap\$Node\.key -> Integer [0-9]+' 'header: mark word: unlocked' 2>&1)
        check "jvm${flags:+ ($flags)}: a page of the Java heap says what each field is, by its class's names ($out)" '[ -z "$out" ]'
    done
    # its heap by type: so many of each class as there are known to be, with each collector that is read
    rel=$("$jbin/java" -version 2>&1 | head -1 | sed 's/^[^"]*"\([0-9]*\).*/\1/')
    "$jbin/javac" -d "$t/tills" toys/java/shop/org/tills/Till.java && "$jbin/jar" cf "$t/tills.jar" -C "$t/tills" . &&
        "$jbin/javac" -cp "$t/tills.jar" -d "$t/shop" $(ls toys/java/shop/com/example/shop/*.java | { [ "$rel" -ge 21 ] && cat || grep -v Waiting; })
    for flags in "" -XX:+UseSerialGC -XX:+UseParallelGC -XX:-UseCompressedOops; do
        out=$(python3 tests/java_types.py "$hp" "$jbin/java" "$t/shop" "$t/tills.jar" $flags 2>&1)
        check "jvm${flags:+ ($flags)}: by type: each class's number, whose it is, its fields, what holds what, a leak ($out)" '[ -z "$out" ]'
    done
    # the lines of one object that is chosen
    "$jbin/javac" -d "$t/chosen-java" tests/ChosenHub.java
    for flags in "" -XX:+UseSerialGC -XX:+UseParallelGC -XX:-UseCompressedOops; do
        out=$(python3 tests/chosen.py "$hp" "$jbin/java" $flags -cp "$t/chosen-java" ChosenHub 2>&1)
        check "jvm${flags:+ ($flags)}: by type: a chosen object's lines, to what it leads to and from who holds it, as they are now ($out)" '[ -z "$out" ]'
    done
    whose_address jvm Runtime_Jvm 'customer-299=byte\[\], 32 B, \+16 ' "$jbin/java" -Xmx256m -cp "$t/shop:$t/tills.jar" com.example.shop.Shop
    # one that allocates without a pause: found at a first look, and no row of two objects. (The runtime without the sanitizers:
    # with them it is too slow for the time between two collections)
    mkdir -p "$t/quick"
    if "$jbin/javac" -d "$t/churn-java" toys/java/churn/Churn.java 2> "$t/churn.log" &&
        ${CC:-cc} -std=c11 -O2 -fPIC -shared -fvisibility=hidden -Isrc runtimes/jvm.c -o "$t/quick/jvm.so" 2>> "$t/churn.log"; then
        for gc in Serial Parallel; do
            churn="$jbin/java -Xmx400m -XX:+Use${gc}GC -cp $t/churn-java churn.Churn"
            out=$(for look in 1 2 3 4 5 6; do
                HEAPPOPOTAMUS_RUNTIMES="$t/quick" "$hp" index --after 1200 --types $churn 2> /dev/null |
                    awk -F"$tab" '$1 == "type" && $9 == "Slotted" && $4 >= 20000 { print $4 }'
            done | grep -c .)
            check "jvm ($gc): by type, a program that allocates without a pause ($out of 6 looks)" '[ "$out" -ge 5 ]'
            out=$(HEAPPOPOTAMUS_RUNTIMES="$t/quick" python3 tests/moment.py "$hp" 10 $churn 2>&1)
            code=$?
            check "jvm ($gc): no row is of two objects, or of another type, in such a program ($(echo "$out" | tr '\n' ' '))" '[ $code = 0 ]'
        done
    else
        skip "jvm: a program that allocates without a pause ($(head -1 "$t/churn.log"))"
    fi
    if ${CC:-cc} -std=c11 -O1 -fPIC -shared tests/badreads.c -ldl -o "$t/badgrain.so" 2> "$t/badgrain.err"; then
        out=$(python3 tests/jvm_shift.py "$hp" "$t/badgrain.so" "$jbin/java" -XX:+UseG1GC -cp "$t/java" Toy 2>&1)
        check "jvm: a size of its regions that can't be is asked for again; if it stays so, the map says why its heap isn't read ($out)" '[ -z "$out" ]'
    fi
    # what leads to what: not told of a heap too big to be held, nor beyond so many pairs of types, and both are said
    unlinked jvm "$jbin/java" -cp "$t/java" Toy
    awk 'BEGIN { n = 260; print "import java.util.*; class Many { static Object[] all = new Object[" n "];"
        for (i = 0; i < n; i++) { printf "static class K%d {", i; for (j = 0; j < n; j++) printf " K%d f%d;", j, j; print " }" }
        print "public static void main(String[] a) throws Exception { for (int i = 0; i < " n "; i++) all[i] = Class.forName(\"Many$K\" + i).getDeclaredConstructor().newInstance();"
        print "for (Object o : all) for (var f : o.getClass().getDeclaredFields()) f.set(o, all[Integer.parseInt(f.getName().substring(1))]);"
        print "Thread.sleep(100000); } }" }' > "$t/Many.java"
    out=$("$jbin/javac" -d "$t/many" "$t/Many.java" 2>&1 && "$hp" index --after 9000 --by-type "$jbin/java" -cp "$t/many" Many 2>/dev/null | grep -c "is told only of the first 65,536 pairs of types that were met\.") || true
    check "jvm: by type: of more than 65,536 pairs of types it is said that not all are told (got: $out)" '[ "$out" = 1 ]'
    out=$(python3 tests/moves.py "$hp" "Java heap" "$jbin/java" -cp "$t/java" Toy 2>&1)
    check "jvm: nothing in a heap that moves its objects can be changed, and that is said ($out)" '[ -z "$out" ]'
else
    [ -n "$java" ] && [ -x "$(dirname "$(readlink -f "$java")")/javac" ] || skip "jvm: no JDK with javac and jcmd"
fi
section=cpp
if command -v c++ > /dev/null && c++ -g -O1 -fno-omit-frame-pointer -o "$t/toy-cpp" toys/toy.cpp 2> "$t/cpp.log"; then
    # C++ by its debug info: a class made with new (its type by where it was made), its base classes'
    # members (std::vector's), a char array's text. (Asked by name: the Bank is one chunk among five hundred)
    "$hp" index --after 1000 --fields main "$t/toy-cpp" > "$t/cpp" 2>/dev/null
    out=$(has_all "$t/cpp" 'Account\.owner = "owner-[0-9]+" \(char\[16\]\)' 'Account\.balance = [0-9.]+' \
        'Bank\.accounts\._M_impl\._M_start' 'Bank\.total = 500')
    check "c++: by its debug info, an object's class, its members, its bases' members ($out)" '[ -z "$out" ]'
    out=$("$hp" index --after 1000 --types "$t/toy-cpp" 2>/dev/null | awk -F"$tab" '$1 == "type" && $9 ~ /Runner|Relay/ { print $4, $5, $9 }')
    check "c++: a pointer to a base class leads to one object, not to so many of the base ($out)" '[ "$out" = "1 320 begins with Runner" ]'
    out=$("$hp" index --after 1000 --values Ticket "$t/toy-cpp" 2>/dev/null | awk -F"$tab" '$1 == "value" || $1 == "field" { printf "%s=%s ", $2, $3 }')
    list=$("$hp" index --after 1000 --types "$t/toy-cpp" 2>/dev/null | awk -F"$tab" '$1 == "type" && $9 ~ /Seat/ { printf "%s %s;", $4, $9 }')
    check "c++: a class of its own called Vec isn't taken for Rust's ($list)" '[ "$list" = "6 Seat;1 Vec<Seat>;" ] || [ "$list" = "1 Vec<Seat>;6 Seat;" ]'
    check "c++: of a std::variant that is said which is in it, and not the first of what it may be ($out)" '[ "$out" = "{77, \"a seat\"}=48 number=77 what=\"a seat\" " ]'
else
    skip "c++: no C++ compiler"
fi
if [ -x "$t/toy-cpp" ] && command -v python3 > /dev/null; then
    # the heap by type: its library's containers and values, and what is in each box
    c++ -g -O0 -std=c++17 -w -o "$t/shop-cpp" toys/shop.cpp 2>> "$t/cpp.log"
    c++ -g -O2 -std=c++17 -w -fno-omit-frame-pointer -o "$t/shop-cpp-O" toys/shop.cpp 2>> "$t/cpp.log"
    out=$(python3 tests/cpp_types.py "$hp" "$t/shop-cpp" "$t/shop-cpp-O" 2>&1)
    check "c++: by type: a class by its own word, a container's nodes by what is in them, how many are in a list, what a variant and an optional have ($out)" '[ -z "$out" ]'
    c++ -g -O1 -std=c++17 -w -o "$t/turnover" tests/turnover.cc -lpthread 2>> "$t/cpp.log"
    out=$(timeout 60 python3 tests/turnover.py "$hp" "$t/turnover" 2>&1)
    check "c++: by type: objects that are replaced all the time are whole ones, also with no pointer to them just then ($out)" '[ -z "$out" ]'
    c++ -g -O0 -std=c++17 -w -o "$t/values-cpp" toys/values.cpp 2>> "$t/cpp.log"
    out=$(python3 tests/cpp_values.py "$hp" "$t/values-cpp" 2>&1)
    check "c++: each kind of value of its library in one line ($out)" '[ -z "$out" ]'
    c++ -g -O0 -std=c++17 -w -o "$t/objects-cpp" toys/objects.cpp 2>> "$t/cpp.log"
    out=$(python3 tests/objects.py "$hp" "$t/objects-cpp" "$t/objects.truth" 2>&1)
    check "c++: a type's box opens on its objects, as the program itself says them, and nothing is to be changed there ($out)" '[ -z "$out" ]'
    out=$(for o in 0 2; do
        c++ -g -O$o -std=c++17 -w -o "$t/tight-cpp" toys/tight.cpp 2>&1 && python3 tests/tight_told.py "$hp" "$t/tight-cpp" 2>&1 || echo "(-O$o)"
    done)
    check "c++: how tight each type's objects lie, as the program itself says where they are ($out)" '[ -z "$(echo $out)" ]'
    out="it does not build"
    c++ -g -O0 -std=c++17 -o "$t/spaces-cpp" toys/spaces.cpp 2>> "$t/cpp.log" && c++ -g -O2 -std=c++17 -o "$t/spaces-cpp-O" toys/spaces.cpp 2>> "$t/cpp.log" &&
        out=$(python3 tests/spaces.py "$hp" "$t/spaces-cpp" "$t/spaces-cpp-O" 2>&1)
    check "c++: types of one name in several namespaces, each by its own fields ($out)" '[ -z "$out" ]'
    # the same with clang's own library, if it is here (LIBCXX: what the compiler wants to find it)
    c++ -g -O0 -std=c++14 -w -o "$t/plain-cpp" toys/hens.cpp -x c++ - 2>> "$t/cpp.log" << 'EOF'
#include <unistd.h>
extern "C" void hatch(int n);
int main() { hatch(40); sleep(30); }
EOF
    out=$(bare_is "$t/plain-cpp" Hen 40 21)
    check "c++: without its plugin a program is read all the same, and that is said ($out)" '[ -z "$out" ]'
    if clang++ -g -O0 -std=c++17 -w -stdlib=libc++ ${LIBCXX:-} -o "$t/values-clang" toys/values.cpp 2>> "$t/cpp.log"; then
        clang++ -g -O0 -std=c++17 -w -stdlib=libc++ ${LIBCXX:-} -o "$t/shop-clang" toys/shop.cpp 2>> "$t/cpp.log"
        clang++ -g -O0 -std=c++17 -w -stdlib=libc++ ${LIBCXX:-} -o "$t/objects-clang" toys/objects.cpp 2>> "$t/cpp.log"
        out=$(python3 tests/cpp_types.py "$hp" "$t/shop-clang" 2>&1; python3 tests/cpp_values.py "$hp" "$t/values-clang" 2>&1
            python3 tests/objects.py "$hp" "$t/objects-clang" "$t/objects.truth" 2>&1)
        check "c++: clang's library: the same types, numbers and values ($out)" '[ -z "$(echo $out)" ]'
    else
        skip "libc++: no clang++ with its own library"
    fi
else
    skip "c++: by type (no C++ compiler, or no python3)"
fi
section=go
if command -v go > /dev/null && (cd toys/go && GOFLAGS= go build -o "$t/toy-go" toy.go && go build -ldflags=-w -o "$t/toy-go-nodwarf" toy.go) 2> "$t/go.log"; then
    # Go's heap walked by its spans; what an object is by the type Go keeps with it (past 512 bytes, or a
    # span of its own), smaller ones by the program's debug info (compressed, as Go writes it)
    "$hp" index --after 1000 "$t/toy-go" > "$t/go" 2> "$t/goerr"
    check "go: the heap walked, every object a chunk, those Go keeps a type for named by it; why there is no tap" \
        'grep -q "is a Go program: .* walked" "$t/goerr" && grep -q "${tab}Go heap: small objects (512 B or less)  " "$t/go" &&
         [ "$(awk -F"$tab" "\$1 == \"n\" && \$4 == \"chunk\" && \$8 == \"main.Record\"" "$t/go" | wc -l)" -eq 50 ] &&
         grep -q "${tab}\[\]\*main.Person ([0-9]* places)$" "$t/go"'
    # without its symbols, bound to the C library (as docker is) and not: known as Go all the same, and nothing
    # says that its heap is read
    # (the loader is the toy's: with an older C library than the tap was built with, as in a nix shell on Ubuntu, the
    # program ends before its first line)
    loader=$(readelf -lW "$toy" 2> /dev/null | sed -n 's/.*program interpreter: \(.*\)\]$/\1/p')
    for kind in exe pie; do
        (cd toys/go && GOFLAGS= go build -buildmode=$kind -ldflags="-s -w${loader:+ -I $loader}" -o "$t/toy-go-$kind" toy.go) 2> /dev/null
        "$hp" allocators "$t/toy-go-$kind" > "$t/go-bare" 2>&1
        "$hp" index --after 500 --types "$t/toy-go-$kind" > "$t/go-bare-types" 2> "$t/go-bare-err"
        out=$(grep "is a Go program" "$t/go-bare-err" | grep -v "without them .* can't be read")
        check "go ($kind): known as Go without its symbols, too, and why its heap isn't read ($out)" \
            'grep -q "toy-go-$kind: go;" "$t/go-bare" && [ -z "$out" ] &&
             grep -q "^types: Go.s heap is not read without the program.s symbols" "$t/go-bare-types"'
    done
    "$hp" index --after 1000 --fields main.Record --fields 'pointers, no type said' "$t/toy-go" > "$t/go-fields" 2>/dev/null
    out=$(has_all "$t/go-fields" 'type header: main\.Record' 'main\.Record\.Label = "record-[0-9]+" \(string' \
        'main\.Record\.Next \(\*main\.Record\) -> pointer to' 'main\.Person\.Name = "person-[0-9]+"' \
        'main\.Person\.Friends \(\[\]\*main\.Person, len 1, cap 1\) -> pointer to' 'main\.Tree\.Key = [0-9]+')
    check "go: a page says what each field is, by Go's types and by its debug info ($out)" '[ -z "$out" ]'
    out=$(python3 tests/moves.py "$hp" "^Go heap" "$t/toy-go" 2>&1)
    check "go: nothing where another object may take the place unseen can be changed, and that is said ($out)" '[ -z "$out" ]'
    # a slice's backing array starts after Go's header: the pointer into it is followed for every element
    check "go: debug info types every object a slice points to, not its first (Persons: $(grep -c 'main\.Person\.Name = ' "$t/go-fields"))" \
        '[ "$(grep -c "main\.Person\.Name = " "$t/go-fields")" -ge 300 ]'
    "$hp" index --after 1000 --fields main.Record --fields '[]*main.Person' "$t/toy-go-nodwarf" > "$t/go-fields2" 2>/dev/null
    out=$(has_all "$t/go-fields2" 'main\.Record\.Label = "record-[0-9]+"' 'main\.Record\.Next \(\*main\.Record\) -> pointer to' \
        '\[[0-9]+\] \(\*main\.Person\) -> pointer to')
    check "go: without debug info, by Go's own types ($out)" '[ -z "$out" ]'
    if command -v python3 > /dev/null && (cd toys/go && GOFLAGS= go build -o "$t/slices-go" slices.go) 2> "$t/go.log"; then
        out=$(python3 tests/go_slices.py "$hp" "$t/slices-go" 2>&1)
        check "go: an array says what is in it, and how much of it its slice uses now ($out)" '[ -z "$out" ]'
    fi
    # by type: so many of each, single ones with their fields, what holds them; what `append` left behind said apart
    out=$(python3 tests/go_types.py "$hp" "$t/toy-go" "$t/toy-go-nodwarf" 2>&1)
    check "go: the heap by type ($out)" '[ -z "$out" ]'
    whose_address go Runtime_Go 'person-49=string, 9 B, \+0 ' "$t/toy-go"
    # one that collects hundreds of times a second: found at a first look, and each number right, whatever came or went
    # meanwhile. (With the runtime as it is given out: with the sanitizers it is ten times too slow for that)
    mkdir -p "$t/quick"
    if (cd toys/go && GOFLAGS= go build -o "$t/toy-go-churn" churn.go) 2> "$t/go.log" && command -v python3 > /dev/null &&
        ${CC:-cc} -std=c11 -O2 -fPIC -shared -fvisibility=hidden -Isrc runtimes/go.c -o "$t/quick/go.so" 2>> "$t/go.log"; then
        out=$(for look in 1 2 3 4 5 6; do
            HEAPPOPOTAMUS_RUNTIMES="$t/quick" "$hp" index --after 700 --types "$t/toy-go-churn" 2> /dev/null |
                awk -F"$tab" '$1 == "type" && $8 == "main" && $9 == "Slotted" { print $4 }'
        done | awk '$1 > 18000 && $1 <= 20000 { n++ } END { print n + 0 }')
        check "go: by type, a program that collects all the time ($out of 6 looks)" '[ "$out" -ge 5 ]'
        out=$(HEAPPOPOTAMUS_RUNTIMES="$t/quick" python3 tests/moment.py "$hp" 10 "$t/toy-go-churn" 2>&1)
        code=$?
        check "go: no row is of two objects, or of another type, in such a program ($(echo "$out" | tr '\n' ' '))" '[ $code = 0 ]'
    else
        skip "go: a program that collects all the time ($(head -1 "$t/go.log"))"
    fi
else
    skip "go: no Go toolchain (or the toy did not build)"
fi
section=php
php=${PHP:-php}
if command -v "$php" > /dev/null && reads php "$("$php" -r 'echo PHP_VERSION;' 2>/dev/null | sed 's/^8\.//')" 3; then
    # Zend's heap walked by its chunks and pages (no probes); objects by their class's names, strings,
    # arrays with their keys, from the engine's own values
    for after in 1500 6000 20000; do
        "$hp" index --after $after "$(command -v "$php")" toys/php/toy.php > "$t/php" 2>/dev/null
        [ "$(grep -c "${tab}Person$" "$t/php")" -ge 300 ] && break
    done
    check "php: Zend's heap walked, objects named by their class" \
        '[ "$(awk -F"$tab" "\$1 == \"n\" && \$4 == \"chunk\" && \$8 == \"Person\"" "$t/php" | wc -l)" -eq 300 ] &&
         grep -q "${tab}PHP (Zend) heap  [0-9]* [KM]\?B, [0-9]* chunks\?" "$t/php" && grep -q "${tab}packed array (300)$" "$t/php"'
    "$hp" index --after $after --fields Person --fields 'array data' --fields '"person-' "$(command -v "$php")" toys/php/toy.php > "$t/php-fields" 2>/dev/null
    out=$(has_all "$t/php-fields" 'Person\.name = string "person-[0-9]+"' 'Person\.age = int [0-9]+' \
        'Person\.best = object Person #[0-9]+' '\["host"\] => string "localhost"' '\["port"\] => reference: int 8080' \
        '\[[0-9]+\] => float [0-9.]+' 'text "person-[0-9]+"')
    check "php: a page says what each field is: properties by name, array entries by key ($out)" '[ -z "$out" ]'
    check "php: a heap that is read whole says nothing of a part left out" '! grep -q "left out" "$t/php"'
    left_out php PHP "PHP (Zend) heap  " "$(command -v "$php")" -r '$keep = array_map(fn($i) => [$i], range(1, 40000)); sleep(30);'
    out=$(python3 tests/moves.py "$hp" "^PHP .Zend. heap" "$(command -v "$php")" toys/php/toy.php 2>&1)
    check "php: nothing where another object may take the place unseen can be changed, and that is said ($out)" '[ -z "$out" ]'
else
    skip "php: no php (PHP=path/to/php)"
fi
section=beam
erl=${ERL:-erl}
if command -v "$erl" > /dev/null && reads erlang "$("$erl" -noshell -eval 'io:format("~s", [erlang:system_info(otp_release)]), halt().' 2>/dev/null)" 27 &&
    "$(dirname "$(command -v "$erl")")/erlc" -o "$t" toys/erlang/toy.erl 2> "$t/erl.log"; then
    # each process's heap from the process table, named by its pid and registered name; its terms read
    # as the runtime's own printer reads them
    "$hp" index --after 2500 --texts "$(command -v "$erl")" -noshell -pa "$t" -s toy main > "$t/erl" 2>/dev/null
    check "erlang: every process's heap, named by its pid and its registered name, its terms counted" \
        'grep -q "${tab}Erlang processes: heaps  [0-9]* [KM]\?B, \(about [1-9]0% filled\|full\|hardly filled\), [0-9]* chunks\?" "$t/erl" && grep -q "${tab}people_keeper <0\.[0-9]*\.0>$" "$t/erl" &&
         grep -q "${tab}init <0\.0\.0>$" "$t/erl" && grep -q "[0-9]* tuples\\\\n" "$t/erl"'
    "$hp" index --after 2500 --fields '<0.' "$(command -v "$erl")" -noshell -pa "$t" -s toy main > "$t/erl-fields" 2>/dev/null
    out=$(has_all "$t/erl-fields" 'list cell: head \{person,<<"person-[0-9]+">>,[0-9]+,#\{id => [0-9]+,tags => \[alpha,beta\]\}\}' \
        'element [0-9] of [0-9]+: \{value,[0-9.]+\}' 'list cell: head "word-[0-9]+"' 'header: \{' 'stack: ')
    check "erlang: a page says what each term is: tuples, lists, strings, binaries, maps, by atom ($out)" '[ -z "$out" ]'
    out=$(python3 tests/moves.py "$hp" "^Erlang processes" "$(command -v "$erl")" -noshell -pa "$t" -s toy main 2>&1)
    check "erlang: nothing in a heap that moves its objects can be changed, and that is said ($out)" '[ -z "$out" ]'
    # of a heap too big for it that is said, on the page and on the box: the plugin built once more, to read 2 KB at the most
    mkdir -p "$t/cut-beam/heappopotamus/runtimes"
    out="it does not build"
    if ${CC:-cc} -std=c11 -fPIC -shared -fvisibility=hidden -Isrc -DB_TERMS_MAX=2048 -DB_COUNT_MAX=1024 runtimes/beam.c \
        -o "$t/cut-beam/heappopotamus/runtimes/beam.so" 2> "$t/cut.err"; then
        XDG_CONFIG_HOME="$t/cut-beam" "$hp" index --after 2500 --texts --fields 'people_keeper' "$(command -v "$erl")" -noshell -pa "$t" -s toy main > "$t/cut" 2>/dev/null
        out=$(has_all "$t/cut" 'list cell: head \{person' 'terms: not told, only those in the first 2048 B of a heap are' 'its terms: not counted, as they are more than 1024 B')
    fi
    check "erlang: of a process too big for its terms to be read that is said ($out)" '[ -z "$out" ]'
    # by type: processes, their terms, tables, large binaries, against what Erlang says of itself (just asked)
    asked=$(dirname "$hp")/asked
    if [ -x "$asked" ] && "$(dirname "$(command -v "$erl")")/erlc" -o "$t" toys/erlang/shop.erl 2> "$t/erl.log"; then
        out=$(HEAPPOPOTAMUS_RUNTIMES="$(dirname "$hp")/runtimes" python3 tests/beam.py "$asked" "$(command -v "$erl")" "$t" 2>&1)
        check "erlang: by type, as many and as large as Erlang itself says, in every look ($out)" '[ -z "$out" ]'
    else
        skip "erlang by type: no $asked (just asked)"
    fi
else
    skip "erlang: no erl (ERL=path/to/erl)"
fi
section=node
node=${NODE:-node}
if command -v "$node" > /dev/null && reads node "$("$node" --version 2>/dev/null)" 22; then
    # V8's heap walked page by page; each object by its constructor's name, from V8's postmortem constants
    node_people() { awk -F"$tab" '$1 == "n" && $4 == "chunk" && $8 == "Person"' "$t/node" | wc -l; }
    node_right() {
        [ "$(node_people)" -ge 300 ] && grep -q "${tab}\"person-1\"$" "$t/node" &&
            grep -q "${tab}V8 heap: old space  [0-9]* [KM]\?B, [0-9]* chunks\?" "$t/node"
    }
    # (looked at again, later, while it is not all there yet: a cold start took over two seconds)
    for after in 2000 6000 20000; do
        "$hp" index --after $after "$(command -v "$node")" toys/node/toy.js > "$t/node" 2>/dev/null
        node_right && break
    done
    check "node: V8's heap walked, objects named by their constructor ($(node_people) of 300, person-1: $(grep -c "${tab}\"person-1\"$" "$t/node"), $(grep -o 'V8 heap: [^,]*, [0-9]* chunks*' "$t/node" | sort | tr '\n' ';') $after ms)" node_right
    check "node: a part of a longer string is told from its own letter on, not from its byte" \
        'grep -q "${tab}\"そのうちの一部だけを、もう一つの文字列\"$" "$t/node" && grep -q "${tab}\"テキストです。そのうちの一部だけを、もう一つの文字列が使って\"$" "$t/node"'
    check "node: no letter is cut in two, neither in a name nor in a text" \
        '"$hp" index --after $after --texts "$(command -v "$node")" toys/node/toy.js 2> /dev/null | iconv -f utf-8 -t utf-8 > /dev/null'
    "$hp" index --after $after --fields Person --fields Object --fields 'FixedArray (' --fields '"person-' "$(command -v "$node")" toys/node/toy.js > "$t/node-fields" 2>/dev/null
    out=$(has_all "$t/node-fields" 'Person\.name = "person-[0-9]+"' 'Person\.age = [0-9]+' 'Person\.friends = Array\(1\)' \
        'Object\.key = [0-9]+' 'Object\.left = (Object|null)' '\[[0-9]+\] = Person' 'text "person-[0-9]+"')
    check "node: a page says what each field is: properties by name, from the map's descriptors ($out)" '[ -z "$out" ]'
    "$hp" index --after $after "$(command -v "$node")" -e 'globalThis.keep = Array.from({ length: 3000 }, (_, a) => ({ a, t: new BigInt64Array(2).fill(-3n) })); setTimeout(() => {}, 9000)' > "$t/node-minus" 2>&1
    check "node: a number in the heap that would be a pointer to the end of all memory (-3n) is none" \
        'grep -q "V8 heap: old space" "$t/node-minus"'
    check "node: a heap that is read whole says nothing of a part left out" '! grep -q "left out" "$t/node"'
    left_out node JavaScript "V8 heap: " "$(command -v "$node")" toys/node/toy.js
    out=$(python3 tests/moves.py "$hp" "^V8 heap: " "$(command -v "$node")" toys/node/toy.js 2>&1)
    check "node: nothing in a heap that moves its objects can be changed, and that is said ($out)" '[ -z "$out" ]'
    AT_TYPES=15 whose_address node Runtime_Node 'customer-299=string, 32 B, \+16 ' "$(command -v "$node")" toys/node/shop/shop.js
    out=$(python3 tests/node_types.py "$hp" "$(command -v "$node")" 2>&1)
    check "node: by type: each class's number, as V8 counts it, whose it is, every kind of value, what holds what, a leak ($out)" '[ -z "$out" ]'
    out=$(python3 tests/node_threads.py "$hp" "$(command -v "$node")" 2>&1)
    check "node: by type: worker threads, there from the beginning and begun later: what is in each one's heap ($out)" '[ -z "$out" ]'
    out=$(python3 tests/node_torn.py "$hp" "$(command -v "$node")" 2>&1)
    check "node: by type: values written while they are read, a text that leads to itself, an item that leads nowhere ($out)" '[ -z "$out" ]'
    out=$(timeout 90 python3 tests/chosen_moves.py "$hp" "$(command -v "$node")" tests/chosen_moves.js 2>&1)
    check "node: by type: a chosen object's box stays its own, in whichever thousand, wherever the collector moves it ($out)" '[ -z "$out" ]'
    out=$(python3 tests/node_lacks.py "$hp" "$(command -v "$node")" 2>&1)
    check "node: by type: a V8 that doesn't say one of the constants that are needed isn't read, and that is said ($out)" '[ -z "$out" ]'
else
    skip "node: no node (NODE=path/to/node)"
fi
section=stack
if ${CC:-cc} -g -O0 -fno-omit-frame-pointer -pthread -o "$t/toy-stack" toys/stack.c 2> "$t/stack.log"; then
    # a stack frame by frame: each function's a chunk, its variables by name from the debug info, its saved
    # frame pointer and where it returns to; and the heap typed from a variable in a frame (the list has no
    # global, and all it is made through is one function)
    "$hp" index --after 1000 --fields innermost --fields middle --fields main --fields make "$t/toy-stack" > "$t/stack" 2>/dev/null
    check "stack: the main thread's frames, innermost to main, each a chunk named by its function" \
        'grep -q "${tab}Stack: main thread  [0-9]* [KM]\?B, [0-9]* chunks\?" "$t/stack" &&
         (for f in innermost middle main; do grep -q "^n${tab}0x[0-9a-f]*${tab}alloc-stack-thread[0-9]*/.*${tab}chunk${tab}.*${tab}$f$" "$t/stack" || exit 1; done) &&
         grep -q "${tab}top of the stack: in " "$t/stack" && grep -q "${tab}helper$" "$t/stack"'
    # (which variables are placed from the frame is the compiler's choice for the machine: all of them on
    # x86-64, and by GCC; on arm64 clang places some from the stack pointer: those are not read)
    placed=all
    [ "$(uname -m)" != x86_64 ] && ${CC:-cc} --version 2>/dev/null | grep -qi clang && placed=some
    vars="counted = 40"
    [ $placed = all ] && vars='name = "frame-local" \(char\[16\]\)|ratio = 7\.0$|total = 12345|answer = 42|counted = 40'
    out=$(IFS='|'; has_all "$t/stack" $vars 'its caller.s frame pointer, saved -> pointer to 0x[0-9a-f]+ .*Stack: main thread' \
        'returns to -> code: middle \(toy-stack\)')
    check "stack: a frame's page says its variables by name, its caller's frame pointer, where it returns to ($out)" '[ -z "$out" ]'
    if command -v python3 > /dev/null; then
        out=$(python3 tests/moves.py "$hp" "^Stack: " "$t/toy-stack" 2>&1)
        check "stack: nothing where another object may take the place unseen can be changed, and that is said ($out)" '[ -z "$out" ]'
    fi
    if [ $placed = all ]; then
        check "stack: the heap typed from a variable in a frame (items: $(grep -c 'Item\.label = "item"' "$t/stack") of 40)" \
            '[ "$(grep -c "Item\.label = \"item\"" "$t/stack")" -eq 40 ] && grep -q "Item\.number = 117$" "$t/stack"'
    else
        skip "stack: the heap typed from a frame's variable (clang on $(uname -m) places it from the stack pointer)"
    fi
else
    skip "stack: the toy did not build"
fi
if command -v python3 > /dev/null && ${CC:-cc} -g -O0 -pthread -o "$t/threads-after" toys/threads_after.c 2> "$t/stack.log"; then
    out=$(python3 tests/threads_after.py "$hp" "$t/threads-after" 2>&1)
    check "stack: threads that begin after others have ended are on the map, however many there were ($out)" '[ -z "$out" ]'
else
    skip "stack: threads that begin after others have ended (no python3, or toys/threads_after.c did not build)"
fi
# what of the stacks is not read, as there is too much, is said: at the map's top, behind a thread's name, and where the types aren't known
# (one of its frames has 400 KB: with Ubuntu's gcc 13.3 for arm64 its unwind tables are wrong, see src/arch_arm64.tap.h)
if ${CC:-cc} -g -O0 -fno-omit-frame-pointer -pthread -o "$t/stacks-cut" toys/stacks_cut.c 2> "$t/stack.log"; then
    stacks_cut() { "$hp" index --after 1500 "$@" 2>/dev/null; }
    out=$(for n in 100 300; do stacks_cut "$t/stacks-cut" threads $n | awk -F"$tab" '$1 == "n" && $2 == "." { print $8 }' | grep -o "; of .* threads.*" || echo none; done | tr '\n' '|')
    check "stack: threads beyond 256 are not shown, and that is said (of 100 and of 300: $out)" '[ "$out" = "none|; of 301 threads the stacks of 45 are left out: there are too many|" ]'
    out=$(for n in 100 400; do stacks_cut "$t/stacks-cut" deep $n | awk -F"$tab" '$1 == "n" && $2 ~ /^alloc-stack-thread[0-9]*$/ { sub("  .*", "", $8); print $8 }'; done | tr '\n' '|')
    check "stack: of a deep one only the innermost calls are shown, and that is said (100 and 400: $out)" \
        'echo "$out" | grep -qxE "Stack: main thread\|Stack: main thread, only its innermost calls\|"'
    out=$(stacks_cut --by-type "$t/stacks-cut" wide | grep -c "Of a deep stack, or of very many threads, only a part is read") || true
    out="$out $(stacks_cut --by-type "$t/stacks-cut" threads 3 | grep -c "only a part is read")" || true
    check "stack: by type it is said that what only the rest leads to may be among those not known, and only then ($out)" '[ "$out" = "1 0" ]'
else
    skip "stack: toys/stacks_cut.c did not build"
fi
section=dotnet
if command -v dotnet > /dev/null && reads dotnet "$(dotnet --list-runtimes 2>/dev/null | grep -o 'NETCore.App 8\.' | head -1 | grep -o 8 || dotnet --version 2>/dev/null)" 8 8 &&
    cp -r toys/dotnet "$t/dotnet" &&
    DOTNET_CLI_TELEMETRY_OPTOUT=1 DOTNET_NOLOGO=1 dotnet build -c Release -o "$t/dotnet/out" "$t/dotnet" > "$t/dotnet.log" 2>&1; then
    # what each field is: CoreCLR's own structures (MethodTables, their fields' descriptions), the names
    # from the assemblies' metadata
    out=$(python3 tests/fields.py "$hp" "$(command -v dotnet) $t/dotnet/out/Toy.dll" 'Person\.Name -> "person-[0-9]+"' \
        'Person\.Age = [0-9]+' 'Person\.Score = [0-9.]+' 'System\.String "' 'Entry\[\] \[[0-9]+\]\.key' 2>&1)
    check "dotnet: a page of the GC heap says what each field is, by its type's names ($out)" '[ -z "$out" ]'
    out=$(python3 tests/moves.py "$hp" "[.]NET GC heap" "$(command -v dotnet)" "$t/dotnet/out/Toy.dll" 2>&1)
    check "dotnet: nothing in a heap that moves its objects can be changed, and that is said ($out)" '[ -z "$out" ]'
    # its heap by type, where the numbers are known, and single objects with their fields
    objects_srcs=$(sed -n 's/^base *:= "\(.*\)"$/\1/p; s/^archs *:= "\(.*\)"$/\1/p' justfile; ls src/heap_*.c | grep -v bpf.bpf)
    if cp -r toys/dotnet-types "$t/dotnet-types" &&
        DOTNET_CLI_TELEMETRY_OPTOUT=1 DOTNET_NOLOGO=1 dotnet build -c Release -o "$t/dotnet-types/out" "$t/dotnet-types" > "$t/dotnet.log" 2>&1 &&
        mkdir -p "$t/objects-rt" &&
        ${CC:-cc} -std=c11 -g -O1 -fsanitize=address,undefined -Isrc -I"$dist" -DHEAP_VERSION='"test"' tests/objects.c $objects_srcs -rdynamic -ldl -lm \
            -lpthread -lz -lzstd $(pkg-config --cflags --libs libbpf) -o "$t/objects" 2> "$t/objects.log" &&
        ${CC:-cc} -std=c11 -g -O1 -fsanitize=address,undefined -Isrc -fPIC -shared runtimes/dotnet.c -o "$t/objects-rt/dotnet.so" 2>> "$t/objects.log"; then
        out=$(OBJECTS_RUNTIMES="$t/objects-rt" python3 tests/types_dotnet.py "$hp" "$t/objects" "$(command -v dotnet)" "$t/dotnet-types/out/Types.dll" "$t/dotnet-types.log" 2>&1)
        check "dotnet: its heap by type, each counted, and the fields of single objects ($out)" '[ -z "$out" ]'
        whose_address dotnet Runtime_Dotnet 'owner-299=string\.text, [0-9]+ B, \+12 ' "$(command -v dotnet)" "$t/dotnet-types/out/Types.dll"
    else
        skip "dotnet: by type (the toy or the test did not build)"
    fi
    # one that allocates without a pause, as Java's above
    mkdir -p "$t/quick"
    # the lines of one object that is chosen
    if command -v python3 > /dev/null && cp -r toys/dotnet-chosen "$t/dotnet-chosen" &&
        DOTNET_CLI_TELEMETRY_OPTOUT=1 DOTNET_NOLOGO=1 dotnet build -c Release -o "$t/dotnet-chosen/out" "$t/dotnet-chosen" > "$t/chosen.log" 2>&1; then
        out=$(python3 tests/chosen.py "$hp" "$(command -v dotnet)" "$t/dotnet-chosen/out/Chosen.dll" 2>&1)
        check "dotnet: by type: a chosen object's lines, to what it leads to and from who holds it, as they are now ($out)" '[ -z "$out" ]'
    else
        skip "dotnet: a chosen object's lines (the toy did not build)"
    fi
    if cp -r toys/dotnet-churn "$t/dotnet-churn" &&
        DOTNET_CLI_TELEMETRY_OPTOUT=1 DOTNET_NOLOGO=1 dotnet build -c Release -o "$t/dotnet-churn/out" "$t/dotnet-churn" > "$t/churn.log" 2>&1 &&
        ${CC:-cc} -std=c11 -O2 -fPIC -shared -fvisibility=hidden -Isrc runtimes/dotnet.c -o "$t/quick/dotnet.so" 2>> "$t/churn.log"; then
        out=$(for look in 1 2 3 4 5 6; do
            HEAPPOPOTAMUS_RUNTIMES="$t/quick" "$hp" index --after 1200 --types "$(command -v dotnet)" "$t/dotnet-churn/out/Churn.dll" 2> /dev/null |
                awk -F"$tab" '$1 == "type" && $9 == "Slotted" { n = $4 } $1 == "type" { types++ } END { if (n >= 20000) print "found"; else print "missed: " n + 0 " of it, " types + 0 " types" }'
        done)
        found=$(echo "$out" | grep -c '^found$')
        check "dotnet: by type, a program that allocates without a pause ($found of 6 looks; $(echo "$out" | grep '^missed' | tr '\n' ';'))" '[ "$found" -ge 5 ]'
        out=$(HEAPPOPOTAMUS_RUNTIMES="$t/quick" python3 tests/moment.py "$hp" 10 "$(command -v dotnet)" "$t/dotnet-churn/out/Churn.dll" 2>&1)
        code=$?
        check "dotnet: no row is of two objects, or of another type, in such a program ($(echo "$out" | tr '\n' ' '))" '[ $code = 0 ]'
    else
        skip "dotnet: a program that allocates without a pause (it did not build)"
    fi
else
    skip "dotnet: no .NET SDK (or the toy did not build)"
fi
section=rust
if command -v rustc > /dev/null; then
    printf 'fn main() { let v: Vec<String> = (0..100).map(|i| i.to_string()).collect(); println!("{}", v.len()); }\n' > "$t/toy.rs"
    rustc -o "$t/toy-rs" "$t/toy.rs" 2>/dev/null
    # on malloc, as by default, the tap sees it all; with an allocator of its own only probes do
    cat > "$t/own.rs" << 'EOF'
use std::alloc::{GlobalAlloc, Layout, System};
struct Own;
unsafe impl GlobalAlloc for Own {
    unsafe fn alloc(&self, l: Layout) -> *mut u8 { unsafe { System.alloc(l) } }
    unsafe fn dealloc(&self, p: *mut u8, l: Layout) { unsafe { System.dealloc(p, l) } }
}
#[global_allocator]
static A: Own = Own;
extern "C" { fn many(n: usize) -> usize; }
fn main() { println!("{} {}", vec![1, 2, 3].len(), unsafe { many(5) }); }
EOF
    # (also if a library beside it is on malloc: it doesn't speak for the program. By their symbols: in the debug info that rustup's
    # library brings along, the name is there in both)
    printf '#[no_mangle]\npub extern "C" fn many(n: usize) -> usize { let v: Vec<String> = (0..n).map(|i| i.to_string()).collect(); v.len() }\n' > "$t/beside.rs"
    rustc --crate-type cdylib -o "$t/libbeside.so" "$t/beside.rs" 2>/dev/null
    rustc -L "$t" -l dylib=beside -C link-arg=-Wl,--no-as-needed -C link-arg="-Wl,-rpath,$t" -o "$t/own-rs" "$t/own.rs" 2>/dev/null
    out="$("$hp" allocators "$t/toy-rs" | tail -1 | sed 's/.*: rust/rust/'), $("$hp" allocators "$t/own-rs" | tail -1 | sed 's/.*: rust/rust/')"
    check "rust: probes only for a program that chose its allocator ($out)" \
        'nm "$t/libbeside.so" | grep -q ___rdl_alloc && ! nm "$t/own-rs" | grep -q ___rdl_alloc && echo "$out" | grep -qE "^rust; started with the tap, rust; started with (probes|the tap .probes need)"'
    check "rust: a Rust program found to have Rust's allocator (its mangled names)" \
        '"$hp" allocators "$t/toy-rs" | grep -q ": rust"'
    # a Vec has its items as a pointer to letters, and what the allocator returns is one, too: neither says what is there
    printf 'use std::hint::black_box;\nfn main() { let v: Vec<Vec<u64>> = (0..100).map(|i| vec![i; 50]).collect(); let s = Box::new(String::from("a text"));\nloop { black_box((&v, &s)); std::thread::sleep(std::time::Duration::from_secs(1)); } }\n' > "$t/lists.rs"
    out=
    for o in 0 3; do
        rustc -g -C opt-level=$o -o "$t/lists-rs" "$t/lists.rs" 2>/dev/null
        "$hp" index --after 1000 --types "$t/lists-rs" 2>/dev/null > "$t/lists"
        grep -q "^types of" "$t/lists" || out="$out no answer at $o;"
        out="$out$(awk -F"$tab" '$1 == "type" && $9 == "u8[]" && $5 > 100 { print $5, "bytes of letters;" }' "$t/lists")"
    done
    check "rust: a list of numbers is no text ($out)" '[ -z "$out" ]'
    # so many of each as there are: not as a list has room for, nor as what it was before it was made into another
    for o in 0 3; do
        rustc -g --edition 2021 -C opt-level=$o -o "$t/shop-rs" toys/shop.rs 2>/dev/null
        out=$("$hp" index --after 1500 --types "$t/shop-rs" 2>/dev/null | awk -F"$tab" '$1 == "type" { sub(/^RcBox</, "RcInner<", $9); print $4 " " $9 }' > "$t/shop-rs.types" # (RcBox: as older ones call it)
            for want in '1 Kept' '470 Shape' '150 alloc::boxed::Box<dyn shop::Animal, alloc::alloc::Global>' '80 Arc<shop::Account, alloc::alloc::Global>' '60 Rc<shop::Dog, alloc::alloc::Global>' '90 (u32, alloc::string::String)' '500 Pair' '25 Job' '20 Ware' '465 Expr' '100 Dog' '50 Bird' '80 ArcInner<shop::Account>' '60 RcInner<shop::Dog>' \
                '42 LeafNode<u64, alloc::string::String>' '300 (alloc::string::String, shop::Person)' '50 (u32, shop::Tool)' '50 Label' '40 Turn' '40 Label2' '5000 Row'; do grep -qxF "$want" "$t/shop-rs.types" || echo "no $want;"; done
            grep "room for" "$t/shop-rs.types"
            "$hp" index --after 1500 --values Job "$t/shop-rs" 2>/dev/null | grep -m 1 "^field${tab}at$tab" | grep -v "at${tab}15$tab"
            "$hp" index --after 1500 --values '(alloc::string::String, shop::Person)' "$t/shop-rs" 2>/dev/null | grep -q "^held-by${tab}the variable .*SHOP" || echo "a map's item without its map;"
            "$hp" index --after 1500 --values Turn "$t/shop-rs" 2>/dev/null | awk -F"$tab" '$1 == "field" && $2 == "number" && $3 != 40 + n++ { bad = 1 } END { if (bad || n != 20) print "a queue round its end is not in its order;" }'
            again=$("$hp" index --after 1500 --values '(u32, shop::Tool)' "$t/shop-rs" 2>/dev/null | grep -c "^again${tab}1")
            [ "$again" = 20 ] || echo "of 20 of a map's items $again are there when asked for again;")
        check "rust: what is in lists, trees, enums and boxes, and how many (-O$o: $out)" '[ -z "$out" ]'
        # an element of a Vec is its place while the Vec has that memory
        rustc -g --edition 2021 -C opt-level=$o -o "$t/places-rs" toys/places.rs 2>/dev/null
        out=$(python3 tests/places.py "$hp" "$t/places-rs" 2>&1)
        check "rust: a Vec's elements keep their boxes while its block is there, and only then (-O$o: $out)" '[ -z "$out" ]'
        out="it does not build"
        rustc -g --edition 2021 -C opt-level=$o -o "$t/tight-rs" toys/tight.rs 2>/dev/null && out=$(python3 tests/tight_told.py "$hp" "$t/tight-rs" 2>&1)
        check "rust: how tight each type's objects lie, as the program itself says where they are (-O$o: $out)" '[ -z "$out" ]'
        # each kind of value in one line, as Rust writes it: the variant an enum is (its number may be below 0, or lie in the
        # field itself), texts, lists (a queue round its end), maps, what is only wrapped
        rustc -g --edition 2021 -C opt-level=$o -o "$t/values-rs" toys/values.rs 2>/dev/null
        "$hp" index --after 1500 --values All "$t/values-rs" 2>/dev/null | awk -F"$tab" '$1 == "field" { print $2 "=" $3 }' > "$t/values"
        out=$(while read -r want; do grep -qxF "$want" "$t/values" || echo "no $want;"; done << 'EOF'
color=Green
tiny=B(9)
neg=X(-3)
low=Low(4)
high=High(999)
quit=Quit
to=To {1, -2}
to.y=-2
both=Both({1, 2}, {3, 4})
one=One({5, 6})
say=Say("hello")
deep=Deep(Some(None))
letter='ß'
cell=3
refc.x=7
mutex=Some("in a mutex")
shared=[1, 2]
name="arc text"
rc={9, 10}
path="/tmp/file"
boxed="boxed text"
slice=[1, 2, 3, ...]
stat="static text"
parts=[7, 8]
empty=""
none=[]
nested=[[1, 2, 3, ...], [], [5]]
map={"one": 1}
nomap={}
set={42}
tree={0: 0, 1: 1, 2: 2, ...}
ring=[2, 3, 4]
some=Some({11, 12})
nobody=None
pair.1="two"
res=Ok(6)
bad=Err("went wrong")
nul=null
maybe_num=Some(13)
non=Some(14)
texts=["un", "deux"]
dynb={6}
dog=Dog {"rex", 30}
whale=Whale {90}
counted=Dog {"fido", 12}
zoo=[Whale {80}, Dog {"ada", 9}]
no_dog=None
a_dog=Some(Dog {"bo", 3})
EOF
        )
        check "rust: a value of each kind says itself as Rust writes it (-O$o: $out)" '[ -z "$out" ]'
        out=$("$hp" index --after 1500 --values All "$t/values-rs" 2>/dev/null | awk -F"$tab" '$1 == "field" && ($2 == "map" || $2 == "set") { print $2 "=" $5 }')
        check "rust: a map's field leads to its first item (-O$o: $out)" 'echo "$out" | grep -q "^map=(alloc::string::String, u32)" && echo "$out" | grep -q "^set=(u32, ())"'
        rustc -g --edition 2021 -C opt-level=$o --crate-name objects -o "$t/objects-rs" toys/objects.rs 2>/dev/null
        out=$(python3 tests/objects.py "$hp" "$t/objects-rs" "$t/objects.truth" 2>&1)
        check "rust: a type's box opens on its objects, as the program itself says them, and nothing is to be changed there (-O$o: $out)" '[ -z "$out" ]'
        # what is left in a list that got shorter, was used up in part or moved to another, says who has it now, and nobody else
        rustc -g --edition 2021 -C opt-level=$o -o "$t/left-rs" toys/left.rs 2>/dev/null
        out=$(python3 tests/rust_left.py "$hp" $([ $o = 0 ] && echo all || echo true) "$t/left-rs" 2>&1)
        check "rust: what is left in a list, and no more (-O$o: $out)" '[ -z "$out" ]'
        # one function for two types of the same size: whose the memory is, who called it says
        for units in 1 16; do
            rustc -g --edition 2021 -C opt-level=$o -C codegen-units=$units -o "$t/twins-rs" toys/twins.rs 2>/dev/null
            "$hp" index --after 1000 --types "$t/twins-rs" 2>/dev/null | awk -F"$tab" '$1 == "type" { sub(/^Rc(Box|Inner)</, "Rc<", $9); gsub(/[a-z_]+::/, "", $9); print $4 " " $9 }' > "$t/twins"
            out=$(for which in A B; do
                for want in "1 Block<Msg$which>" "1 Box$which" "1 Counter<Channel<Sync$which>>" "1 Counter<Channel<Msg$which>>" "1 Rc<Rc$which>" \
                    "1 ArcInner<Arc$which>" "5 Slot<Sync$which>" "1 room for Deque$which" "1 room for Grow$which" "1 room for Room$which"; do
                    grep -qxF "$want" "$t/twins" || echo "no $want;"
                done
            done)
            check "rust: of two types that share a function each has its own (-O$o, $units units: $out)" '[ -z "$out" ]'
        done
        # whose a type is goes by its crate, and that by where the crate lies: cargo keeps what it fetched in a place of its own. As
        # `cargo build` does it, too (incrementally: the units don't name the crate). Of a crate of types alone it may not be known
        mkdir -p "$t/registry/src/far-1.0.0" "$t/near"
        cp toys/whose_crate.rs "$t/registry/src/far-1.0.0/lib.rs" && cp toys/whose_crate.rs "$t/near/lib.rs"
        for cargo in "" "-C incremental=$t/incremental$o"; do
            crate() { # NAME FILE FLAGS...
                name=$1 file=$2 && shift 2
                rustc -g --edition 2021 -C opt-level=$o --crate-type rlib --crate-name "$name" "$@" -o "$t/lib$name.rlib" "$file" 2>/dev/null
            }
            crate far "$t/registry/src/far-1.0.0/lib.rs"
            crate near "$t/near/lib.rs" $cargo
            crate plain toys/whose_types.rs $cargo
            crate macros toys/whose_types.rs $cargo --cfg written --extern far="$t/libfar.rlib"
            rustc -g --edition 2021 -C opt-level=$o $cargo --extern far="$t/libfar.rlib" --extern near="$t/libnear.rlib" \
                --extern plain="$t/libplain.rlib" --extern macros="$t/libmacros.rlib" -o "$t/whose-rs" toys/whose.rs 2>/dev/null
            "$hp" index --after 1000 --types "$t/whose-rs" 2>/dev/null | awk -F"$tab" '$1 == "type" { print $2 " " $8 " " $9 }' > "$t/whose"
            out=$(for want in 'own whose Shop' 'own whose::stock Item' 'own near::inner inner::Thing' 'library far::inner inner::Thing' \
                'own?* plain Plain' 'own?* macros Plain' \
                'library alloc::string String' 'library core (u8, whose::Shop)' 'library alloc::boxed alloc::boxed::Box<dyn whose::Buy, alloc::alloc::Global>'; do
                grep -qx "$(printf '%s' "$want" | sed 's/[.[]/\\&/g')" "$t/whose" || echo "no $want;"; done)
            check "rust: whose a type is, by its crate, and the module that it is written in (-O$o${cargo:+, as cargo build does}: $out)" '[ -z "$out" ]'
        done
        out="it does not build"
        rustc -g --edition 2021 -C opt-level=$o -o "$t/spaces-rs" toys/spaces.rs 2>/dev/null && out=$(python3 tests/spaces.py "$hp" "$t/spaces-rs" 2>&1)
        check "rust: types of one name in several modules and functions, each by its own fields (-O$o: $out)" '[ -z "$out" ]'
    done
    # C++ in the same program: each library knows its own
    if command -v c++ > /dev/null; then
        for o in 0 2; do
            # where libstdc++ is, it is told: c++ knows, but a rustc with a linker of its own (lld) doesn't ask it
            c++ -shared -fPIC -w -o "$t/hens.so" toys/hens.cpp 2>> "$t/cpp.log"
            lib=$(ldd "$t/hens.so" 2>/dev/null | awk '$1 ~ /^libstdc/ && $3 ~ /^\// { sub(/\/[^\/]*$/, "", $3); print $3 }')
            out="it does not build"
            c++ -g -O$o -w -c toys/hens.cpp -o "$t/hens.o" 2>> "$t/cpp.log" && ar rcs "$t/libhens.a" "$t/hens.o" &&
                rustc -g --edition 2021 -C opt-level=$o -L "$t" -l static=hens -l dylib=stdc++ ${lib:+-C "link-arg=-Wl,-rpath,$lib"} \
                    -o "$t/hens-rs" toys/hens.rs 2>/dev/null && out=""
            if [ -z "$out" ]; then
                ran=0
                timeout 1 "$t/hens-rs" > /dev/null 2> "$t/hens.err" || ran=$?
                if [ "$ran" != 124 ]; then # (124: it was still running)
                    skip "rust: a program that calls C++ (-O$o: it does not run by itself, exit $ran: $(tail -1 "$t/hens.err"))"
                    continue
                fi
                "$hp" index --after 1000 --types "$t/hens-rs" 2> "$t/hens.err" | awk -F"$tab" '$1 == "type" { print $4 " " $9 }' > "$t/hens.types"
                out=$(for want in '40 Hen' '40 Hen in a list' '31 Egg'; do grep -qxF "$want" "$t/hens.types" || echo "no $want;"; done)
                [ -z "$out" ] || out="$out it said: $(cat "$t/hens.err")"
            fi
            check "rust: a program that calls C++ has the types of both (-O$o: $out)" '[ -z "$out" ]'
        done
    else
        skip "rust: a program that calls C++ (no C++ compiler)"
    fi
    out=$(rustc -g --edition 2021 -o "$t/tight-bare" toys/tight.rs 2>/dev/null && bare_is "$t/tight-bare" Purse 100 1c)
    check "rust: without its plugin a program is read all the same, and that is said ($out)" '[ -z "$out" ]'
else
    skip "rust: no rustc"
fi

section=index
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
section=protocol
msg() { # word body
    n=$(printf '%s' "$2" | wc -c)
    printf '%s\t%d\n%s' "$1" $((n)) "$2"
}
{
    msg refresh ""
    msg open "$toy${tab}address"
    msg index-delta ""
    sleep 1.2
    msg refresh ""
    msg files "heap/does-not-exist"
    msg changed ""
    msg quit ""
} | "$hp" serve > "$t/wire" 2>/dev/null
check "serve: nothing before open" 'head -2 "$t/wire" | grep -q "no program open"'
# a size no message has (too big for a number, bigger than any message, not a number): the talk ends as at
# `quit`, the program it started ended with it, and no room is asked for what will not come
bad=""
for size in 99999999999999999999 80000000000 12x; do
    {
        msg open "$toy${tab}address"
        printf 'refresh\t%s\n' "$size"
    } | "$hp" serve > "$t/big" 2> /dev/null
    rc=$?
    pid=$(sed -n 's/.*(pid \([0-9]*\)).*/\1/p' "$t/big" | head -1)
    sleep 0.2
    if [ "$rc" != 0 ] || [ -z "$pid" ] || kill -0 "$pid" 2> /dev/null; then bad="$bad $size(exit $rc)"; fi
done
check "serve: a message of an absurd size ends the talk and the program, without a crash ($bad)" '[ -z "$bad" ]'
check "serve: open answers the root, name, flags and grains, layout-given" 'grep -aq "(pid [0-9]*)${tab}layout-given boxes-relative in-sight find lit is where can-halt${tab}type site address shape" "$t/wire"'
if command -v python3 > /dev/null; then
    out=$(timeout 100 python3 tests/folders.py "$hp" "${CC:-cc}" 2>&1)
    check "serve: open says which folders the program belongs to: its code's, its file's, what it runs ($out)" '[ -z "$out" ]'
else
    skip "the folders a program belongs to (no python3)"
fi
if command -v python3 > /dev/null && [ -x dist/props ]; then
    out=$(timeout 100 python3 tests/could_open.py "$hp" dist/props "${CC:-cc}" 2>&1)
    check "serve: places: the user's programs that could be attached to, no command line in it, and only the one that was meant ($out)" '[ -z "$out" ]'
else
    skip "what could be opened (no python3, or no dist/props)"
fi
check "serve: the root is the program asked for (lopan opens it again with it, at another grain)" 'grep -aqF "$toy${tab}toy (pid" "$t/wire"'
check "serve: the index comes" 'grep -aq "^lopan${tab}1$" "$t/wire"'
check "serve: after a while, something changed, and a refresh says so" 'grep -aq "^1${tab}[0-9]*${tab}[0-9]*\(ok\)\?$" "$t/wire"'
check "serve: files answers each path with a t line, empty for one it has not" 'grep -aq "^t${tab}heap/does-not-exist${tab}${tab}${tab}$" "$t/wire"'
check "serve: a word the protocol left out is refused (changed)" 'grep -aq "does not know .changed." "$t/wire"'
# open's arguments: each a field after the grain, whole (one with a space stays one); the program whole
# too (a path with a space in it), and the root answered is the program alone
cp "$toy" "$t/a toy"
{
    msg open "$(command -v sh)$tab$tab-c${tab}printf '%s|' \"\$@\" > $t/args; sleep 2${tab}sh${tab}one${tab}two words${tab}--three"
    sleep 1
    msg open "$t/a toy${tab}address"
    sleep 0.5
    msg quit ""
} | "$hp" serve > "$t/awire" 2>/dev/null
check "serve: open's arguments are fields, each whole (got $(cat "$t/args" 2>/dev/null))" '[ "$(cat "$t/args" 2>/dev/null)" = "one|two words|--three|" ]'
check "serve: a program whose path has a space is started, and the root answered is the program alone" \
    'grep -aq "$t/a toy${tab}a toy (pid [0-9]*)${tab}layout-given" "$t/awire" && grep -aq "^$(command -v sh)${tab}sh (pid" "$t/awire"'
# the toy takes what a newcomer tries on it: arguments that are no number, or a small one, and goes on
(cd "$t" && timeout 2 "$toy" a "b c" > /dev/null 2>&1; echo $? > "$t/toyargs")
check "toy: with arguments that are no number it runs on (got $(cat "$t/toyargs"), 124 is still running)" '[ "$(cat "$t/toyargs")" = 124 ]'
# the program keeps none of our files: one open here without close-on-exec (9) is closed in it
{
    msg open "$(command -v sh)$tab$tab-c${tab}if [ -e /proc/\$\$/fd/9 ]; then echo kept; else echo closed; fi > $t/fd9; sleep 2"
    msg refresh ""
    sleep 1
    msg quit ""
} | "$hp" serve 9< /dev/null > /dev/null 2>&1
check "serve: the program started keeps none of our files (got $(cat "$t/fd9" 2>/dev/null))" '[ "$(cat "$t/fd9" 2>/dev/null)" = closed ]'
# hello: the first question, before anything is opened: the protocol spoken here, and by whom; it starts nothing
{
    msg hello "3"
    msg hello "99"
    msg refresh ""
    msg quit ""
} | "$hp" serve > "$t/hwire" 2>/dev/null
check "serve: hello says the protocol and who speaks it, whatever the window's, and opens nothing" \
    '[ "$(grep -ac "^3${tab}heappopotamus [0-9][0-9.]*" "$t/hwire")" = 2 ] && grep -aq "no program open" "$t/hwire"'
served=$(grep -ao "toy (pid [0-9]*" "$t/wire" | head -1 | sed "s/.*pid //")
sleep 0.2
check "serve: the program it started is gone after quit (pid $served)" '[ -n "$served" ] && ! kill -0 "$served" 2>/dev/null'

# index-delta: whole the first time, then what changed; applied to the first, it is the second whole
{
    msg open "$toy${tab}address"
    msg index-delta ""
    sleep 1.2
    msg refresh ""
    msg index-delta "1"
    msg index-delta "77"
    msg quit ""
} | "$hp" serve > "$t/dwire" 2>/dev/null
awk -v dir="$t" '/ok\t[0-9]+$/ { n++; next } { print > (dir "/d" n) }' "$t/dwire"
check "delta: the first is whole" '[ "$(head -1 "$t/d2")" = "full 1" ]'
check "delta: then what changed" '[ "$(head -1 "$t/d4")" = "delta 1 2" ]'
check "delta: a version never sent gets it whole" '[ "$(head -1 "$t/d5")" = "full 3" ]'
check "delta: smaller than the whole" '[ "$(wc -c < "$t/d4")" -lt "$(( $(wc -c < "$t/d5") / 4 ))" ]'
owner='function owner(l,  f) { split(l, f, "\t"); return (f[1] == "e" || f[1] == "r") ? f[3] : f[2] }'
awk "$owner"' FNR == 1 { next }
    FILENAME ~ /d4$/ { if ($0 ~ /^(node|drop)\t/) { split($0, f, "\t"); named[f[2]] = 1 } else rec[++nr] = $0; next }
    /^lopan\t/ { next }
    { base[++nb] = $0 }
    END { for (i = 1; i <= nb; i++) if (!(owner(base[i]) in named)) print base[i]; for (i = 1; i <= nr; i++) print rec[i] }' \
    "$t/d4" "$t/d2" | sort > "$t/applied"
tail -n +2 "$t/d5" | grep -v "^lopan$tab" | sort > "$t/whole"
check "delta: the first with the delta applied is the whole index, line for line" 'cmp -s "$t/applied" "$t/whole"'

section=views
# deltas, applied as a window applies them, are the whole index after every look (a mark drops a node's
# records: they must come along, or the node loses its box and is drawn anywhere)
if command -v python3 > /dev/null; then
    out=$(python3 tests/deltas.py "$hp" "$toy" 5 2>&1)
    check "delta: applied as a window does, the whole index after every look ($out)" '[ -z "$out" ]'
    if [ -x dist/toy-hs ]; then
        out=$(python3 tests/deltas.py "$hp" "$(realpath dist/toy-hs) 4000 +RTS -A64k -RTS" 6 2>&1)
        check "delta: and so with GHC's heap collected often ($out)" '[ -z "$out" ]'
    fi
    # buckets opening as the view comes close move nothing around them
    out=$(python3 tests/steady.py "$hp" "$toy" heap 2>&1)
    check "steady: zooming into the heap and out moves no region ($out)" '[ -z "$out" ]'
    # a pause the program outlives: the map as it was while paused, the program as it ended after
    if ${CC:-cc} -O1 -o "$t/grow" toys/grow.c 2> /dev/null; then
        out=$(python3 tests/pause.py "$hp" "$t/grow" 2>&1)
        check "pause: the map as it was, then the program as it is, the view moved or not ($out)" '[ -z "$out" ]'
    fi
    # a shape: what one chunk reaches, and what each site's chunks make (a chain, a tree, a table)
    if ${CC:-cc} -std=c11 -D_GNU_SOURCE -O1 -g -fno-omit-frame-pointer -o "$t/toy-shape" toys/shape.c 2> /dev/null; then
        out=$(python3 tests/shape.py "$hp" "$t/toy-shape" 2>&1)
        check "shape: from a chunk, all it reaches and no other, each site named for what its chunks make ($out)" '[ -z "$out" ]'
        if ${CC:-cc} -std=c11 -D_GNU_SOURCE -O1 -g -fno-omit-frame-pointer -o "$t/toy-sparse" toys/sparse.c 2> /dev/null; then
            out=$(timeout 60 python3 tests/sparse.py "$hp" "$t/toy-sparse" 2>&1)
            check "shape: a table that is almost empty takes no more room than what hangs from it, and that stays put ($out)" '[ -z "$out" ]'
        fi
    fi
    # a big chunk's bytes a page at a time (lopan's pager: `a ID pages N`, each asked through `files`, `ID K`)
    # lopan's find: a chunk by its address, one inside it, its end; a site or a region by name; brought when selected
    out=$(python3 tests/find.py "$hp" "$toy" 2>&1)
    check "find: what is not on the map is found by address or name, and comes when it is selected ($out)" '[ -z "$out" ]'
    # what nothing was found to point to, by call site: the dropped, and not what a big table, a variable or a register holds
    if ${CC:-cc} -std=c11 -D_GNU_SOURCE -O1 -g -fno-omit-frame-pointer -o "$t/toy-held" toys/held.c 2> /dev/null; then
        out=$(python3 tests/held.py "$hp" "$t/toy-held" 2>&1)
        check "held: a site says how many of its chunks nothing points to, and none of what is held ($out)" '[ -z "$out" ]'
    fi
    # and where a stack and what malloc has beside it are one mapping: a thread's heap and a big block, then a main heap that brk can't grow
    for toy_held in held_beside held_gaps; do
        ${CC:-cc} -std=c11 -D_GNU_SOURCE -O1 -g -fno-omit-frame-pointer -o "$t/toy-$toy_held" toys/$toy_held.c -lpthread 2> /dev/null || continue
        out=$(python3 tests/held_beside.py "$hp" "$t/toy-$toy_held" 2>&1)
        case $? in
        3) skip "$toy_held: no stack got a place beside malloc's mappings here" ;;
        *) check "$toy_held: from a stack beside malloc's own, too, and what malloc has free holds nothing ($out)" '[ -z "$out" ]' ;;
        esac
    done
    # who called: the tap's own way of finding that (src/tap_walk.c) against backtrace, from where it is easily lost
    mkdir -p "$t/both" && cp -r "$hp" "$dist/runtimes" "$t/both/"
    case $(uname -m) in aarch64) taphead=arch_arm64.tap.h ;; *) taphead=arch_x86_64.tap.h ;; esac
    if NIX_DONT_SET_RPATH=1 ${CC:-cc} -O2 -g -fPIC -shared -fvisibility=hidden -ftls-model=initial-exec -DTAP_BOTH_WAYS \
        -DARCH_TAP_HEAD="\"$taphead\"" src/tap.c src/tap_walk.c -o "$t/both/libheappopotamus.so" 2> "$t/both.err" &&
        for size in 1200 2400; do
            ${CC:-cc} -O1 -fno-stack-protector -fomit-frame-pointer -fPIC -shared -DSIZE=$size toys/callers_lib.c -o "$t/both/$size.so" 2>> "$t/both.err" || break
        done && mv "$t/both/1200.so" "$t/both/one.so" && mv "$t/both/2400.so" "$t/both/two.so"; then
        for how in "-O0" "-O2 -fomit-frame-pointer" "-O2 -fno-omit-frame-pointer"; do
            if ${CXX:-c++} -std=c++17 $how -g -w -pthread toys/callers.cpp -o "$t/both/callers" -ldl 2>> "$t/both.err"; then
                out=$(python3 tests/callers.py "$t/both/heappopotamus" "$t/both/callers" "$t/both" 2>&1)
                check "callers: found by the tap's rules as backtrace finds them, whatever the stack ($how) ($out)" '[ -z "$out" ]'
            else
                skip "callers: no C++ compiler, or it doesn't build ($how): $(tail -1 "$t/both.err")"
            fi
        done
    else
        check "callers: the tap that goes both ways builds ($(tail -3 "$t/both.err"))" false
    fi
    # and nothing that a program does while another thread allocates may wait for the tap, nor the tap for it
    if ${CC:-cc} -O1 -fPIC -shared -DLIBRARY toys/callers_waits.c -o "$t/callers_waits.so" 2> "$t/callers_waits.err" &&
        ${CC:-cc} -O1 -g -fomit-frame-pointer toys/callers_waits.c -o "$t/toy-callers-waits" -ldl -lpthread 2>> "$t/callers_waits.err"; then
        out=$(python3 tests/callers_waits.py "$hp" "$t/toy-callers-waits" "$t/callers_waits.so" 2>&1)
        check "callers: finding them waits for no lock of the loader's, and reads nothing beyond a stack ($out)" '[ -z "$out" ]'
    else
        check "callers: the program for what waits builds ($(tail -3 "$t/callers_waits.err"))" false
    fi
    # the map's own layers: memory, age, growing, on the toy whose doings are known
    out=$(python3 tests/layers.py "$hp" "$toy" 2>&1)
    check "layers: memory by the bytes, age by the birth, growing only where it grows ($out)" '[ -z "$out" ]'
    out=$(python3 tests/pages.py "$hp" "$toy" 2>&1)
    check "pages: the big buffer has 512, each its bytes, none past them; a mapping has them too ($out)" '[ -z "$out" ]'
    # a write or an undo meant for a chunk since freed does not go into the one that got its address
    if ${CC:-cc} -std=c11 -D_GNU_SOURCE -O1 -g -fno-omit-frame-pointer -o "$t/toy-told" toys/told.c 2> /dev/null; then
        out=$(python3 tests/reuse.py "$hp" "$t/toy-told" 2>&1)
        check "edit: a chunk freed and its address given out again: the write and its undo are refused ($out)" '[ -z "$out" ]'
        # killed, crashed, ended: told as gone or ended, not as an exec (a dead program has no memory either)
    out=$(python3 tests/ends.py "$hp" 2>&1)
    check "ends: a program killed, crashed or ended is told as gone or ended ($out)" '[ -z "$out" ]'
    # closing the map ends what a script started, wherever it went, and nothing else
    out=$(python3 tests/ends_all.py "$hp" 2>&1)
    check "ends: with the program all that it started, and nothing that was there before ($out)" '[ -z "$out" ]'
    # the program starts another in its place: said, and nothing learned before is written into it
        out=$(python3 tests/exec.py "$hp" "$t/toy-told" 2>&1)
        check "exec: a program that became another is told, and an id from before is not written into it ($out)" '[ -z "$out" ]'
        if ${CC:-cc} -O1 -fPIC -shared tests/slow_look.c -o "$t/slow_look.so" -ldl 2> "$t/slow_look.err"; then
            out=$(LD_PRELOAD="$t/slow_look.so${LD_PRELOAD:+:$LD_PRELOAD}" python3 tests/exec.py "$hp" "$t/toy-told" 2>&1)
            check "exec: it is told, too, if the other one was there before the first look ($out)" '[ -z "$out" ]'
        fi
        out=$(python3 tests/signals.py "$hp" 2>&1)
        check "open: the program has all its arguments, and begins with no signal ignored and none held back ($out)" '[ -z "$out" ]'
        # and followed into the other: what that one has from malloc is on the map
        if ${CC:-cc} -O1 -g -fno-omit-frame-pointer -o "$t/another" toys/another.c -lpthread 2> "$t/another.log"; then
            # (not everywhere is there a C library to link statically: without that case then)
            ${CC:-cc} -O1 -static -o "$t/another-static" toys/another.c -lpthread 2> /dev/null || rm -f "$t/another-static"
            # (nor may a setuid program be made everywhere: a sandbox may refuse it)
            setuid=setuid
            cp "$t/another" "$t/raised"
            chmod 4755 "$t/raised" 2> /dev/null || { setuid=-; skip "exec: into a setuid program (none can be made here)"; }
            rm -f "$t/raised"
            out=$(python3 tests/another.py "$hp" "$t/another" "$t/another-static" $setuid $(command -v sh bash dash zsh) 2>&1)
            check "exec: the tap goes on into the other, by every way to start one, and only where it is sure to be taken ($out)" '[ -z "$out" ]'
        else
            skip "exec: followed (toys/another.c could not be built: $(tail -1 "$t/another.log"))"
        fi
        out=$(python3 tests/late.py "$hp" "$t/toy-told" "${CC:-cc}" 2>&1)
        check "late: an allocator that a wrapper's program or a library brings after the first look is found ($out)" '[ -z "$out" ]'
    fi
    # what is typed is read by what the field is: 600 into a double is 600 in the program
    if ${CC:-cc} -std=c11 -D_GNU_SOURCE -O0 -g -fno-omit-frame-pointer -o "$t/toy-real" toys/real.c 2> /dev/null; then
        out=$(python3 tests/real.py "$hp" "$t/toy-real" 2>&1)
        check "edit: a double, a float, a whole number each gets what was typed, or it is refused ($out)" '[ -z "$out" ]'
    fi
    # the editor's panel: a program with a field of each kind, by whichever compilers there are
    panel_tried=""
    for compiler in "${CC:-cc}" gcc clang; do
        command -v "${compiler%% *}" > /dev/null || continue
        case " $panel_tried " in *" $compiler "*) continue ;; esac
        panel_tried="$panel_tried $compiler"
        # (a compiler from outside nix builds for the system's C library: whether its programs load the tap is seen first)
        echo 'int main(void) { return 0; }' > "$t/loads.c"
        if $compiler -o "$t/loads" "$t/loads.c" 2> /dev/null &&
            ! LD_PRELOAD="$(realpath "$dist")/libheappopotamus.so" "$t/loads" > "$t/loads.log" 2>&1 || [ -s "$t/loads.log" ]; then
            skip "panel ($compiler): its programs cannot load the tap: $(head -c 200 "$t/loads.log")"
            continue
        fi
        rm -rf "$t/panel" && mkdir "$t/panel"
        out=$(python3 tests/panel.py "$hp" toys "$compiler" "$t/panel" 2>/dev/null) || out="${out:-it ended with an error}"
        check "panel ($compiler): fields, where declared and allocated; each kind of value written and undone; a source newer or gone ($out)" '[ -z "$out" ]'
        out=$(python3 tests/c_types.py "$hp" toys "$compiler" "$t/panel" 2>/dev/null) || out="${out:-it ended with an error}"
        check "C by type ($compiler): how many of each, what points to what, single ones with their fields and who holds them ($out)" '[ -z "$out" ]'
        # what only the variables of a function lead to that keeps no frame pointer and pushes arguments for the call it waits in
        out=$("$compiler" -g -O2 -fomit-frame-pointer -o "$t/pushed" toys/pushed.c && "$hp" index --after 800 --types "$t/pushed" 2>/dev/null |
            awk -F"$tab" '$1 == "type" { print $4 " " $9 }' > "$t/pushed.types"
            for want in Apple Berry Cherry Date; do grep -qxE "1 (struct )?$want" "$t/pushed.types" || echo "no $want;"; done)
        check "C by type ($compiler): the variables of a function without a frame pointer, whose stack pointer moves ($out)" '[ -z "$out" ]'
        # and those of a thread beside one that waits deep in a recursion, with a frame pointer and without
        out=
        for keeps in -fno-omit-frame-pointer -fomit-frame-pointer; do
            "$compiler" -O2 -fno-omit-frame-pointer -fno-optimize-sibling-calls -c -o "$t/waits.o" toys/waits.c &&
                "$compiler" -g -O2 $keeps -o "$t/deep" toys/deep.c "$t/waits.o" -lpthread && "$hp" index --after 800 --types "$t/deep" 2>/dev/null |
                awk -F"$tab" '$1 == "type" { print $4 " " $9 }' | grep -qxE "1 (struct )?Pear" || out="$out no Pear ($keeps);"
        done
        check "C by type ($compiler): what a thread's variable leads to, though another thread is deep in a recursion ($out)" '[ -z "$out" ]'
        # threads whose stacks lie side by side in one mapping, with pages between them that can't be read
        guards=
        "$compiler" -g -O2 -o "$t/guarded" toys/guarded.c -lpthread 2> /dev/null && { timeout 1 "$t/guarded"; guards=$?; }
        if [ -z "$guards" ]; then
            skip "stacks side by side ($compiler): toys/guarded.c does not build here"
        elif [ "$guards" = 3 ]; then
            skip "stacks side by side ($compiler): this kernel has no pages of this kind (from Linux 6.13 on)"
        else
            "$hp" index --after 800 --types "$t/guarded" > "$t/guarded.types" 2> /dev/null
            "$hp" index --after 800 "$t/guarded" > "$t/guarded.map" 2> /dev/null
            out="$(awk -F"$tab" '$1 == "type" && $9 ~ /Plum$/ { print $4 }' "$t/guarded.types") $(grep -c "^n${tab}alloc-stack-thread[0-9]*$tab" "$t/guarded.map")"
            check "stacks side by side ($compiler): six threads' variables and all seven stacks are read ($out)" '[ "$out" = "6 7" ]'
        fi
        out=$(python3 tests/c_churn.py "$hp" toys "$compiler" "$t/panel" 2>/dev/null) || out="${out:-it ended with an error}"
        check "C by type ($compiler): of a program that makes and frees all the time ($out)" '[ -z "$out" ]'
        out=$(python3 tests/names.py "$hp" toys "$compiler" "$t/panel" 2>/dev/null) || out="${out:-it ended with an error}"
        check "C by type ($compiler): two files with types of the same names, each read and written by its own ($out)" '[ -z "$out" ]'
        # (what only a pointer without a mark says is how it begins, as its type is said to; a marked one doesn't)
        for mark in 0 2; do
            out="it does not build"
            $compiler -O2 -g -DMARK=$mark tests/marked.c -o "$t/marked" 2> /dev/null &&
                out=$("$hp" index --after 700 --types "$t/marked" 2> /dev/null | awk -F"$tab" '$1 == "type" && $4 > 50 { print $4, $11 ~ /^\?/ ? "not known" : $9 }' | sort | tr '\n' ';')
            [ $mark = 0 ] && bare="begins with entry" || bare="not known"
            check "C by type ($compiler, marks $mark): what a table holds that is none of its declared type ($out)" \
                '[ "$out" = "100 $bare;250 entry;750 user;80 link;" ]'
        done
        # (random programs that write their own truth down; the same ones each time)
        for flags in "-O2" "-O2 -flto"; do
            out=$(python3 tests/c_random.py "$hp" "$t/random" 9300-9305 "$compiler" $flags 2>&1)
            check "C by type ($compiler $flags): random programs, against what they say themselves ($out)" '[ -z "$out" ]'
        done
    done
    # a type the reader picks for a chunk that nothing says the type of
    if ${CC:-cc} -std=c11 -D_GNU_SOURCE -O0 -g -fno-omit-frame-pointer -o "$t/toy-pick" toys/pick.c 2> /dev/null &&
        ${CC:-cc} -std=c11 -D_GNU_SOURCE -O0 -fno-omit-frame-pointer -o "$t/toy-plain" toys/pick.c 2> /dev/null; then
        out=$(python3 tests/pick.py "$hp" "$t/toy-pick" "$t/toy-plain" 2>&1)
        check "pick: a chunk is read as the type one picks, by name or number, or all of a call site's, and that is taken back ($out)" '[ -z "$out" ]'
    fi
    # what a line and a pointer say something else of; the first page that is opened says it as every later one
    if ${CC:-cc} -std=c11 -D_GNU_SOURCE -O0 -g -fno-omit-frame-pointer -o "$t/toy-rows" toys/rows.c 2> /dev/null; then
        out=$(python3 tests/rows.py "$hp" "$t/toy-rows" 2>&1)
        check "rows: a row of pointers is no row of structs as big, by address and by call site, whichever page is opened first ($out)" '[ -z "$out" ]'
    fi
    out=$(python3 tests/edit.py "$hp" "$toy" 2>&1)
    check "edit: a page's byte written and put back by its undo; a stale write, no value, a read-only mapping refused; a field as a number ($out)" '[ -z "$out" ]'
    # what the bytes are: pointers to chunks, with their size and site; code, by its function
    out=$(python3 tests/fields.py "$hp" "$toy" 'pointer to 0x[0-9a-f]+ \([0-9]+ B, ' 'code: main \(toy\)' 'pointer into ' 2>&1)
    check "fields: a page says what its words are, pointers and code ($out)" '[ -z "$out" ]'
    # by its debug info (DWARF): its type by where it was made, else by a typed pointer to it from a global
    # (asked by name, `index --fields`: the one chunk typed by a pointer is the table, among ten thousand)
    "$hp" index --after 800 --fields list_push --fields tree_insert --fields main "$toy" > "$t/typed" 2>/dev/null
    out=$(has_all "$t/typed" 'Node\.next \(struct Node \*\) -> ' 'Node\.value = [0-9]+' '"node-[0-9]+" \(char\[[0-9]+\]\)' \
        '\[[0-9]+\] \(Entry \*\) ->')
    check "fields: by its debug info, a chunk's type and its members: by where it was made, or a typed pointer ($out)" '[ -z "$out" ]'
fi

section=dwarf
# line numbers from debug info, by themselves: as addr2line says them, for each address of the toy's code; and
# tables that are broken, under the sanitizers
if command -v addr2line > /dev/null && command -v objcopy > /dev/null && command -v objdump > /dev/null &&
    ${CC:-cc} -std=c11 -g -O1 -fsanitize=address,undefined -Isrc tests/lines.c src/heap_lines.c src/base_*.c src/os_posix.c \
        -lpthread -lm -o "$t/lines" 2> "$t/lines.log"; then
    for version in 2 3 4 5; do
        : > "$t/line_str"
        ${CC:-cc} -std=gnu11 -gdwarf-$version -O2 toys/toy.c -lpthread -o "$t/lined" 2> /dev/null
        objcopy --dump-section .debug_line="$t/line" "$t/lined" 2> /dev/null
        objcopy --dump-section .debug_line_str="$t/line_str" "$t/lined" 2> /dev/null
        objdump -h "$t/lined" | awk '$2 == ".text" { print $4, $3 }' > "$t/code"
        read -r at n < "$t/code"
        seq $((0x$at)) $((0x$at + 0x$n - 1)) | xargs printf '0x%x\n' > "$t/addresses"
        "$t/lines" "$t/line" "$t/line_str" "$PWD" 2000 < "$t/addresses" > "$t/ours" 2> "$t/lines.err"
        addr2line -e "$t/lined" < "$t/addresses" | sed 's/ (disc.*//; s/^??:.*/?/; s/.*:[0?]$/?/' > "$t/theirs"
        check "lines: DWARF $version, each address has the line addr2line says ($(diff "$t/ours" "$t/theirs" | grep -c '^<') of $(grep -vc '^?' "$t/ours") differ; $(head -c 200 "$t/lines.err"))" \
            '[ "$(grep -vc "^?" "$t/ours")" -gt 500 ] && cmp -s "$t/ours" "$t/theirs"'
    done
else
    skip "lines: no addr2line, objcopy and objdump, or no compiler with the sanitizers"
fi

# where chunks come from in the source, and which come from a line: the functions put into others, the callers, what only wraps malloc
if ! command -v python3 > /dev/null; then
    skip "lines and links: where chunks come from (no python3)"
elif ${CC:-cc} -std=gnu11 -g -O1 -fsanitize=address,undefined -Isrc -I"$dist" -DHEAP_VERSION='"test"' tests/code.c $globals_srcs -rdynamic -ldl -lm \
    -lpthread -lz -lzstd $(pkg-config --cflags --libs libbpf) -o "$t/code" 2> "$t/code.err"; then
    if ${CC:-cc} -g -w -O1 "$PWD/tests/links_deep.c" -o "$t/links_deep" 2>> "$t/code.err"; then
        out=$(timeout 60 python3 tests/links_deep.py "$hp" "$t/links_deep" "$PWD/tests/links_deep.c" 2>&1)
        check "links: where blocks may come from further out than calls are kept, that is said ($out)" '[ -z "$out" ]'
    fi
    for flags in "-O0" "-O2" "-O2 -gdwarf-4"; do
        if ${CXX:-c++} -g -std=c++17 -w $flags "$PWD/tests/code_from.cc" -o "$t/code_from" 2>> "$t/code.err"; then
            out=$(HEAPPOPOTAMUS_TAP=$(realpath "$dist/libheappopotamus.so") ASAN_OPTIONS=detect_leaks=0 python3 tests/code.py "$t/code" "$t/code_from" "$PWD/tests/code_from.cc" 2>&1)
            check "lines ($flags): where chunks come from, the nearest first, and which come from a line ($out)" '[ -z "$out" ]'
            # the same over the protocol: lopan's `is`, `where` and `paths`
            if ${CXX:-c++} -s -std=c++17 -w $flags "$PWD/tests/code_from.cc" -o "$t/code_plain" 2>> "$t/code.err"; then
                out=$(timeout 60 python3 tests/links.py "$hp" "$t/code_from" "$PWD/tests/code_from.cc" "$t/code_plain" 2>&1)
                check "links ($flags): what a box is in the source, and the boxes of a line, in every grain ($out)" '[ -z "$out" ]'
            fi
        else
            skip "lines ($flags): where chunks come from (no C++ compiler for it)"
        fi
    done
else
    check "lines: where chunks come from: the test is built ($(grep -m1 error "$t/code.err"))" false
fi

# the tap goes into programs with a C library of their own: one it asks too much of is ended by the loader at its start
if command -v readelf > /dev/null; then
    # (GLIBC_ABI_...: what only newer ones offer, by its name; sorted after the numbers)
    newest=$(readelf -VW "$dist/libheappopotamus.so" | grep -o 'GLIBC_[0-9A-Z][0-9A-Z_.]*' | sort -Vu | tail -1)
    check "tap: it loads with a C library as old as 2.17 ($newest)" \
        '[ "$(printf "%s\n" GLIBC_2.17 "$newest" | sort -V | tail -1)" = GLIBC_2.17 ]'
    check "tap: it brings no C library along" \
        '! readelf -dW "$dist/libheappopotamus.so" | grep -E "RUNPATH|RPATH" | grep -q glibc'
else
    skip "tap: no readelf"
fi

# who made a call that a probe saw, on stacks made for it: functions with and without a frame pointer, and where it can't be told
if ${CC:-cc} -std=c11 -g -O1 -Isrc -I"$dist" -DHEAP_VERSION='"test"' tests/callers_seen.c $globals_srcs -rdynamic -ldl -lm -lpthread \
    -lz -lzstd $(pkg-config --cflags --libs libbpf) -o "$t/callers_seen" 2> "$t/callers_seen.log"; then
    out=$("$t/callers_seen" 2>&1 || echo "exit $?")
    check "callers: of a call that a probe saw, none is missing in between, and where it isn't sure the list ends ($out)" '[ -z "$out" ]'
else
    check "callers: the walk by itself builds ($(grep -m1 error "$t/callers_seen.log"))" false
fi

# unwind tables by themselves: where each function has saved its caller's frame pointer, at each address where that
# may change, as readelf says it (of the toy and of heappopotamus itself); what is read of a stack by them, of which only a
# little is there; and broken ones, under the sanitizers
case $(uname -m) in x86_64) fp="6 rbp" ;; aarch64) fp="29 x29" ;; *) fp="" ;; esac
if [ -n "$fp" ] && command -v readelf > /dev/null && command -v objcopy > /dev/null &&
    ${CC:-cc} -std=c11 -g -O1 -fsanitize=address,undefined -Isrc tests/unwind.c src/heap_unwind.c src/base_*.c src/os_posix.c \
        -lpthread -lm -o "$t/unwind" 2> "$t/unwind.log"; then
    for program in "$toy" "$hp"; do
        objcopy --dump-section .eh_frame="$t/eh_frame" "$program" "$t/copied" 2> /dev/null
        at=$(readelf -SW "$program" | sed 's/\[ */[/' | awk '$2 == ".eh_frame" { print $4 }')
        readelf --debug-dump=frames-interp -W "$program" 2> /dev/null | awk -v name="${fp#* }" '
            $1 == "LOC" { col = 0; for (i = 1; i <= NF; i++) if ($i == name) col = i; next }
            / FDE / { fde = 1 } / CIE / { fde = 0 }
            fde && NF >= 2 && $1 ~ /^[0-9a-f]+$/ && length($1) == 16 && $2 !~ /^[0-9a-f]+$/ {
                v = col ? $col : "u"; print $1, (v ~ /^c[-+]/ ? substr(v, 2) : "-") }' > "$t/saved"
        cut -d' ' -f2 "$t/saved" > "$t/theirs"
        began=$(date +%s)
        cut -d' ' -f1 "$t/saved" | "$t/unwind" "$t/eh_frame" "$at" "${fp% *}" 100 > "$t/ours" 2> "$t/unwind.err"
        ended="exit $?, $(wc -l < "$t/ours") lines in $(($(date +%s) - began)) s" # (142: its own clock of 60 s ended it)
        # (once more if it isn't as it should be, only to say if it is so each time: 139 now and then is the sanitizer's own, whose
        # memory is taken where addresses have many random bits)
        cmp -s "$t/ours" "$t/theirs" ||
            ended="$ended; again: $(cut -d' ' -f1 "$t/saved" | "$t/unwind" "$t/eh_frame" "$at" "${fp% *}" 100 2>&1 > "$t/again" | head -c 200; wc -l < "$t/again") lines, with the shell's word $(sh -c '"$0" "$1" "$2" "$3" 100 < /dev/null > /dev/null 2>&1; echo $?' "$t/unwind" "$t/eh_frame" "$at" "${fp% *}"), $(sysctl -n vm.mmap_rnd_bits 2>&1 | head -c 60) random bits; $(uname -r), pages of $(getconf PAGESIZE), $(${CC:-cc} --version | head -1), $(readelf --version | head -1), $(grep -m1 -oE "paca|pacg" /proc/cpuinfo) $(grep -m1 -ow bti /proc/cpuinfo)"
        check "unwind: where $(basename "$program")'s functions save the frame pointer, as readelf says ($(diff "$t/ours" "$t/theirs" | grep -c '^<') of $(wc -l < "$t/theirs") differ, $(grep -vc '^-$' "$t/theirs") saved; $ended; $(cmp "$t/ours" "$t/theirs" 2>&1 | sed "s|$t/||g") $(head -c 200 "$t/unwind.err"))" \
            '[ "$(grep -vc "^-$" "$t/theirs")" -gt 5 ] && cmp -s "$t/ours" "$t/theirs"'
        # and where the caller's frame begins: so much above the stack pointer, or the frame pointer
        readelf --debug-dump=frames-interp -W "$program" 2> /dev/null | awk '
            / FDE / { fde = 1 } / CIE / { fde = 0 }
            fde && NF >= 2 && $1 ~ /^[0-9a-f]+$/ && length($1) == 16 && $2 !~ /^[0-9a-f]+$/ {
                print $1, ($2 ~ /^(rsp|rbp|sp|x29)[-+]/ ? $2 : $2 ~ /^exp$/ ? "-" : "?") }' |
            sed "s/ rsp/ 7/; s/ rbp/ 6/; s/ sp/ 31/; s/ x29/ 29/" | grep -v '?' > "$t/canonical"
        cut -d' ' -f2 "$t/canonical" > "$t/theirs"
        cut -d' ' -f1 "$t/canonical" | "$t/unwind" "$t/eh_frame" "$at" canonical > "$t/ours" 2> "$t/unwind.err"
        check "unwind: where $(basename "$program")'s frames end, as readelf says ($(diff "$t/ours" "$t/theirs" | grep -c '^<') of $(wc -l < "$t/theirs") differ)" \
            '[ "$(wc -l < "$t/theirs")" -gt 20 ] && cmp -s "$t/ours" "$t/theirs"'
    done
else
    skip "unwind: no readelf and objcopy, no compiler with the sanitizers, or another machine"
fi

section=grains
# the source describes itself: its grains, switched in place (the same program); news for the log
{
    msg open "$toy${tab}address"
    msg refresh ""
    msg index-delta ""
    msg grain "site"
    msg index-delta "1"
    msg quit ""
} | "$hp" serve > "$t/gwire" 2>/dev/null
check "grains: open lists heappopotamus's own, and says it builds what is in sight" 'grep -aq "boxes-relative in-sight find lit is where can-halt${tab}type site address shape" "$t/gwire"'
check "what: each box says what it is, by address and by call site" \
    '(for w in ".:program" "heap:region" "site-list_push:call site"; do grep -aq "^a${tab}${w%%:*}${tab}what${tab}${w#*:}$" "$t/gwire" || exit 1; done) &&
     grep -aq "^a${tab}heap/.*${tab}what${tab}block$" "$t/gwire" && grep -aq "^a${tab}map-.*${tab}what${tab}mapping$" "$t/gwire"'
check "news: the window is told the program was started (in refresh's answer)" 'grep -aq "^say${tab}${tab}started toy (pid" "$t/gwire"'
check "grain: switched in place, the next index is whole and by call site" \
    'grep -aq "^full 1$" "$t/gwire" && grep -aq "^n${tab}site-list_push${tab}" "$t/gwire"'
pids=$(grep -a "^n$tab.$tab$tab" "$t/gwire" | sed "s/.*(pid \([0-9]*\).*/\1/" | sort -u | wc -l)
check "grain: the same program before and after (one pid, got $pids)" '[ "$pids" = 1 ]'

# no grain asked for: by type with debug info; without, by call site, who allocated what; by address if the chunks have no
# site to go by
first() {
    {
        msg open "$1$tab"
        msg refresh ""
        sleep 1
        msg refresh ""
        msg index-delta ""
        msg quit ""
    } | "$hp" serve 2>/dev/null
}
first "$toy" > "$t/fwire"
check "first sight: with no grain asked for, a program with debug info is by type" \
    'grep -aq "^n${tab}own/toy.c${tab}" "$t/fwire" && ! grep -aq "^n${tab}site-" "$t/fwire"'
if command -v "${STRIP:-strip}" > /dev/null && "${STRIP:-strip}" -g -o "$t/toy-bare" "$toy" 2> /dev/null; then
    first "$t/toy-bare" > "$t/fwire"
    check "first sight: and one without it by call site" \
        'grep -aq "^n${tab}site-list_push${tab}" "$t/fwire" && ! grep -aq "by address" "$t/fwire"'
else
    skip "first sight: without debug info (no strip)"
fi
if [ -x dist/toy-go ]; then
    {
        msg open "$(realpath dist/toy-go)$tab"
        msg refresh ""
        sleep 1
        msg refresh ""
        msg index-delta ""
        msg quit ""
    } | "$hp" serve > "$t/fwire" 2>/dev/null
    check "first sight: a runtime's own heap has no call sites, and is by address, said so" \
        'grep -aq "^say${tab}\.${tab}shown \*\*by address\*\*" "$t/fwire" && ! grep -aq "^n${tab}site-" "$t/fwire"'
fi

section=walked
# what of a program's memory is read and found, each by itself
if ${CC:-cc} -std=c11 -g -O1 -fsanitize=address,undefined -Isrc -I"$dist" -DHEAP_VERSION='"test"' tests/ends_attached.c $globals_srcs -rdynamic -ldl -lm \
    -lpthread -lz -lzstd $(pkg-config --cflags --libs libbpf) -o "$t/ends-attached" 2> "$t/ends-attached.log"; then
    out=$("$t/ends-attached" 2>&1)
    check "ends: a program attached to runs on, and its child ($out)" '[ -z "$out" ]'
else
    unbuilt "$t/ends-attached.log" "ends: attached"
fi
if ${CC:-cc} -std=c11 -g -O1 -fsanitize=address,undefined -Isrc -I"$dist" -DHEAP_VERSION='"test"' tests/zeroed.c $globals_srcs -rdynamic -ldl -lm \
    -lpthread -lz -lzstd $(pkg-config --cflags --libs libbpf) -o "$t/zeroed" 2> "$t/zeroed.log"; then
    out=$("$t/zeroed" 2>&1)
    check "zeroed data is its file's, also where the system calls it [heap]; the heap behind it is not ($out)" '[ -z "$out" ]'
else
    unbuilt "$t/zeroed.log" "zeroed data"
fi
if ${CC:-cc} -std=c11 -g -O1 -Isrc -I"$dist" -DHEAP_VERSION='"test"' tests/walked.c $globals_srcs -rdynamic -ldl -lm \
    -lpthread -lz -lzstd $(pkg-config --cflags --libs libbpf) -o "$t/walked" 2> "$t/walked.log"; then
    out=$("$t/walked" 2>&1)
    check "attach: malloc's big blocks are found, and what only looks like one isn't taken for one ($out)" '[ -z "$out" ]'
else
    unbuilt "$t/walked.log" "attach: the walk of big blocks"
fi
# heaps too big to be read, or in several pieces: every block is found, or lies in what is said to be left out
heaps_built() {
    ${CC:-cc} -std=c11 -g -O1 -Isrc -I"$dist" -DHEAP_VERSION='"test"' "$@" tests/heaps.c $globals_srcs -rdynamic -ldl -lm \
        -lpthread -lz -lzstd $(pkg-config --cflags --libs libbpf) -o "$t/heaps" 2> "$t/heaps.log"
}
if heaps_built; then
    out=$("$t/heaps" all 2>&1)
    check "attach: heaps in several pieces, threads' too: all their blocks are found, and none that was freed ($out)" '[ -z "$out" ]'
    for limit in 'HEAPS_MS=0' 'CHUNK_COST=MB(256)' 'CHUNKS_MOST=500'; do # (the time it stands still; the memory there is; how many)
        out=$(heaps_built "-D$limit" && "$t/heaps" some 1 2>&1)
        check "attach: and heaps over the limit ($limit: $out)" '[ -z "$out" ]'
    done
else
    unbuilt "$t/heaps.log" "attach: heaps in several pieces"
fi
section=halt
# the program held, every thread of it, and let go (heap_halt.c); then as a window's pause asks for it
if ${CC:-cc} -std=c11 -g -O1 -Isrc -I"$dist" -DHEAP_VERSION='"test"' tests/halt.c $globals_srcs -rdynamic -ldl -lm \
    -lpthread -lz -lzstd $(pkg-config --cflags --libs libbpf) -o "$t/halt" 2> "$t/halt.log"; then
    out=$("$t/halt" 10 2> /dev/null)
    check "halt: held, nothing in it moves, and it goes on, whoever ends; no signal is lost ($out)" '[ -z "$out" ]'
else
    unbuilt "$t/halt.log" "halt"
fi
if command -v python3 > /dev/null && ${CC:-cc} -g -O1 -o "$t/moving" toys/moving.c -lpthread 2> "$t/moving.log"; then
    mkdir -p "$t/halted"
    out=$(python3 tests/halt.py "$hp" "$t/moving" "$t/halted" 3 2> /dev/null)
    check "halt: a pause that asks for it holds the program; its map stays, a value can be written, it goes on ($out)" '[ -z "$out" ]'
else
    skip "halt: over the protocol (no python3, or toys/moving.c did not build)"
fi
# halted when it allocates at a line of its code, as lopan asks for it from a map of the source
if ! command -v python3 > /dev/null; then
    skip "halt at a line (no python3)"
elif ${CC:-cc} -g -O1 -fPIC -shared "$PWD/toys/halt_lines_lib.c" -o "$t/halt_lines.so" 2> "$t/halt_lines.log"; then
    for how in "-O0" "-O2 -fomit-frame-pointer"; do
        if ${CXX:-c++} -g -std=c++17 -w $how "$PWD/toys/halt_lines.cc" -o "$t/halt_lines" -ldl 2>> "$t/halt_lines.log"; then
            out=$(timeout 200 python3 tests/halt_lines.py "$hp" "$t/halt_lines" "$PWD/toys/halt_lines.cc" "$t/halt_lines.so" "$PWD/toys/halt_lines_lib.c" 2>&1)
            check "halt at a line ($how): in the call that is nearest there, and nowhere else; its signs come and go ($out)" '[ -z "$out" ]'
            # (what a wrapper starts in its place has the tap as it was: as many callers are kept, too)
            out=$(timeout 200 python3 tests/halt_lines.py "$hp" "$t/halt_lines" "$PWD/toys/halt_lines.cc" "$t/halt_lines.so" "$PWD/toys/halt_lines_lib.c" "$(command -v env)" 2>&1)
            check "halt at a line ($how): and so in a program that a wrapper started in its place ($out)" '[ -z "$out" ]'
        else
            skip "halt at a line ($how): no C++ compiler for it: $(tail -1 "$t/halt_lines.log")"
        fi
    done
fi
# halted in the very call that meets a condition, before a free is done and before the program has a new block
if ${CC:-cc} -std=c11 -g -O1 -fno-omit-frame-pointer -Isrc -I"$dist" -DHEAP_VERSION='"test"' tests/when.c $globals_srcs -rdynamic -ldl -lm -lpthread \
    -lz -lzstd $(pkg-config --cflags --libs libbpf) -o "$t/when" 2> "$t/when.log"; then
    out=$(HEAPPOPOTAMUS_TAP=$(realpath "$dist/libheappopotamus.so") timeout 120 "$t/when" 2>&1 || echo "it ended with $?")
    check "halted in the call that meets a condition, and goes on ($out)" '[ -z "$out" ]'
else
    unbuilt "$t/when.log" "halted in the call that meets a condition"
fi
# and as it is set on the map: it stands, says why and by which calls, and goes on with the window
if command -v python3 > /dev/null &&
    ${CC:-cc} -std=c11 -D_GNU_SOURCE -g -O1 -fno-omit-frame-pointer -fno-optimize-sibling-calls -pthread toys/cache.c -o "$t/cache" 2> "$t/cache.err"; then
    out=$(timeout 300 python3 tests/halts.py "$hp" "$t/cache" 2>&1 || echo "it ended with $?")
    check "halted at what happens in memory, as it is set on the map: a type's 1,001st, a free, a second free ($out)" '[ -z "$out" ]'
else
    skip "halted at what happens in memory (no python3, or no compiler: $(head -1 "$t/cache.err" 2> /dev/null))"
fi
# in a real window: Space lets it go on, however quickly it is pressed (LOPAN_APP: a lopan-app of 0.12 or newer; an older one can't
# say that a program stands, and has no word for it)
if [ -x "${LOPAN_APP:-}" ] && ! grep -qa can-halt "$LOPAN_APP"; then
    skip "Space at a halt, in a real window (this lopan is older than 0.12)"
elif [ -x "${LOPAN_APP:-}" ] && command -v python3 > /dev/null && command -v Xvfb > /dev/null && command -v xdotool > /dev/null &&
    ${CC:-cc} -std=c11 -D_GNU_SOURCE -g -O1 -fno-omit-frame-pointer -pthread tests/beat.c -o "$t/beat" 2> "$t/beat.err"; then
    out=$(timeout 400 python3 tests/space.py "$hp" "$LOPAN_APP" "$t/beat" 2>&1 || echo " it ended with $?")
    check "in a window: after a halt the program does what the window says, however quickly Space is pressed ($out)" '[ -z "$out" ]'
else
    skip "Space at a halt, in a real window (no LOPAN_APP, Xvfb or xdotool)"
fi
# from the map into gdb: at the very call, with the block and its type; and the program goes on when gdb ends
if [ -x "$t/cache" ] && command -v python3 > /dev/null && command -v gdb > /dev/null &&
    ${CXX:-c++} -std=c++17 -g -O1 -fno-omit-frame-pointer tests/gdb.cc -o "$t/orders" 2> "$t/orders.err"; then
    ${CC:-cc} -std=c11 -D_GNU_SOURCE -g -O1 tests/gdb_steps.c -o "$t/steps" 2> /dev/null
    notes=-
    command -v rustc > /dev/null && rustc -g -C opt-level=2 tests/gdb.rs -o "$t/notes" 2> /dev/null && notes=$t/notes
    out=$(timeout 400 python3 tests/gdb.py "$hp" "$t/cache" "$t/orders" "$t/steps" "$notes" 2>&1 || echo "it ended with $?")
    check "into gdb from a halt, from a block and out of a pause, and on from there in the program's lines; when gdb ends the program goes on ($out)" '[ -z "$out" ]'
    [ "$notes" != - ] || skip "steps in gdb from a halt in Rust (no rustc)"
else
    skip "into gdb from the map (no gdb, no python3, or no compiler)"
fi
# (and what the C library does by entering its own functions again: attached to further down, where the probes see that)
if ${CC:-cc} -std=c11 -D_GNU_SOURCE -g -O1 -w -fno-omit-frame-pointer -pthread tests/again.c -o "$t/twice" 2> "$t/twice.err" && command -v python3 > /dev/null; then
    out=$(timeout 120 python3 tests/again.py "$hp" "$t/twice" 2>&1 || echo " it ended with $?")
    check "what is freed twice is met, at once and long after, and nothing else ($out)" '[ -z "$out" ]'
else
    skip "what is freed twice (no python3, or no compiler: $(head -1 "$t/twice.err" 2> /dev/null))"
fi
section=walked
if ${CC:-cc} -std=c11 -g -O1 -Isrc -I"$dist" -DHEAP_VERSION='"test"' tests/untouched.c $globals_srcs -rdynamic -ldl -lm \
    -lpthread -lz -lzstd $(pkg-config --cflags --libs libbpf) -o "$t/untouched" 2> "$t/untouched.log"; then
    out=$("$t/untouched" 2>&1)
    check "attach: a program stays as it is: no page tables for what it never touched, a guard page is no swap ($out)" '[ -z "$out" ]'
else
    unbuilt "$t/untouched.log" "attach: what a program never touched"
fi
section=dwarf
# a program's variables and their types, as its debug info has them (Dwarf_Globals), for C and, if there is a go, for Go
if ${CC:-cc} -std=c11 -g -O1 -fsanitize=address,undefined -Isrc -I"$dist" -DHEAP_VERSION='"test"' tests/globals.c $globals_srcs -rdynamic -ldl -lm \
    -lpthread -lz -lzstd $(pkg-config --cflags --libs libbpf) -o "$t/globals" 2> "$t/globals.log"; then
    ${CC:-cc} -g -O1 tests/globals/a.c tests/globals/b.c -o "$t/globals-c"
    # (gcc calls a short a `short int`)
    "$t/globals" "$t/globals-c" 2> "$t/globals.err" | sed "s/\(short\|long\) int/\1/g" > "$t/globals.out"
    for line in 'counted Count:number/8 = 4711' 'table short[3][4]:array/24[12] of (short:number/2-)' 'chosen function *:pointer/8 of (function:function/0)' \
        'far struct hidden *:pointer/8 of (struct hidden:struct/24 { secret@0 int:number/4-, more@8 struct hidden *[2]:array/16[2] })' \
        'head Node *:pointer/8 of (Node:struct/32 { next@0 struct Node *:pointer/8, name@8 char *:pointer/8, weight@16 double:real/8, flags(bits)@0 unsigned int:number/4 })'; do
        check "globals: $line" 'grep -qxF -- "$line" "$t/globals.out"'
    done
    check "globals: one inside a function, and nothing wrong ($(grep WRONG "$t/globals.out"; head -3 "$t/globals.err"))" \
        'grep -q "^turns long:number/8- = " "$t/globals.out" && ! grep -q "WRONG\|BEYOND" "$t/globals.out" && ! grep -q "ERROR\|runtime error" "$t/globals.err"'
    # where debug packages put them: by the build id, in a folder for all programs
    if command -v objcopy > /dev/null &&
        ${CC:-cc} -std=c11 -g -O1 -Isrc -I"$dist" -DHEAP_VERSION='"test"' -DDEBUG_ROOT="\"$t/packages\"" tests/globals.c $globals_srcs -rdynamic -ldl \
            -lm -lpthread -lz -lzstd $(pkg-config --cflags --libs libbpf) -o "$t/globals-apart" 2>> "$t/globals.log" &&
        ${CC:-cc} -g -O1 -Wl,--build-id=0x0123456789abcdef tests/globals/a.c tests/globals/b.c -o "$t/globals-id"; then
        mkdir -p "$t/packages/.build-id/01" && objcopy --only-keep-debug "$t/globals-id" "$t/packages/.build-id/01/23456789abcdef.debug" &&
            objcopy --strip-all "$t/globals-id" "$t/globals-stripped"
        check "globals: from debug info that is found by the program's build id" \
            '"$t/globals-apart" "$t/globals-stripped" 2>/dev/null | grep -q "^counted Count:number/8 = 4711"'
    else
        skip "globals: from debug info found by a build id (no objcopy, or the test did not build)"
    fi
    if command -v go > /dev/null; then
        mkdir -p "$t/globals-go" && cp tests/globals/main.go "$t/globals-go/" && printf 'module toy\ngo 1.22\n' > "$t/globals-go/go.mod"
        (cd "$t/globals-go" && GOCACHE="$t/gocache" GOTELEMETRY=off go build -o ../globals-gotoy .) 2> "$t/go.log"
        "$t/globals" "$t/globals-gotoy" closures > "$t/globals.out" 2> "$t/globals.err"
        check "globals: Go's, with its own names of types and what a closure holds" \
            'grep -q "^main.one main.Person:struct/56!go { Name@0 string:struct/16!go, Age@16 int:number/8-!go, Home@24 \*main.Address:pointer/8!go" "$t/globals.out" &&
             grep -q "closure who@24 \*main.Person:pointer/8!go" "$t/globals.out" && ! grep -q "WRONG\|BEYOND" "$t/globals.out"'
    else
        skip "globals: Go's (no go)"
    fi
else
    unbuilt "$t/globals.log" "globals"
fi

section=tight
# how tight chunks lie (heap_spread.c): made-up groups against a slow count, and lists laid out on purpose, which say it themselves
if ${CC:-cc} -std=c11 -g -O1 -fsanitize=address,undefined -Isrc -I"$dist" -DHEAP_VERSION='"test"' tests/spread.c $globals_srcs -rdynamic -ldl -lm \
    -lpthread -lz -lzstd $(pkg-config --cflags --libs libbpf) -o "$t/spread" 2> "$t/spread.log" &&
    ${CC:-cc} -std=c11 -D_GNU_SOURCE -O1 -g -fno-omit-frame-pointer toys/spread.c -o "$t/toy-spread"; then
    out=$(HEAPPOPOTAMUS_TAP="$(cd "$dist" && pwd)/libheappopotamus.so" ASAN_OPTIONS=detect_leaks=0 "$t/spread" "$t/toy-spread" 2>&1)
    check "spread: lines and steps are what a slow count and the program itself say ($(echo "$out" | grep ', not \|WRONG\|ERROR' | head -3))" \
        'echo "$out" | grep -q "^all right$"'
else
    unbuilt "$t/spread.log" "spread"
fi

section=grains
# the grain and the selection changed a hundred times at random: every answer comes, and it ends with 0
# (under the sanitizers: nothing made for a grain or a selection leaks, or is used after the next)
if command -v python3 > /dev/null; then
    out=$(python3 tests/grains.py "$hp" "$toy" 100 2 2>&1)
    check "grains: changed with the selection a hundred times at random, it ends well ($out)" '[ -z "$out" ]'
else
    skip "grains: changed at random (no python3)"
fi

section=index
# `index` shows every chunk, and goes out as it is made: it takes some of what the map is long, and not many times that
cat > "$t/many.c" << 'C'
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
int main(void) {
    static char *text[60000];
    for (int i = 0; i < 60000; i++) {
        text[i] = malloc(24 + i % 80);
        snprintf(text[i], 24, "text %d", i);
    }
    return (int)sleep(60);
}
C
if command -v python3 > /dev/null && ${CC:-cc} -O0 "$t/many.c" -o "$t/many" 2> "$t/many.err"; then
    out=$(python3 - "$hp" "$t/many" << 'PY'
import resource, subprocess, sys
p = subprocess.Popen([sys.argv[1], "index", "--after", "1000", sys.argv[2]], stdout=subprocess.PIPE, stderr=subprocess.DEVNULL)
said = chunks = 0
for line in p.stdout:
    said += len(line)
    chunks += line.startswith(b"n\t0x")
p.wait()
print(chunks, resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss // 1024, said // 2**20)
PY
)
    most=${out#* } most=${most% *}
    check "index: 60,000 chunks are all there, and it takes no more than twice the length of what it says (chunks, MB, MB said: $out)" '[ "${out%% *}" -ge 60000 ] && [ "$most" -lt $((${out##* } * 2)) ]'
else
    skip "index: what it takes (no python3, or no compiler: $(head -1 "$t/many.err" 2> /dev/null))"
fi

section=types
# an array of very many pointers is followed to its end, wherever it lies
if ${CC:-cc} -std=c11 -D_GNU_SOURCE -O1 -g toys/table.c -o "$t/table" 2> "$t/table.err"; then
    out=$("$hp" index --after 3000 --types "$t/table" 2> /dev/null | awk -F"$tab" '$1 == "type" && $9 == "item" { print $4 }')
    check "C by type: all that a table of 70,000 pointers leads to is known, in a global and in a block (140,000: $out)" '[ "$out" = 140000 ]'
fi

# in a union nobody can say which of two tables is there, but by the size of what they lead to
if ${CC:-cc} -std=c11 -D_GNU_SOURCE -O1 -g toys/unions.c -o "$t/unions" 2> "$t/unions.err"; then
    out=$("$hp" index --after 3000 --types "$t/unions" 2> /dev/null |
        awk -F"$tab" '$1 == "type" && $4 && $9 ~ /^(apple|bolt|pear|either|sized|cut)$/ { print $9 "=" $4 }' | sort | tr '\n' ' ')
    check "C by type: of two tables in a union the one that is there, or none ($out)" '[ "$out" = "cut=1 either=1 pear=2000 sized=1 " ]'
fi

# near a type, each object has a box of its own (of a C program; a language that moves them: ghc)
if command -v python3 > /dev/null && ${CC:-cc} -std=c11 -D_GNU_SOURCE -O1 -g toys/orders.c -o "$t/orders" 2> "$t/orders.err"; then
    out=$(python3 tests/boxes.py "$hp" order/ 10 "$t/orders" 2> "$t/boxes.seen")
    check "C by type: near a type a box for each object, and what comes and goes told as that ($(cat "$t/boxes.seen") $out)" '[ -z "$out" ]'
else
    skip "C by type: a box for each object (no python3 or no compiler)"
fi
if command -v python3 > /dev/null && ${CC:-cc} -std=c11 -D_GNU_SOURCE -O1 -g toys/places.c -o "$t/places" 2> "$t/places.err"; then
    out=$(python3 tests/places.py "$hp" "$t/places" toys/sessions.py 2>&1)
    check "by type: an array's elements keep their boxes while its block is there, and only then; what can't be told is said ($out)" '[ -z "$out" ]'
else
    skip "by type: an array's elements keep their boxes (no python3 or no compiler)"
fi
if command -v python3 > /dev/null; then
    out=$(python3 tests/boxes.py "$hp" .Order 10 python3 toys/orders.py 2> "$t/boxes.seen")
    check "python: near a type a box for each object, whose page is never another's that has its place now ($(cat "$t/boxes.seen") $out)" '[ -z "$out" ]'
else
    skip "python: a box for each object (no python3)"
fi
if command -v python3 > /dev/null && command -v nm > /dev/null && [ -x "$t/orders" ] &&
    ${CC:-cc} -O1 -fPIC -shared tests/held_reads.c -o "$t/held_reads.so" -ldl 2> "$t/held_reads.err"; then
    out=$(timeout 60 python3 tests/broken_list.py "$hp" "$t/held_reads.so" "$t/orders" 2>&1)
    check "C by type: a list that ends in the middle of the reading, as its first one is another by now, takes no other's type or box ($out)" '[ -z "$out" ]'
else
    skip "C by type: a list that ends in the middle of the reading (no python3, nm or compiler)"
fi
if command -v python3 > /dev/null && ${CC:-cc} -std=c11 -D_GNU_SOURCE -O0 -g tests/two_sizes.c -o "$t/two_sizes" 2> "$t/two_sizes.err"; then
    out=$(timeout 60 python3 tests/two_sizes.py "$hp" "$t/two_sizes" 2>&1)
    check "C by type: what is known of some isn't said of others just as big from the same place ($out)" '[ -z "$out" ]'
else
    skip "C by type: others just as big from the same place (no python3 or no compiler)"
fi
if command -v python3 > /dev/null && ${CC:-cc} -std=c11 -D_GNU_SOURCE -O1 -g toys/fruits.c -o "$t/fruits" 2> "$t/fruits.err"; then
    out=$(python3 tests/ids.py "$hp" "$t/fruits" 2>&1)
    check "C by type: an object's id is never another's, however many types were looked at between ($out)" '[ -z "$out" ]'
else
    skip "C by type: an object's id is never another's (no python3 or no compiler)"
fi

# the map by type, of a runtime made up for it (tests/by_type_rt.c): what it says, and what a new answer moves and tells
if command -v python3 > /dev/null && ${CC:-cc} -std=c11 -fPIC -shared -fvisibility=hidden -Isrc tests/by_type_rt.c -o "$t/fake-types.so" 2> "$t/fake-types.err"; then
    out=$(python3 tests/by_type.py "$hp" "$toy" "$t/fake-types.so" 2>&1)
    check "types: modules, types and links as the runtime says them, each in its place ($out)" '[ -z "$out" ]'
else
    skip "types: the map by type (no python3, or no compiler: $(head -1 "$t/fake-types.err" 2>/dev/null))"
fi

# a heap that takes a while to read by type: the map says how old it is
if command -v python3 > /dev/null && ${CC:-cc} -g -O1 -pthread tests/aged.c -o "$t/aged" 2> "$t/aged.err"; then
    out=$(python3 tests/types_age.py "$hp" "$t/aged" 2>&1)
    check "by type: a map that is old says how old, and a program that ends is read once more, standing still ($out)" '[ -z "$out" ]'
else
    skip "by type: how old the map is (no python3, or no compiler: $(head -1 "$t/aged.err" 2> /dev/null))"
fi

# what is said of an object is of one moment: the program replaces all of them before each reading of a page, in turn
if command -v python3 > /dev/null && ${CC:-cc} -g -O1 -fno-omit-frame-pointer tests/replaced.c -o "$t/replaced" 2> "$t/replaced.err" &&
    ${CC:-cc} -std=c11 -O1 -fPIC -shared tests/between.c -o "$t/between.so" -ldl 2>> "$t/replaced.err"; then
    replaced_python=$(python3 -c 'import os, sys; (3, 12) <= sys.version_info < (3, 15) and print(os.path.realpath(sys.executable))')
    out=$(python3 tests/replaced.py "$hp" "$t/between.so" "$t/replaced" $replaced_python 2>&1)
    check "a page is of one moment, and says what changes while it is read ($out)" '[ -z "$out" ]'
else
    skip "a page is of one moment (no python3, or no compiler: $(head -1 "$t/replaced.err" 2> /dev/null))"
fi

# by type a look holds a runtime's pages, not its objects: the same map, and the objects are there as soon as another view asks
if command -v python3 > /dev/null && ${CC:-cc} -std=c11 -fPIC -shared -fvisibility=hidden -Isrc -DWITH_WALK tests/by_type_rt.c -o "$t/fake-walks.so" 2> "$t/fake-types.err" &&
    ${CC:-cc} -std=c11 -fPIC -shared -fvisibility=hidden -Isrc -DWITH_WALK -DWITH_PAGES tests/by_type_rt.c -o "$t/fake-pages.so" 2> "$t/fake-types.err"; then
    out=$(python3 tests/type_look.py "$hp" "$toy" "$t/fake-walks.so" "$t/fake-pages.so" 2>&1)
    check "types: a look with a runtime's pages for its objects shows the same map, and every other view the objects ($out)" '[ -z "$out" ]'
    if ${CC:-cc} -std=gnu11 -O1 -g tests/type_pause.c -o "$t/type-pause" 2> "$t/fake-types.err"; then
        out=$(python3 tests/type_pause.py "$hp" "$t/type-pause" "$t/fake-walks.so" "$t/fake-pages.so" 2>&1)
        check "types: paused with a runtime's pages, another view is of a new moment, all of it, and says so ($out)" '[ -z "$out" ]'
        for with in "" -DWITH_PAGES; do
            ${CC:-cc} -std=c11 -fPIC -shared -fvisibility=hidden -Isrc -DWITHOUT_PLACES -DWITH_WALK $with tests/by_type_rt.c -o "$t/fake-points$with.so"
        done
        out=$(python3 tests/type_points.py "$hp" "$t/type-pause" "$t/fake-points.so" "$t/fake-points-DWITH_PAGES.so" 2>&1)
        check "types: a runtime's page is nowhere taken for an object: pointers, changes, what is held, sums ($out)" '[ -z "$out" ]'
    else
        skip "types: a new moment in a pause ($(head -1 "$t/fake-types.err"))"
    fi
else
    skip "types: a look with a runtime's pages (no python3, or no compiler: $(head -1 "$t/fake-types.err" 2>/dev/null))"
fi

# a C program's box of a type: C's own pages, to be changed there, and who holds what
if command -v python3 > /dev/null && ${CC:-cc} -g -O1 -fno-omit-frame-pointer tests/type_pages.c -o "$t/type_pages" 2> "$t/type_pages.err"; then
    out=$(python3 tests/type_pages.py "$hp" "$t/type_pages" 2>&1)
    check "c by type: a type's chunks with C's own pages, a value changed there, who holds one ($out)" '[ -z "$out" ]'
else
    skip "c by type: its pages (no python3, or no compiler: $(head -1 "$t/type_pages.err" 2> /dev/null))"
fi

# a page with thousands of links, where there are many objects
if command -v python3 > /dev/null && ${CC:-cc} -g -O1 tests/many_links.c -o "$t/many_links" 2> "$t/many_links.err"; then
    out=$(python3 tests/many_links.py "$hp" "$t/many_links" 2>&1)
    check "c by type: a page with thousands of links among many objects is answered ($out)" '[ -z "$out" ]'
else
    skip "c by type: a page with many links (no python3, or no compiler: $(head -1 "$t/many_links.err" 2> /dev/null))"
fi

# the lines of one object that is chosen
if command -v python3 > /dev/null && ${CC:-cc} -g -O1 tests/chosen.c -o "$t/chosen" 2> "$t/chosen.err"; then
    out=$(python3 tests/chosen.py "$hp" "$t/chosen" 2>&1)
    check "c by type: a chosen object's lines, to what it leads to and from who holds it, as they are now ($out)" '[ -z "$out" ]'
else
    skip "c by type: a chosen object's lines (no python3, or no compiler: $(head -1 "$t/chosen.err" 2> /dev/null))"
fi
if command -v python3 > /dev/null && ${CC:-cc} -g -O1 tests/chosen_far.c -o "$t/chosen_far" 2> "$t/chosen.err"; then
    out=$(python3 tests/chosen_far.py "$hp" "$t/chosen_far" 2>&1)
    check "c by type: a chosen object's line ends at the thousand its other end is in, also after others were freed ($out)" '[ -z "$out" ]'
else
    skip "c by type: a chosen object's line into a thousand (no python3, or no compiler: $(head -1 "$t/chosen.err" 2> /dev/null))"
fi
if command -v python3 > /dev/null && ${CC:-cc} -g -O1 tests/chosen_box.c -o "$t/chosen_box" 2> "$t/chosen.err"; then
    out=$(timeout 120 python3 tests/chosen_box.py "$hp" "$t/chosen_box" 2> /dev/null)
    check "c by type: a chosen object's box stays its own in whichever thousand it is counted, and goes with it ($out)" '[ -z "$out" ]'
else
    skip "c by type: a chosen object's box from thousand to thousand (no python3, or no compiler: $(head -1 "$t/chosen.err" 2> /dev/null))"
fi

# chunks with the very same content, of a program that knows which it has
if command -v python3 > /dev/null && ${CC:-cc} -std=c11 -D_GNU_SOURCE -O1 -g -fno-omit-frame-pointer toys/copies.c -o "$t/copies" 2> "$t/copies.err"; then
    out=$(python3 tests/copies.py "$hp" "$t/copies" 2>&1)
    check "copies: by call site, which chunks have the very same content, and after some were freed and others written ($out)" '[ -z "$out" ]'
else
    skip "copies: no python3, or no compiler ($(head -1 "$t/copies.err" 2> /dev/null))"
fi

# all texts in a program's memory, which are known: how often each, what its copies take, where they are
if command -v python3 > /dev/null && ${CC:-cc} -g -O1 -fno-omit-frame-pointer tests/texts.c -o "$t/texts" 2> "$t/texts.err"; then
    out=$(python3 tests/texts.py "$hp" "$t/texts" 2>&1)
    check "texts: every text in the memory, its copies, its places, and one whole ($out)" '[ -z "$out" ]'
    out=$(python3 tests/found.py "$hp" "$t/texts" 2>&1)
    check "found: a word or a number looked for in all of the memory, and where it stands ($out)" '[ -z "$out" ]'
    if ${CC:-cc} -std=c11 -D_GNU_SOURCE -O1 -g tests/written_over.c -o "$t/written-over" 2> "$t/over.err"; then
        out=$(python3 tests/written_over.py "$hp" "$t/written-over" 2>&1)
    else
        out=$(cat "$t/over.err")
    fi
    check "found: what was written over since it was found is said to be, and never shown as letters ($out)" '[ -z "$out" ]'
    whose_cpp=
    command -v c++ > /dev/null && c++ -g -O1 -fno-omit-frame-pointer tests/whose.cpp -o "$t/whose-cpp" 2> /dev/null && whose_cpp="$t/whose-cpp"
    ${CC:-cc} -g -O1 -D_GNU_SOURCE -fno-omit-frame-pointer tests/whose.c -o "$t/whose" -pthread 2> "$t/whose.err" && out=$(python3 tests/whose.py "$hp" "$t/whose" $whose_cpp 2>&1) || out="$out$(cat "$t/whose.err")"
    check "found: whose each text and each place is: a call's, a stack's, a file's, freed, or not known ($out)" '[ -z "$out" ]'
else
    skip "texts: (no python3, or no compiler: $(head -1 "$t/texts.err" 2> /dev/null))"
fi

section=sites
# without symbols a function has no name, but it is one all the same: two calls of malloc in it are one call site
if command -v strip > /dev/null; then
    cat > "$t/two.c" << 'END'
#include <stdlib.h>
#include <unistd.h>
void *volatile kept[60];
__attribute__((noinline)) void fill(int from) { for (int i = from; i < from + 20; i += 2) kept[i] = malloc(24), kept[i + 1] = malloc(40); }
__attribute__((noinline)) void other(int from) { for (int i = from; i < from + 20; i++) kept[i] = malloc(56); }
int main(void) { fill(0); fill(20); other(40); pause(); return 0; }
END
    ${CC:-cc} -O2 "$t/two.c" -o "$t/two" && strip -o "$t/two-stripped" "$t/two"
    for of in two two-stripped; do
        "$hp" index --site --after 700 "$t/$of" 2> /dev/null | grep "^n${tab}site-[a-z][^/${tab}]*${tab}[.]${tab}" | sed 's/.*  \([0-9]* B, [0-9]* chunks\).*/\1/' | sort > "$t/$of.sites"
    done
    check "by call site: a stripped program has the same boxes, by function ($(tr '\n' ';' < "$t/two-stripped.sites"))" \
        '[ "$(wc -l < "$t/two.sites")" = 2 ] && cmp -s "$t/two.sites" "$t/two-stripped.sites"'
    check "by call site: the threads' stacks are no allocations nobody saw" \
        '"$hp" index --site --after 700 "$t/two" 2> /dev/null > "$t/two.index"; grep -q "^n${tab}site-(stacks)${tab}" "$t/two.index" && ! grep -q "^n${tab}site-(found)${tab}" "$t/two.index"'
    # (a chunk a helper names is none anybody saw being allocated)
    mkdir -p "$t/xdg3/heappopotamus/allocators"
    printf 'allocator twohelp\ndetect fill\nhelper %s\n' "$t/help.sh" > "$t/xdg3/heappopotamus/allocators/help.spec"
    {
        msg open "$t/two${tab}site"
        sleep 0.7
        msg refresh ""
        msg index-delta ""
        msg quit ""
    } | XDG_CONFIG_HOME="$t/xdg3" "$hp" serve 2> /dev/null > "$t/two.wire"
    out=$(LC_ALL=C awk -F"$tab" '
        $1 == "stat" && $2 == "by call site" && !($6 in full) { short[$6] = $3; full[$6] = $7; sub(/\\n.*/, "", full[$6]) }
        $1 == "n" && $3 == "." && index($2, "site-") == 1 { box[$2] = $8 }
        END { for (s in full) print s ": " short[s] ", " full[s] (index(box[s], full[s] "  ") == 1 ? "" : ", but its box: " box[s]) }
    ' "$t/two.wire" | sort)
    check "by call site: the stats panel calls each as its box does ($(echo "$out" | tr '\n' ';'))" \
        'echo "$out" | grep -qx "site-(found): not seen, not seen being allocated" &&
         echo "$out" | grep -qx "site-(stacks): stacks, the threads. stacks" && ! echo "$out" | grep -q "but its box"'
fi
# code in a file that is no ELF file, as .NET's .dll are: the call site is where in the file, at every start the same
if ${CC:-cc} -std=c11 -D_GNU_SOURCE -O1 -fno-omit-frame-pointer -o "$t/nofile" toys/nofile.c 2> /dev/null; then
    page=$(getconf PAGESIZE)
    [ "$(uname -m)" = aarch64 ] && behind=12 || behind=6
    "$hp" index --site --after 500 "$t/nofile" "$t/nofile.dll" 2> /dev/null > "$t/nofile.index"
    check "by call site: a call from a file that is no ELF file is named by where it is in it ($(grep -o 'site-nofile.dll[^/]*  [^/]*' "$t/nofile.index" | head -1))" \
        'grep -q "^n${tab}site-nofile[.]dll+$(printf %x $((page + behind)))${tab}[.]${tab}.*  500 B, 5 chunks" "$t/nofile.index"'
fi

section=types
# (its objects' shares are of what is on the map: malloc's live bytes are less than them, and every bar was full)
{
    msg open "$(dirname "$toy")/toy-typed${tab}type"
    sleep 1.5
    msg refresh ""
    msg quit ""
} | "$hp" serve 2> /dev/null | LC_ALL=C awk -F"$tab" '
    $1 == "stat" && $2 == "by type" { print $5; n++; sum += $5; if ($5 > most) most = $5 }
    END { print (n > 1 && most > 0 && sum <= 1.01 ? "fine" : "not") }' > "$t/shares"
check "by type: the stats panel's shares are parts of one whole ($(tr '\n' ' ' < "$t/shares"))" 'grep -qx fine "$t/shares"'

section=dwarf
# debug info and symbols that were taken out of the program and stand in a file beside it are read as if they were in it, by its build
# id or its checksum; a file that isn't the program's is not
if command -v objcopy > /dev/null; then
    apart() { # HOW FOLDER: a stripped bank in $t/apart/HOW, its debug info in FOLDER there
        mkdir -p "$t/apart/$1/$2" && objcopy --only-keep-debug "$t/apart/$1/whole" "$t/apart/$1/$2/bank.debug" &&
            objcopy --strip-all --add-gnu-debuglink="$t/apart/$1/$2/bank.debug" "$t/apart/$1/whole" "$t/apart/$1/bank"
    }
    mkdir -p "$t/apart/id" "$t/apart/sum" "$t/apart/other"
    said() { # a program's types, and its call sites by their functions
        "$hp" index --after 900 --by-type "$1" 2> /dev/null | awk -F"$tab" '$1 == "n" && $2 ~ /^type\// { print $8 }' | sort
        "$hp" index --after 900 --site "$1" 2> /dev/null | awk -F"$tab" '$1 == "n" && $2 ~ /^site-/ { sub("  .*", "", $8); print $8 }' | sort -u
    }
    ${CC:-cc} -O1 -g -fno-omit-frame-pointer -Wl,--build-id=sha1 toys/bank.c -o "$t/apart/id/whole" 2> "$t/apart.err" &&
        ${CC:-cc} -O1 -g -fno-omit-frame-pointer -Wl,--build-id=none toys/bank.c -o "$t/apart/sum/whole" 2>> "$t/apart.err" &&
        cp "$t/apart/sum/whole" "$t/apart/other/whole" && apart id .debug 2>> "$t/apart.err" && apart sum . 2>> "$t/apart.err" &&
        apart other . 2>> "$t/apart.err" && printf x >> "$t/apart/other/bank.debug"
    whole=$(said "$t/apart/id/whole")
    for how in id sum; do
        check "debug info in a file beside the program is read, by its $how ($(echo "$whole" | wc -l) types and functions; $(head -1 "$t/apart.err"))" \
            '[ "$(echo "$whole" | wc -l)" -gt 5 ] && [ "$(said "$t/apart/$how/bank")" = "$whole" ]'
    done
    rm "$t/apart/id/.debug/bank.debug" && cp "$t/apart/other/bank.debug" "$t/apart/id/.debug/"
    check "debug info of another build isn't, by its sum or its id" \
        '[ -x "$t/apart/other/bank" ] && ! { said "$t/apart/other/bank"; said "$t/apart/id/bank"; } | grep -qxF "$(echo "$whole" | grep "  x" | head -1)"'
    # in the program itself, compressed as a compiler does it that is asked to
    for how in zlib zstd; do
        if objcopy --compress-debug-sections=$how "$t/apart/id/whole" "$t/apart/id/$how" 2>> "$t/apart.err"; then
            check "debug info compressed with $how is read" '[ "$(said "$t/apart/id/$how")" = "$whole" ]'
        else
            skip "debug info compressed with $how (this objcopy can't)"
        fi
    done
    # one that seems to be a terabyte isn't read through for its checksum
    mkdir -p "$t/apart/huge" && cp "$t/apart/sum/whole" "$t/apart/huge/whole" && apart huge . 2>> "$t/apart.err" &&
        python3 -c 'import os, sys; os.truncate(sys.argv[1], 1 << 40)' "$t/apart/huge/bank.debug" 2>> "$t/apart.err"
    if [ "$(wc -c < "$t/apart/huge/bank.debug")" -gt 4294967296 ]; then
        begun=$(date +%s)
        said "$t/apart/huge/bank" > "$t/apart/left"
        check "debug info beside the program: a file of a terabyte is let be ($(($(date +%s) - begun)) s)" \
            '[ -s "$t/apart/left" ] && [ $(($(date +%s) - begun)) -lt 20 ]'
    else
        skip "debug info beside the program: a file of a terabyte (none can be made here)"
    fi
    # as distributions pack it: made smaller (Debian), and what several programs have in common in a file of its own (Fedora)
    if command -v dwz > /dev/null; then
        mkdir -p "$t/apart/deb" "$t/apart/rpm" # (DWARF 4: dwz doesn't read all that clang writes in 5)
        for one in bank shape; do
            ${CC:-cc} -std=c11 -D_GNU_SOURCE -O1 -gdwarf-4 -fno-omit-frame-pointer -Wl,--build-id=sha1 toys/$one.c -o "$t/apart/rpm/$one" 2>> "$t/apart.err"
        done
        cp "$t/apart/rpm/bank" "$t/apart/deb/whole" && dwz "$t/apart/deb/whole" 2>> "$t/apart.err" && apart deb . 2>> "$t/apart.err"
        (cd "$t/apart/rpm" && dwz -m common -M ../common bank shape) 2>> "$t/apart.err" && mv "$t/apart/rpm/bank" "$t/apart/rpm/whole" &&
            apart rpm .debug 2>> "$t/apart.err"
        for how in deb rpm; do
            check "debug info as a package has it is read ($how; $(tail -1 "$t/apart.err"))" '[ "$(said "$t/apart/$how/bank")" = "$whole" ]'
        done
        # C++: what two units have in common says no language, and has theirs
        mkdir -p "$t/apart/cpp"
        cat > "$t/apart/cpp/both.h" << 'EOF'
#include <list>
#include <map>
#include <optional>
struct Point { int x, y; };
struct Box { std::optional<long> maybe; std::map<long, Point> places; std::list<Point> row; };
Box *make(long n);
EOF
        printf '#include "both.h"\nBox *make(long n) { Box *b = new Box; b->maybe = n; b->places[n] = {3, 4}; b->row.push_back({5, 6}); return b; }\n' > "$t/apart/cpp/make.cpp"
        printf '#include "both.h"\n#include <unistd.h>\nBox *g[8];\nint main() { for (long i = 0; i < 8; i++) { g[i] = make(i); g[i]->row.push_back({7, 8}); } sleep(4); return (int)*g[0]->maybe; }\n' > "$t/apart/cpp/main.cpp"
        ${CXX:-c++} -std=c++17 -O1 -gdwarf-4 -fno-omit-frame-pointer "$t/apart/cpp/make.cpp" "$t/apart/cpp/main.cpp" -o "$t/apart/cpp/whole" 2>> "$t/apart.err"
        said "$t/apart/cpp/whole" > "$t/apart/cpp.whole"
        dwz -o "$t/apart/cpp/small" "$t/apart/cpp/whole" 2>> "$t/apart.err"
        check "debug info of C++ as a package has it is read ($(wc -l < "$t/apart/cpp.whole") types and functions; $(tail -1 "$t/apart.err"))" \
            'grep -q "Point.* in a list" "$t/apart/cpp.whole" && said "$t/apart/cpp/small" | cmp -s - "$t/apart/cpp.whole"'
        "$unplugged" index --after 900 --values Box "$t/apart/cpp/small" > "$t/bare.values" 2> /dev/null
        check "debug info of C++ as a package has it isn't taken for C's without the plugin" \
            'grep -q "^value" "$t/bare.values" && ! grep -q "union _\|struct _" "$t/bare.values"'
        # and with what two programs have in common in a file of its own
        cp "$t/apart/cpp/whole" "$t/apart/cpp/one" && cp "$t/apart/cpp/whole" "$t/apart/cpp/two" &&
            (cd "$t/apart/cpp" && dwz -m common -M "$t/apart/cpp/common" one two) 2>> "$t/apart.err"
        check "debug info of C++ in a file that two programs share is read ($(tail -1 "$t/apart.err"))" \
            '[ -s "$t/apart/cpp/common" ] && [ -s "$t/apart/cpp.whole" ] && said "$t/apart/cpp/one" | cmp -s - "$t/apart/cpp.whole"'
        rm -f "$t/apart/rpm/common"
        said "$t/apart/rpm/bank" > "$t/apart/left"
        check "without the file that has what is common no type is told as another ($(wc -l < "$t/apart/left") types and functions)" \
            '[ -s "$t/apart/left" ] && ! grep -v "^_\|^[a-z_]*  x" "$t/apart/left" | grep "  x" | grep -qvxF "$whole"'
    else
        skip "debug info as a package has it (no dwz)"
    fi
else
    skip "debug info in a file beside the program (no objcopy)"
fi
# a part in assembler, as Rust's own library has some on arm64: it has no library that a plugin could know
printf '.text\n.globl idle\nidle:\n nop\n.section .note.GNU-stack,"",%%progbits\n' > "$t/idle.s"
${CC:-cc} -O1 -g -fno-omit-frame-pointer -Wl,-u,idle toys/bank.c "$t/idle.s" -o "$t/with-idle" 2> "$t/idle.err"
"$unplugged" index --after 900 --by-type "$t/with-idle" > "$t/idle.map" 2>> "$t/idle.err"
out=$(grep -o -m1 "No plugin knows[^)]*)" "$t/idle.map")
check "debug info of a program with assembler in it: no plugin is said to be missing ($out; $(tail -1 "$t/idle.err"))" \
    'grep -q "^n${tab}type/" "$t/idle.map" && [ -z "$out" ]'

section=grains
# what is chosen in one grain is marked in the next; what can't be had says why
if command -v python3 > /dev/null && ${CC:-cc} -O1 -g -fno-omit-frame-pointer toys/bank.c -o "$t/bank" 2> "$t/bank.err" &&
    ${CC:-cc} -O1 -fno-omit-frame-pointer toys/bank.c -o "$t/bank-plain"; then
    out=$(python3 tests/lit.py "$hp" "$t/bank" "$t/bank-plain" 2>&1)
    check "lit: what is chosen in one grain is marked in the next, and a grain that can't be had says what is missing ($out)" '[ -z "$out" ]'
fi

section=tight
# how tight things lie: the map's numbers and words against the addresses
if command -v python3 > /dev/null && ${CC:-cc} -O1 -g -fno-omit-frame-pointer toys/bank.c -o "$t/bank" 2> "$t/bank.err" &&
    ${CC:-cc} -std=c11 -D_GNU_SOURCE -O1 -g -fno-omit-frame-pointer toys/shape.c -o "$t/tight-shape"; then
    out=$(python3 tests/tight.py "$hp" "$t/bank" "$t/tight-shape" 2>&1)
    check "tight: by type as by call site and as the addresses say, and how far a shape's links lead ($out)" '[ -z "$out" ]'
fi

section=ghc
# which lines made a Haskell program's values, by GHC's table of places if it has one (`just toy-hs`)
if [ -x "$dist/toy-hs-types-map" ] && command -v python3 > /dev/null &&
    ${CC:-cc} -std=c11 -fPIC -shared -fvisibility=hidden -Isrc tests/ghc_rt.c -o "$t/ghc-told.so" 2> "$t/ghc-told.err"; then
    out=$(python3 tests/hs_made.py "$hp" "$t/ghc-told.so" "$dist/toy-hs-types" "$dist/toy-hs-types-map" 2>&1)
    check "haskell: the lines that made its values, and without GHC's table what would tell them ($out)" '[ -z "$out" ]'
    for how in "" --nonmoving-gc; do
        out=$(GHCRTS=$how python3 tests/objects_at.py "$hp" ghc "$t/ghc-told.so" main:Main.Account 3000 "$dist/toy-hs-types" 2>&1)
        check "haskell: whose an address is, wherever in the object, and in which field${how:+, $how} ($out)" '[ -z "$out" ]'
    done
    out=$(python3 tests/found_type.py "$hp" haskell "$dist/toy-hs-types" 2>&1)
    check "found: in a Haskell heap by the object and its field ($out)" '[ -z "$out" ]'
    out=$(python3 tests/by_line.py "$hp" "$dist/toy-hs-types" "$dist/toy-hs-types-map" "$(command -v python3)" 2>&1)
    check "by call site: a runtime's objects by module and line, the same boxes without debug info ($out)" '[ -z "$out" ]'
    out=$(timeout 60 python3 tests/links_lines.py "$hp" hs/Types.hs:43 "$dist/toy-hs-types-map" 2>&1)
    check "links: haskell: each line's box is that line, and leads there and back ($out)" '[ -z "$out" ]'
elif [ -s "$t/ghc-told.err" ] && grep -q "error" "$t/ghc-told.err"; then
    check "haskell: who made it: the test's reader is built ($(grep -m1 error "$t/ghc-told.err"))" false
else
    skip "haskell: who made it (just toy-hs builds the programs)"
fi

section=badreads
# every runtime that was there above, with reads that fail or bring something else, as of a program that ends or writes
# meanwhile: heappopotamus comes to its end by itself, whatever it read
if command -v python3 > /dev/null && ${CC:-cc} -std=c11 -O1 -fPIC -shared tests/badreads.c -ldl -o "$t/badreads.so" 2> "$t/badreads.err"; then
    set -- c "$(dirname "$toy")/toy-typed"
    python3 -c 'import sys; sys.exit(not (3, 12) <= sys.version_info < (3, 15))' && set -- "$@" -- python "$(command -v python3)" toys/toy.py
    [ ! -x dist/toy-hs-types ] || set -- "$@" -- haskell dist/toy-hs-types
    [ ! -x dist/toy-ml ] || set -- "$@" -- ocaml dist/toy-ml
    [ ! -e "$t/java/Toy.class" ] || set -- "$@" -- jvm "$jbin/java" -cp "$t/java" Toy
    [ ! -x "$t/toy-go" ] || set -- "$@" -- go "$t/toy-go"
    [ ! -s "$t/php" ] || set -- "$@" -- php "$(command -v "$php")" toys/php/toy.php
    [ ! -e "$t/toy.beam" ] || set -- "$@" -- erlang "$(command -v "$erl")" -noshell -pa "$t" -s toy main
    [ ! -s "$t/node" ] || set -- "$@" -- node "$(command -v "$node")" toys/node/toy.js
    [ ! -e "$t/dotnet-types/out/Types.dll" ] || set -- "$@" -- dotnet "$(command -v dotnet)" "$t/dotnet-types/out/Types.dll"
    out=$(python3 tests/badreads.py "$hp" "$t/badreads.so" 45 "$@" 2>&1)
    check "a program that can't be read now and then, or writes meanwhile, ends no look and holds none up ($out)" '[ -z "$out" ]'
else
    skip "reads that fail (no python3, or no compiler: $(head -1 "$t/badreads.err" 2> /dev/null))"
fi

section=python
# a Python heap by type (3.12 to 3.14), against a program whose numbers are known
if command -v python3 > /dev/null && python3 -c 'import sys; sys.exit(not (3, 12) <= sys.version_info < (3, 15))'; then
    out=$(python3 tests/py_types.py "$hp" "$(command -v python3)" 2>&1)
    check "python by type: each class, how many, and what they hold ($out)" '[ -z "$out" ]'
    # (started by a path with `..` in it, which no other map would know its file by)
    out=$(timeout 60 python3 tests/links_lines.py "$hp" /toys/orders.py:14 "$(command -v python3)" -X tracemalloc toys/../toys/orders.py 2>&1)
    check "links: python: each line's box is that line, and leads there and back ($out)" '[ -z "$out" ]'
    out=$(python3 tests/py_refs.py "$hp" "$(command -v python3)" 2>&1)
    check "python by address: a line is a reference, no letters, hashes or leftovers that read like an address ($out)" '[ -z "$out" ]'
    out=$(python3 tests/chosen.py "$hp" "$(command -v python3)" tests/chosen_hub.py 2>&1)
    check "python by type: a chosen object's lines, to what it leads to and from who holds it, as they are now ($out)" '[ -z "$out" ]'
    out=$(python3 tests/py_edit.py "$hp" "$(command -v python3)" 2>&1)
    check "python by type: what is changed on a page is seen at the next question ($out)" '[ -z "$out" ]'
    out=$(python3 tests/found_type.py "$hp" python "$(command -v python3)" toys/objects.py 2>&1)
    check "found: in a Python heap by the object and its field ($out)" '[ -z "$out" ]'
    # its threads replace the objects while they are read
    out=$(python3 tests/moment.py "$hp" 10 "$(command -v python3)" toys/churn.py 2>&1)
    code=$?
    check "python: no row mixes two objects, in a program that replaces them all the time ($(echo "$out" | tr '\n' ' '))" '[ $code = 0 ]'
    # and against Python's own word on what is there and what refers to what (tests/python_rt.c writes ours down)
    if ${CC:-cc} -std=c11 -fPIC -shared -fvisibility=hidden -Isrc tests/python_rt.c -o "$t/python-told.so" 2> "$t/python-told.err"; then
        out=$(python3 tests/py_truth.py "$hp" "$(command -v python3)" "$t/python-told.so" 2>&1)
        check "python by type: no reference that isn't one, and each object's fields and holders ($out)" '[ -z "$out" ]'
        out=$(python3 tests/py_made.py "$hp" "$(command -v python3)" "$t/python-told.so" 2>&1)
        check "python: the lines that make a class' objects, and with tracemalloc how many each ($out)" '[ -z "$out" ]'
        out=$(python3 tests/py_rows.py "$hp" "$(command -v python3)" "$t/python-told.so" 2>&1)
        check "python by type: a type's rows come to its bytes ($out)" '[ -z "$out" ]'
        for how in "" malloc debug; do
            out=$(PYTHONMALLOC=$how python3 tests/objects_at.py "$hp" python "$t/python-told.so" __main__.Slotted 1000 "$(command -v python3)" toys/objects.py 2>&1)
            check "python: whose an address is, wherever in the object, and in which field${how:+, PYTHONMALLOC=$how} ($out)" '[ -z "$out" ]'
        done
        out=$(python3 tests/py_fails.py "$hp" "$(command -v python3)" "$t/python-told.so" 2>&1)
        check "python by type: a program that can't be read now and then breaks nothing ($out)" '[ -z "$out" ]'
    else
        skip "python by type: against its own word (no compiler: $(head -1 "$t/python-told.err"))"
    fi
else
    skip "python by type (no python3 of 3.12 to 3.14)"
fi

section=refresh
# refresh brings the view and answers with the news after its first line
{
    msg open "$toy${tab}address"
    msg refresh "${nl}0${tab}0${tab}4000${tab}4000${tab}1${tab}${tab}150"
    msg quit ""
} | "$hp" serve > "$t/owire" 2>/dev/null
check "refresh: with a view it builds it, and its answer carries the news" \
    'grep -aq "^ok${tab}[0-9]*$" "$t/owire" && grep -aA1 "^1${tab}[0-9]*${tab}[0-9]*$" "$t/owire" | grep -aq "^say${tab}${tab}started toy (pid"'

# the window's stats: in refresh's answer, the heap, and its regions with their share and a place to go
grep -a "^stat$tab" "$t/owire" > "$t/stats" || true
check "stats: refresh's answer has the heap's live bytes, and each big region with its share and its node" \
    'grep -q "^stat${tab}heap${tab}live${tab}[0-9]* [KM]\?B${tab}" "$t/stats" &&
     grep -q "^stat${tab}by region${tab}\[heap\]${tab}[0-9]* [KM]\?B${tab}0\.[0-9]*${tab}heap${tab}" "$t/stats"'

# pause: the map as it was (from the first refresh that says `paused` to the first that does not), the
# view still followed (shown, hidden: no change); after it, all that changed
# (the view is a part of the heap's box, near: where that is depends on the boxes before it, so it is asked first)
{
    msg open "$toy${tab}address"
    sleep 1.2
    msg refresh ""
    msg index-delta "0"
    msg quit ""
} | "$hp" serve 2> /dev/null > "$t/pwhere"
view=$(awk -F"\t" -v OFS="\t" '$1 == "b" && $2 == "heap" { print $3 + 200, $4 + 200, $3 + 2200, $4 + 2200, 3, "", 150 }' "$t/pwhere")
{
    msg open "$toy${tab}address"
    msg index-delta ""
    sleep 1.2
    msg refresh ""
    msg index-delta "1"
    msg refresh "paused$nl"
    sleep 1.2
    msg refresh "paused$nl$view"
    msg index-delta "2"
    sleep 2
    msg refresh "paused all$nl$view"
    msg index-delta "3"
    msg refresh ""
    msg index-delta "4"
    msg pause ""
    msg refresh "$view"
    msg quit ""
} | "$hp" serve > "$t/pwire" 2>/dev/null
awk '/^delta /{d=$2" "$3} /^(node|drop)\t/{split($0, f, "\t"); print d, f[1], f[3]}' "$t/pwire" > "$t/pmarks"
check "change kinds: a delta says what kind of change (new, removed...)" 'grep -q "^1 2 node new$" "$t/pmarks"'
check "change kinds: what each means here, told once (for the window's legend)" \
    '[ "$(grep -c "^kind${tab}" "$t/pwire")" = 6 ] && grep -q "^kind${tab}busy${tab}filled and emptied" "$t/pwire"'
check "pause: paused, what the view opens is shown, and nothing is called a change" \
    'grep -q "^2 3 node shown$" "$t/pmarks" && ! grep "^2 3 " "$t/pmarks" | grep -qv " \(shown\|hidden\)$"'
again=$(awk -F"\t" '/^(delta|full) /{d=$0} /^t\t/{ if (d ~ /^delta 2 /) seen[$2] = 1; else if (d ~ /^delta 3 / && ($2 in seen)) n++ } END{print n+0}' "$t/pwire")
check "pause: and stays so: a bucket's text, once sent in the pause, is not sent again (got $again)" \
    '[ "$again" = 0 ] && ! grep "^3 [0-9]* " "$t/pmarks" | grep -qv " \(shown\|hidden\)$"'
check "pause: resumed, the delta brings what changed meanwhile" 'grep -q "^[34] [0-9]* node new$" "$t/pmarks"'
check "pause: the questions pause, resume and touch are gone (flags of refresh now)" 'grep -aq "does not know .pause." "$t/pwire"'
check "refresh: a view where its flags go (protocol 2's body) is refused, not taken for flags" \
    'grep -aq "refresh.s first line is its flags" "$t/pwire"'

# paused and zoomed in, a bucket keeps its size as it opens (its chunks' lines were known or guessed
# right, and the pause's note adds no line): nothing around it moves
far="0${tab}0${tab}4000${tab}4000${tab}0.3${tab}${tab}150"
near="0${tab}0${tab}4000${tab}4000${tab}6${tab}${tab}150"
{
    msg open "$toy${tab}address"
    msg index-delta ""
    msg refresh "paused$nl$far"
    msg refresh "paused$nl$far"
    msg index-delta ""
    msg refresh "paused$nl$near"
    msg refresh "paused$nl$near"
    msg refresh "paused$nl$near"
    msg index-delta ""
    msg quit ""
} | "$hp" serve > "$t/zwire" 2>/dev/null
sizes=$(awk -F"$tab" '$1 == "b" && $2 == "heap" { print $5 "x" $6 }' "$t/zwire" | sort -u | tr "\n" " ")
check "pause: zoomed in, buckets open and nothing around them moves (the region: $sizes)" '[ "$(echo $sizes | wc -w)" = 1 ]'

{
    msg open "/no/such/program$tab"
    msg open "999999$tab"
} | "$hp" serve > "$t/wire2" 2>/dev/null
check "serve: a program that cannot be run is said so" 'grep -aq "could not run /no/such/program" "$t/wire2"'
check "serve: a pid that is no process is said so" 'grep -aq "there is no process 999999" "$t/wire2"'

# ---- the heap walk: what a running program already had, against what the tap saw ----
section=walk
"$hp" walkcheck --after 800 "$toy" > "$t/walkall" 2>/dev/null
tail -1 "$t/walkall" > "$t/walk"
check "walk: every chunk the tap saw, found in the heap ($(cat "$t/walk"))" 'grep -q " only-tap 0 " "$t/walk"'
check "walk: and few it did not (allocated before the tap was in)" '[ "$(sed "s/.*only-walk \([0-9]*\).*/\1/" "$t/walk")" -lt 20 ]'
check "walk: chunks malloc keeps aside (tcache) are not taken for live ones" '! grep -q " cached 0 " "$t/walk"'
check "walk: a big chunk with a mapping of its own ($(grep "^  big " "$t/walkall" | tr "\n" ";"))" 'grep -q " mmapped 1 " "$t/walk"'

# ---- attaching to a running program (eBPF): needs `just caps` ----
section=attach
# (HEAP_ATTACH: another build of it that has them, so that the rest is tried without)
att=${HEAP_ATTACH:-$hp}
"$toy" > /dev/null 2>&1 &
running=$!
sleep 0.5
if getcap "$att" 2>/dev/null | grep -q cap_bpf; then
    "$att" index --after 1500 --texts --pid "$running" > "$t/att" 2> "$t/atterr"
    sed '/^# text /,$d' "$t/att" > "$t/attidx"
    achunks=$(grep "^n$tab" "$t/attidx" | awk -F"$tab" '$4 == "chunk"' | wc -l)
    check "attach: a running program's chunks, found by walking its heap (got $achunks; $(grep -v '^ ' "$t/atterr" | tail -3 | tr '\n' ' ' | cut -c1-400))" '[ "$achunks" -gt 10000 ]'
    check "attach: those from before are marked so" 'grep -q "^(found)  .*born before" "$t/att"'
    check "attach: those allocated since come with their call site, from the probes" 'grep -q "^table_put  .*born [0-9]" "$t/att"'
    # each made since is by the function that made it: not the one over it, nor none (on arm64 the caller is in
    # a register and not on the stack, and was read from there)
    sed -n '/^# text /,$p' "$t/att" | grep -E '^[^ #].*  .*born [0-9]' | grep -v '^(found)' | sed 's/  .*//' | sort > "$t/since"
    check "attach: by the function that called malloc, of the toy's own (made since: $(uniq -c "$t/since" | sort -rn | head -4 | tr -s ' ' | tr '\n' ';'))" \
        '[ "$(grep -cxE "table_put|list_push" "$t/since")" -gt 50 ] && ! grep -qvxE "table_put|list_push" "$t/since"'
    check "attach: no event lost" 'grep -q " 0 events lost" "$t/atterr"'
    check "attach: the program goes on after (it is not ours to end)" 'kill -0 "$running"'
    # one in the foreground of a terminal stays there: its shell never hears that it stood still
    if command -v python3 > /dev/null; then
        out=$(timeout 300 python3 tests/foreground.py "$att" "$toy" $(command -v bash) $(command -v zsh) 2>&1)
        rc=$?
        check "attach: a program in front of its terminal stays there, also if heappopotamus is killed as it holds it (exit $rc: $(echo "$out" | tr '\n' ';' | cut -c1-600))" '[ "$rc" = 0 ]'
    else
        skip "attach: a program in front of its terminal (no python3)"
    fi
    # by type, the lines of one object that is chosen, of a program that ran before
    if command -v python3 > /dev/null && ${CC:-cc} -g -O1 tests/chosen.c -o "$t/chosen" 2> "$t/chosen.err" &&
        ${CC:-cc} -g -O1 tests/chosen_far.c -o "$t/chosen_far" 2>> "$t/chosen.err"; then
        out=$(python3 tests/chosen.py "$att" --attached "$t/chosen" 2>&1)
        check "attach: c by type: a chosen object's lines, to what it leads to and from who holds it, as they are now ($out)" '[ -z "$out" ]'
        out=$(python3 tests/chosen_far.py "$att" --attached "$t/chosen_far" 2>&1)
        check "attach: c by type: its line ends at the thousand its other end is in, also after others were freed ($out)" '[ -z "$out" ]'
    else
        skip "attach: a chosen object's lines (no python3, or no compiler: $(head -1 "$t/chosen.err" 2> /dev/null))"
    fi
    # many threads at once: nothing of one's call in another's, every block with its own size and place
    if ${CC:-cc} -O1 -g -fno-omit-frame-pointer -o "$t/threads" toys/threads.c -lpthread 2> "$t/threads.log"; then
        "$t/threads" &
        many=$!
        sleep 0.5
        (sleep 4; kill -USR1 "$many") &
        "$att" index --after 7000 --texts --pid "$many" > "$t/manyidx" 2> "$t/manyerr"
        kinds=$(for kind in by_malloc by_calloc by_realloc by_memalign by_posix gone; do
            printf '%s %s ' "$kind" "$(awk -F"$tab" '$1 == "n" && $4 == "chunk"' "$t/manyidx" | grep -c "$kind")"
        done)
        check "attach: eight threads that allocate at once, each block by who made it ($kinds; $(tail -1 "$t/manyerr" | cut -c1-200))" \
            '[ "$kinds" = "by_malloc 800 by_calloc 800 by_realloc 800 by_memalign 800 by_posix 800 gone 0 " ]'
        check "attach: and the program goes on" 'kill -0 "$many"'
        kill "$many" 2> /dev/null
    else
        skip "attach: many threads (toys/threads.c could not be built: $(head -1 "$t/threads.log"))"
    fi
    # attached while threads allocate as fast as they can: the ring is read from the first probe on (toys/fast.c). 24 of
    # them leave the ring's reader standing in line for a processor. On x86-64 that is still enough for it; on arm64 it was not
    # (GitHub's four processors, 9,546,287 lost), so there one processor is left to it: if events are lost then, it is too slow
    if ${CC:-cc} -O1 -g -o "$t/fast" toys/fast.c -lpthread 2> "$t/fast.log"; then
        many=24
        [ "$(uname -m)" = x86_64 ] || many=$(($(getconf _NPROCESSORS_ONLN) - 1))
        [ "$many" -gt 0 ] || many=1
        "$t/fast" "$many" &
        fast=$!
        sleep 1
        out=$(timeout 60 "$att" index --after 500 --pid "$fast" 2>&1 > /dev/null | tail -2 | tr '\n' ' ')
        check "attach: $many threads that do nothing but allocate, and no event is lost ($out)" 'echo "$out" | grep -q " 0 events lost"'
        kill "$fast" 2> /dev/null
    else
        skip "attach: at full speed (toys/fast.c could not be built: $(head -1 "$t/fast.log"))"
    fi
    # a heap over 1 GB, of which next to nothing is touched, is read whole
    printf '#include <stdlib.h>\n#include <sys/prctl.h>\n#include <unistd.h>\nstruct Block { struct Block *next; char rest[99992]; } *all;\nint main(void) { prctl(PR_SET_THP_DISABLE, 1, 0, 0, 0); for (int i = 0; i < 11300; i++) { if (i == 11000) sleep(2); struct Block *b = malloc(sizeof(*b)); b->next = all; all = b; if (i > 11000) usleep(10000); } sleep(60); }\n' > "$t/big_heap.c"
    if ${CC:-cc} -O1 -g -o "$t/big_heap" "$t/big_heap.c" 2> /dev/null; then
        for grain in address type; do
            "$t/big_heap" &
            big=$!
            sleep 1
            {
                msg open "$big$tab$grain"
                for after in 1 4; do
                    sleep $after
                    msg refresh "$nl$(printf '0\t0\t30000\t30000\t9\t\t150')"
                done
                msg index-delta 0
            } | "$att" serve 2> /dev/null | tr -d '\0' | grep -aE "^n$tab(\.|type/Block/[^$tab]*)$tab" | cut -f8 > "$t/big_top"
            # (by type the top says what is in memory, next to nothing; the type's row has them all)
            check "attach: a heap over 1 GB is on the map, and none of it left out (by $grain: $(tr '\n' ';' < "$t/big_top"))" \
                'grep -qE "^big_heap .*  1[01][0-9][0-9] MB, 11[0-9]{3} chunks$|^Block  x11,[0-9]{3}  1\.[01] GB$" "$t/big_top" && ! grep -q "left out" "$t/big_top"'
            kill "$big" 2> /dev/null
        done
    fi
    # a heap that can't be walked just then, as a thread is in the middle of malloc: a moment later it can
    if ${CC:-cc} -O1 -g -o "$t/torn" tests/torn.c 2> "$t/torn.log"; then
        "$t/torn" > /dev/null &
        torn=$!
        sleep 0.5
        for i in 1 2 3 4 5 6 7 8; do
            "$att" index --after 50 --pid "$torn" 2> /dev/null | grep "^n$tab\.$tab" | cut -f8
        done > "$t/torn_tops"
        check "attach: a heap caught in the middle of malloc is walked again ($(sort "$t/torn_tops" | uniq -c | tr -s ' \n' ' ;'))" \
            '[ "$(grep -c "50[0-9] chunks" "$t/torn_tops")" = 8 ] && ! grep -q "left out" "$t/torn_tops"'
        kill "$torn" 2> /dev/null
    else
        unbuilt "$t/torn.log" "attach: a heap caught in the middle of malloc"
    fi
    # what it says of a program with no malloc to tap, whose heap each look reads: not that there was nothing
    [ -x "$t/toy-go" ] || ! command -v go > /dev/null || (cd toys/go && GOFLAGS= go build -o "$t/toy-go" toy.go) 2> /dev/null # (the part `go`'s)
    for prog in "$toy" "$t/toy-go"; do
        [ -x "$prog" ] || continue
        "$prog" > /dev/null 2>&1 &
        going=$!
        sleep 0.5
        out=$({ msg open "$going"; msg refresh ""; } | "$att" serve 2> /dev/null | tr -d '\0' | grep -ao "attached to .*" | head -1 | cut -c1-120)
        case $prog in
            "$toy") said="malloc's heap had \*\*[1-9]" ;;
            *) said=", a Go program: it has no malloc to tap" ;;
        esac
        check "attach: it says whose heap was walked, of $(basename "$prog") ($out)" 'echo "$out" | grep -q "$said"'
        kill "$going" 2> /dev/null
    done
    # what the program maps itself: of a program that does so after it is attached to
    printf '#include <sys/mman.h>\n#include <unistd.h>\nvolatile char *last;\n__attribute__((noinline)) void pool_new(void) { char *p = mmap(0, 768 << 10, 3, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0); *p = 1; last = p; }\nint main(void) { sleep(1); for (int i = 0; i < 300; i++) { usleep(200000); if (i < 3) pool_new(); } }\n' > "$t/maps.c"
    if ${CC:-cc} -O1 -g -fno-omit-frame-pointer -D_GNU_SOURCE -o "$t/maps" "$t/maps.c" 2> /dev/null; then
        "$t/maps" &
        mapping=$!
        "$att" index --after 3000 --pid "$mapping" > "$t/mapsidx" 2> /dev/null
        check "attach: the program's own mappings too (mmap, probed: $(grep -o "mapped by .*" "$t/mapsidx" | tr '\n' ';'))" 'grep -q "${tab}mapped by pool_new" "$t/mapsidx"'
        kill "$mapping" 2> /dev/null
    fi
    # halted, as one opened with the tap is. (The program is the part `halt`'s, which may be left out here or run on another machine)
    [ -x "$t/cache" ] || ${CC:-cc} -std=c11 -D_GNU_SOURCE -g -O1 -fno-omit-frame-pointer -fno-optimize-sibling-calls -pthread toys/cache.c -o "$t/cache" 2> "$t/cache.err"
    [ -x "$t/twice" ] || ${CC:-cc} -std=c11 -D_GNU_SOURCE -g -O1 -w -fno-omit-frame-pointer -pthread tests/again.c -o "$t/twice" 2> "$t/twice.err"
    if [ "$(printf '5.17\n%s\n' "$(uname -r)" | sort -V | head -1)" != 5.17 ]; then
        skip "attach: halted at what happens in memory (needs Linux 5.17)"
    elif command -v python3 > /dev/null && [ -x "$t/cache" ] && [ -x "$t/twice" ]; then
        out=$(timeout -s INT 400 python3 tests/halts.py "$att" "$t/cache" attached 2>&1 || echo "it ended with $?")
        check "attach: halted at what happens in memory, too ($out)" '[ -z "$out" ]'
        if command -v gdb > /dev/null; then
            out=$(timeout -s INT 200 python3 tests/gdb.py "$att" "$t/cache" - - - cannot attached_to 2>&1 || echo " it ended with $?")
            check "attach: no debugger is let into a program attached to, asked or not; and the rights to attach aren't taken for gdb's ($out)" '[ -z "$out" ]'
        else
            skip "attach: that no debugger is let in (no gdb)"
        fi
        out=$(timeout -s INT 120 python3 tests/again.py "$att" "$t/twice" attached 2>&1 || echo " it ended with $?")
        check "attach: what is freed twice is met, and what the C library enters again is one call ($out)" '[ -z "$out" ]'
        # (at a line of its code: -O2 without frame pointers, where the kernel alone doesn't find who called)
        if ${CC:-cc} -g -O1 -fPIC -shared "$PWD/toys/halt_lines_lib.c" -o "$t/att_lines.so" 2> "$t/att_lines.err" &&
            ${CXX:-c++} -g -std=c++17 -w -O2 -fomit-frame-pointer "$PWD/toys/halt_lines.cc" -o "$t/att_lines" -ldl 2>> "$t/att_lines.err"; then
            out=$(timeout -s INT 200 python3 tests/halt_lines.py "$att" "$t/att_lines" "$PWD/toys/halt_lines.cc" "$t/att_lines.so" "$PWD/toys/halt_lines_lib.c" attached 2>&1 || echo " it ended with $?")
            check "attach: halted at a line, also through functions without frame pointers ($out)" '[ -z "$out" ]'
        else
            skip "attach: halted at a line (no C++ compiler for it: $(tail -1 "$t/att_lines.err"))"
        fi
    else
        skip "attach: halted at what happens in memory (no python3, or no compiler)"
    fi
    # what a box is in the source, and the boxes of a line, of programs that ran before
    if command -v python3 > /dev/null && ${CXX:-c++} -g -std=c++17 -w -O2 "$PWD/tests/code_from.cc" -o "$t/links_from" 2> "$t/links.err" &&
        ${CXX:-c++} -s -std=c++17 -w -O2 "$PWD/tests/code_from.cc" -o "$t/links_plain" 2>> "$t/links.err"; then
        out=$(timeout -s INT 120 python3 tests/links.py "$att" "$t/links_from" "$PWD/tests/code_from.cc" "$t/links_plain" attached 2>&1)
        check "attach: what a box is in the source, and the boxes of a line ($out)" '[ -z "$out" ]'
    else
        skip "attach: what a box is in the source (no python3, or no C++ compiler)"
    fi
    if command -v python3 > /dev/null && ${CXX:-c++} -g -O1 -std=c++17 -w "$PWD/tests/turnover.cc" -o "$t/turned" -lpthread 2> "$t/turned.err"; then
        out=$(timeout -s INT 60 python3 tests/turnover.py "$att" "$t/turned" "$PWD/tests/turnover.cc" 2>&1)
        check "attach: c++ by type: objects that are replaced all the time, and the line that they come from ($out)" '[ -z "$out" ]'
    else
        skip "attach: c++ by type: objects that are replaced all the time (no python3, or no C++ compiler)"
    fi
    # other allocators: started with probes on theirs, as their specs say (the toy, its malloc taken over)
    for lib in "${HEAPPOPOTAMUS_TEST_MIMALLOC:-}" "${HEAPPOPOTAMUS_TEST_JEMALLOC:-}"; do
        [ -n "$lib" ] && [ -f "$lib" ] || continue
        name=$(basename "$lib" | sed 's/^lib\([a-z]*\).*/\1/')
        LD_PRELOAD="$lib" "$att" index --after 1500 "$toy" > "$t/$name" 2> "$t/$name.err"
        got=$(awk -F"$tab" '$1 == "n" && $4 == "chunk" && $3 ~ /^alloc-'"$name"'\//' "$t/$name" | wc -l)
        check "$name: started with probes on it, its chunks in a region of their own, with call sites (got $got)" \
            'grep -q "started with probes (glibc.s malloc, $name)" "$t/$name.err" && [ "$got" -gt 5000 ] && grep -q "${tab}list_push$" "$t/$name"'
    done
else
    # (told which build has the rights, and it has not: nothing would be tried, and nobody would see it)
    [ -z "${HEAP_ATTACH:-}" ] || check "attach: $HEAP_ATTACH has the rights to" false
fi
if ! getcap "$hp" 2>/dev/null | grep -q cap_bpf; then
    "$hp" index --pid "$running" > /dev/null 2> "$t/atterr"
    check "attach: without the privileges, it says what to do, and what needs none" \
        'grep -q "just caps.*starts itself needs none" "$t/atterr"'
    [ -n "${HEAP_ATTACH:-}" ] || skip "attaching for real: run \`just caps\` first"
fi
kill "$running" 2>/dev/null

# ---- in a lopan window ----
section=window
if [ -n "${LOPAN_APP:-}" ] && [ -x "$LOPAN_APP" ]; then
    mkdir -p "$t/config/lopan"
    trace=
    chunk=$(field n | awk -F"$tab" '$4 == "chunk" && $8 == "list_push"' | sed -n 100p | cut -f2)
    bucket=$(field n | awk -F"$tab" -v id="$chunk" '$2 == id { print $3 }')
    win() {
        XDG_CONFIG_HOME="$t/config" HEAPPOPOTAMUS_TRACE="$trace" \
            "$LOPAN_APP" "$toy" --with "$(realpath "$hp")" --grain address --size 1200x800 --script "$1" 2>/dev/null || true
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
    trace="$t/trace"
    out=$(win "goto $bucket; refresh; goto $chunk; zoom 2; refresh; print")
    asked=$(awk -F"$tab" '$3 == "files"' "$t/trace" | grep -cF "$bucket")
    check "lopan: zoomed in to read, the window asks not for that bucket's text: it came with the delta (asked $asked)" \
        '[ "$asked" = 0 ] && grep -q "${tab}index-delta${tab}" "$t/trace" && [ "$(echo "$out" | tail -1)" = "$chunk" ]'
    check "lopan: and texts are asked for together (files), never one by one" \
        '! cut -f3 "$t/trace" | grep -qxE "text|file|paint|hunks|changed|view|news|index"'
    # paused (space), what the view opens is still found: the chunks of a bucket gone to, as they were
    trace="$t/ptrace"
    out=$(win "fit; refresh; key space; goto $bucket; refresh; sh sleep 1; refresh; goto $chunk; print; key space; refresh")
    check "lopan: paused, going to a bucket still finds its chunks; told so in refresh's flags" \
        '[ "$(echo "$out" | tail -1)" = "$chunk" ] && grep -q paused "$t/ptrace"'
    trace=
    # kinds of change: the program, after a look at it running, is lit with one (its most telling child's)
    out=$(win "fit; refresh; sh sleep 1.5; refresh; goto .; state")
    lit=$(echo "$out" | sed -n "s/^sel_change //p")
    if echo "$out" | grep -q "^sel_change\|^sel_box"; then
        check "lopan: after a look, the program is lit with a kind of change (got: $lit)" \
            'echo "$lit" | grep -qxE "new|removed|written|busy|grew|shrank"'
    fi
    # the legend: a row for each kind of change lit lately (what each means, from heappopotamus, on hover)
    out=$(win "fit; refresh; sh sleep 1.5; refresh; sh sleep 1; refresh; state")
    if echo "$out" | grep -q "^legend "; then
        rows=$(echo "$out" | sed -n "s/^legend \([0-9]*\)$/\1/p")
        check "lopan: a legend of the kinds of change lit ($rows rows)" '[ "$rows" -ge 1 ]'
    fi
    # the stats panel: rows, a chart filling, and a row that is a way to its region (opened: lopan's
    # card starts folded, and a folded card has no rows to click)
    out=$(win "set stats open; fit; refresh; sh sleep 2; refresh; state")
    if echo "$out" | grep -q "^stats "; then
        rows=$(echo "$out" | sed -n "s/^stats \([0-9]*\)$/\1/p")
        check "lopan: the stats panel has the heap's rows and the regions' ($rows)" '[ "$rows" -ge 5 ]'
        at=$(echo "$out" | sed -n "s/^stat_row //p")
        out=$(win "set stats open; fit; refresh; sh sleep 1; refresh; click $at; print")
        check "lopan: a row is a way to its place (the first: the program)" '[ "$(echo "$out" | tail -1)" = "." ]'
    else
        skip "lopan: this lopan has no stats panel"
    fi
    # a bucket opened by the view is shown, not changed: the follow log does not fill with its chunks
    out=$(win "type f; goto $bucket; refresh; state")
    feed=$(echo "$out" | sed -n "s/^feed \([0-9]*\)$/\1/p")
    check "lopan: chunks that only came into sight are no change to follow (log: $feed)" '[ "$feed" -lt 10 ]'
else
    skip "lopan: the map in a window (LOPAN_APP=path/to/lopan-app)"
fi

section=end
spent="how long, in seconds, by section: $(awk -F"$tab" '{ s[$2] += $1; all += $1 } END { for (k in s) printf "%s %d, ", k, s[k]; print "all " all }' "$t/times")"
echo "$spent"
# (a note on the run: that can be read without the log)
longest=$(sort -rn "$t/times" | head -8 | awk -F"$tab" '{ gsub(/%/, "%25", $3); printf "%s %d %s: %s", (NR == 1 ? ":" : ";"), $1, $2, substr($3, 1, 70) }')
[ -z "${GITHUB_ACTIONS:-}" ] || echo "::notice title=$(uname -m)::$spent. The longest checks$longest"
[ -z "${GITHUB_ACTIONS:-}" ] || echo "::notice title=not checked on $(uname -m)::$(echo "${left_out:-nothing left out}" | tr '\n' ' ' | sed 's/%/%25/g')"
sort -rn "$t/times" | head -40 | cut -c1-150 | sed 's/^/  /'
echo "$((checks - fails)) of $checks passed${skipped:+; not checked: $skipped}"
[ "$fails" = 0 ] || echo "failed:$failed"
[ "$fails" = 0 ]
