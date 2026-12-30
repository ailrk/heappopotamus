cc     := env_var_or_default("CC", "clang")
# the version, in one place: VERSION; between releases with the commit
version := `sh tools/version.sh`
warn   := "-std=c11 -Wall -Wextra -Wshadow -Wno-unused-function -Isrc -Idist -DHEAP_VERSION=\\\"" + version + "\\\""
# the probes are compiled for the BPF machine: clang (unwrapped under nix), with libbpf's and the kernel's headers
bpfcc    := env_var_or_default("BPF_CC", "clang")
bpfflags := env_var_or_default("BPF_CFLAGS", "")
bpfarch  := if arch() == "aarch64" { "arm64" } else { "x86" }
# and what differs by the machine for them, and for the tap (the rest asks src/arch.h)
bpfhead  := if arch() == "aarch64" { "src/arch_arm64.bpf.h" } else { "src/arch_x86_64.bpf.h" }
taphead  := if arch() == "aarch64" { "arch_arm64.tap.h" } else { "arch_x86_64.tap.h" }

# lopan's base and OS layer (copied from lopan: keep them as they are there)
base   := "src/base_arena.c src/base_string.c src/base_hash.c src/base_sort.c src/os_posix.c"
# what differs by the machine: every machine's file, on every machine (src/arch.h)
archs  := "src/arch.c src/arch_x86_64.c src/arch_arm64.c"
# a file a line: two who add one each don't meet
srcs   := base + " " + archs + " \
           src/heap_proc.c \
           src/heap_hold.c \
           src/heap_model.c \
           src/heap_walk.c \
           src/heap_when.c \
           src/heap_halts.c \
           src/heap_alloc.c \
           src/heap_out.c \
           src/heap_names.c \
           src/heap_runtime.c \
           src/heap_helper.c \
           src/heap_halt.c \
           src/heap_gdb.c \
           src/heap_folders.c \
           src/heap_running.c \
           src/heap_bpf.c \
           src/heap_lines.c \
           src/heap_unwind.c src/heap_callers.c \
           src/heap_elf.c \
           src/heap_dwarf.c \
           src/heap_dwarf_read.c \
           src/heap_dwarf_types.c \
           src/heap_dwarf_find.c \
           src/heap_dwarf_pick.c \
           src/heap_dwarf_say.c \
           src/heap_lang.c \
           src/heap_dwarf_heap.c \
           src/heap_dwarf_census.c \
           src/heap_dwarf_makers.c \
           src/heap_dwarf_short.c \
           src/heap_dwarf_places.c \
           src/heap_look.c \
           src/heap_source.c \
           src/heap_same.c \
           src/heap_objects.c \
           src/heap_chosen.c \
           src/heap_code.c \
           src/heap_links.c \
           src/heap_shape.c \
           src/heap_whose.c \
           src/heap_order.c \
           src/heap_copies.c \
           src/heap_held.c \
           src/heap_spread.c \
           src/heap_memory.c \
           src/heap_search.c \
           src/heap_groups.c \
           src/heap_text.c \
           src/heap_flow.c \
           src/heap_shown.c \
           src/heap_layers.c \
           src/heap_map.c \
           src/heap_types.c \
           src/heap_pen.c \
           src/heap_page.c \
           src/heap_page_write.c \
           src/heap_page_source.c \
           src/heap_page_read.c \
           src/heap_page_panel.c \
           src/heap_page_values.c \
           src/heap_page_types.c \
           src/heap_page_object.c \
           src/heap_page_search.c \
           src/heap_serve.c \
           src/main.c"
libs   := "-lm -lpthread -lz -lzstd $(pkg-config --libs libbpf)"
# what the plugins need of the link, whatever the libraries are (package gives its own): the program's
# functions exported for them to call (Proc_*, Rt_*, Str8*...), and dlopen
plugins := "-rdynamic -ldl"

# list recipes
default:
    @just --list

# optimized build -> dist/heappopotamus, dist/libheappopotamus.so, dist/runtimes/*.so, dist/toy
build: (tap "-O2 -g") toy bpf (runtimes "-O2 -g")
    {{cc}} {{warn}} -O2 -g {{srcs}} {{plugins}} {{libs}} -o dist/heappopotamus

# the runtimes, a plugin each (runtimes/NAME.c) -> dist/runtimes/NAME.so; loaded when a program needs one
runtimes flags="-O2 -g":
    mkdir -p dist/runtimes
    for f in runtimes/*.c; do just cc={{cc}} out=dist/runtimes runtime "$f" "{{flags}}" || exit 1; done
    for d in languages/*/; do just cc={{cc}} out=dist/runtimes language "$d" "{{flags}}" || exit 1; done

out := "~/.config/heappopotamus/runtimes"
# one runtime's plugin, yours too (FILE.c defines a Runtime and HEAP_RUNTIME_EXPORTs it: src/heap_rt.h)
# -> ~/.config/heappopotamus/runtimes/NAME.so, where heappopotamus finds it (out=DIR: there instead)
runtime file flags="-O2 -g":
    mkdir -p {{out}}
    {{cc}} {{warn}} {{flags}} -fPIC -shared -fvisibility=hidden -I{{justfile_directory()}}/src {{file}} -o {{out}}/$(basename {{file}} .c).so

# one language's library, a plugin of all the C files in a folder (languages/NAME, src/heap_lang.h) -> lang/NAME.so, beside the runtimes
language folder flags="-O2 -g":
    mkdir -p {{out}}/lang
    {{cc}} {{warn}} {{flags}} -fPIC -shared -fvisibility=hidden -I{{justfile_directory()}}/src {{folder}}/*.c -o {{out}}/lang/$(basename {{folder}}).so

# the probes for attaching to a running program (src/heap_bpf.bpf.c), as a C array -> dist/heap_bpf_o.h;
# and the built-in allocator specs (allocators/*.spec), one after another -> dist/allocators_txt.h; and what gdb is given -> dist/heap_gdb_gdb.h
bpf:
    mkdir -p dist
    {{bpfcc}} -target bpf -D__TARGET_ARCH_{{bpfarch}} -DARCH_HEAD='"{{bpfhead}}"' -I. -O2 -g -Wall -Werror=frame-larger-than -Wframe-larger-than=56 {{bpfflags}} -c src/heap_bpf.bpf.c -o dist/heap_bpf.o
    {{bpfcc}} -target bpf -D__TARGET_ARCH_{{bpfarch}} -DARCH_HEAD='"{{bpfhead}}"' -I. -O2 -g -Wall -Werror=frame-larger-than -Wframe-larger-than=56 {{bpfflags}} -DWAITS -c src/heap_bpf.bpf.c -o dist/heap_bpf_waits.o
    {{cc}} -O1 tools/embed.c -o dist/embed
    ./dist/embed dist/heap_bpf.o heap_bpf_o > dist/heap_bpf_o.h
    ./dist/embed dist/heap_bpf_waits.o heap_bpf_waits_o > dist/heap_bpf_waits_o.h
    cat allocators/*.spec > dist/allocators.txt
    ./dist/embed dist/allocators.txt allocators_txt > dist/allocators_txt.h
    ./dist/embed src/heap_gdb.gdb heap_gdb_gdb > dist/heap_gdb_gdb.h

# let heappopotamus attach to running programs: eBPF and reading another process's memory need these
# (asks for your password; again after every build, which writes a new binary)
caps:
    sudo setcap cap_bpf,cap_perfmon,cap_sys_ptrace+ep dist/heappopotamus
    getcap dist/heappopotamus

# the tap, loaded into the program with LD_PRELOAD -> dist/libheappopotamus.so. It says no place to look for libraries, as
# nix's linker would have it: it takes the C library that the program has, never the one it was built with
tap flags="-O2 -g":
    mkdir -p dist
    NIX_DONT_SET_RPATH=1 {{cc}} {{warn}} {{flags}} -fPIC -shared -fvisibility=hidden -ftls-model=initial-exec -DARCH_TAP_HEAD='"{{taphead}}"' src/tap.c src/tap_walk.c -o dist/libheappopotamus.so

# the program to look at, built so its functions have names -> dist/toy
toy:
    mkdir -p dist
    {{cc}} -std=c11 -D_GNU_SOURCE -O1 -g -fno-omit-frame-pointer toys/toy.c -lpthread -o dist/toy
    {{cc}} -std=c11 -D_GNU_SOURCE -O1 -g -fno-omit-frame-pointer toys/still.c -o dist/toy-still
    {{cc}} -std=c11 -D_GNU_SOURCE -O1 -g -fno-omit-frame-pointer toys/shape.c -o dist/toy-shape
    {{cc}} -std=c11 -D_GNU_SOURCE -O1 -g -fno-omit-frame-pointer toys/typed.c -o dist/toy-typed

# a Haskell program to look at, if GHC is there (the tests use it when it is built) -> dist/toy-hs
toy-hs ghc="ghc":
    mkdir -p dist/hs
    {{ghc}} -O -threaded -rtsopts -outputdir dist/hs -o dist/toy-hs toys/hs/Toy.hs
    {{ghc}} -O -threaded -rtsopts -outputdir dist/hs/types -o dist/toy-hs-types toys/hs/Types.hs
    {{ghc}} -O -threaded -rtsopts -finfo-table-map -fdistinct-constructor-tables -outputdir dist/hs/map -o dist/toy-hs-types-map toys/hs/Types.hs
    {{ghc}} -O -threaded -rtsopts -XDuplicateRecordFields -itoys/hs -outputdir dist/hs/records -o dist/toy-hs-records toys/hs/Records.hs

# an OCaml 5 program to look at, if OCaml is there (the tests use it when it is built) -> dist/toy-ml
toy-ml ocamlopt="ocamlopt":
    mkdir -p dist/ml
    cp toys/ml/toy.ml toys/ml/old.ml dist/ml/
    cd dist/ml && {{ocamlopt}} -g -I +unix unix.cmxa toy.ml -o ../toy-ml
    cd dist/ml && {{ocamlopt}} -g -I +unix unix.cmxa old.ml -o ../toy-ml-old

# a Go program to look at, if Go is there -> dist/toy-go
toy-go:
    mkdir -p dist
    cd toys/go && go build -o ../../dist/toy-go toy.go

# an Erlang program to look at, if Erlang is there -> dist/erlang/toy.beam (erl -noshell -pa dist/erlang -s toy main)
toy-erl:
    mkdir -p dist/erlang
    erlc -o dist/erlang toys/erlang/toy.erl

# -O0 + AddressSanitizer/UBSan for heappopotamus itself (the tap stays plain: it lives in another program)
debug: (tap "-O0 -g") toy bpf (runtimes "-g -O0 -fsanitize=address,undefined -fno-omit-frame-pointer")
    {{cc}} {{warn}} -g -O0 -fsanitize=address,undefined -fno-omit-frame-pointer {{srcs}} {{plugins}} {{libs}} -o dist/heappopotamus

# end to end: the toy's map, and the protocol as lopan speaks it. dist/ is left as `just build` makes
# it, passed or failed: what is looked at from there is never the sanitizers' build
# (a part of it: `ONLY="go badreads" just test`; `python3 tests/parts.py BASE` names those that the changes since BASE touch)
test: debug props search asked
    #!/bin/sh
    sh tests/run.sh dist
    status=$?
    just build > /dev/null 2>&1 || echo "dist/ is still the sanitizers' build: just build failed"
    exit $status

# what must hold of the map whatever was seen, on many made-up worlds (tests/props.c): no program is
# run. A failure says how to see it again. PROP_SCALE=20 just props: a deeper search
props flags="-g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer":
    mkdir -p dist
    {{cc}} {{warn}} -Itests {{flags}} tests/props.c $(echo "{{srcs}}" | sed 's| src/main.c||') {{plugins}} {{libs}} -o dist/props
    ./dist/props
    ./dist/props golden | diff -u tests/golden/index.txt - && echo "ok    golden: a made-up world's index is as it was (tests/golden/index.txt)"

# the search through a program's memory (src/heap_search.h), against the plain way of finding the same (tests/search.c)
search flags="-g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer" rounds="60":
    mkdir -p dist
    {{cc}} {{warn}} {{flags}} tests/search.c $(echo "{{srcs}}" | sed 's| src/main.c||') {{plugins}} {{libs}} -o dist/search
    ./dist/search made 1 {{rounds}}

# what a runtime answers by type, asked without the map (tests/asked.c): dist/asked PID beam types
asked flags="-g -O1 -fsanitize=address,undefined -fno-omit-frame-pointer":
    mkdir -p dist
    {{cc}} {{warn}} {{flags}} tests/asked.c $(echo "{{srcs}}" | sed 's| src/main.c||') {{plugins}} {{libs}} -o dist/asked

# the golden file written again, from this tree: read `git diff tests/golden` before committing it
golden:
    mkdir -p dist tests/golden
    {{cc}} {{warn}} -Itests -g -O1 tests/props.c $(echo "{{srcs}}" | sed 's| src/main.c||') {{plugins}} {{libs}} -o dist/props
    ./dist/props golden > tests/golden/index.txt

# does this tree say what REV says, byte for byte? For a change that moves code and should change nothing:
# REV is built aside (optimized, as this tree is), and both are asked the same of the toys (tests/same.py)
same rev="HEAD": build
    #!/usr/bin/env sh
    set -eu
    old=$(mktemp -d)
    trap 'rm -rf "$old"' EXIT
    git archive {{rev}} | tar -x -C "$old"
    (cd "$old" && just cc={{cc}} build > /dev/null 2>&1) || { echo "{{rev}} does not build"; exit 1; }
    bad=0
    # (each with its arguments; toy-typed has a chunk of every kind of field, the Haskell one a heap by type)
    for toy in "toy-typed many" toy-still toy toy-shape toy-hs toy-hs-types-map toy-ml toy-go; do
        set -- $toy
        [ -x dist/$1 ] || continue
        echo "$1:"
        at=$(realpath dist/$1); shift
        python3 tests/same.py "$old/dist/heappopotamus" dist/heappopotamus "$at" "$@" > "$old/said" || bad=1
        sed 's/^/  /' "$old/said"
    done
    exit $bad

# a release's tarball for this machine, built without nix as CI's ubuntu job and releases do
# (Ubuntu 24.04: tools/ubuntu-deps.sh), libbpf, libelf, zlib and zstd linked in: it needs the C library
# and no other. Makes dist/heappopotamus-VERSION-ARCH-linux.tar.gz
package:
    just libs="-lm -lpthread -l:libbpf.a -l:libelf.a -l:libz.a -l:libzstd.a" bpfflags="{{bpfflags}} -I/usr/include/$(uname -m)-linux-gnu" build
    @# (who downloads it has the C library and no more: 0.4.0's first archive wanted libelf.so.1, and did not start)
    @! ldd dist/heappopotamus | grep -v 'linux-vdso\|libc\.so\|libm\.so\|ld-linux' | grep . || { echo "dist/heappopotamus needs more than the C library"; exit 1; }
    rm -rf dist/pkg && mkdir -p dist/pkg/heappopotamus-{{version}}/bin dist/pkg/heappopotamus-{{version}}/lib
    cp dist/heappopotamus dist/pkg/heappopotamus-{{version}}/bin/
    cp dist/libheappopotamus.so dist/pkg/heappopotamus-{{version}}/lib/
    mkdir -p dist/pkg/heappopotamus-{{version}}/lib/heappopotamus/runtimes/lang dist/pkg/heappopotamus-{{version}}/include/heappopotamus
    cp dist/runtimes/*.so dist/pkg/heappopotamus-{{version}}/lib/heappopotamus/runtimes/
    cp dist/runtimes/lang/*.so dist/pkg/heappopotamus-{{version}}/lib/heappopotamus/runtimes/lang/
    cp src/*.h dist/pkg/heappopotamus-{{version}}/include/heappopotamus/
    cp README.md CHANGELOG.md LICENSE dist/pkg/heappopotamus-{{version}}/
    cp -r allocators dist/pkg/heappopotamus-{{version}}/
    mkdir -p dist/pkg/heappopotamus-{{version}}/libexec/heappopotamus
    cp helpers/* dist/pkg/heappopotamus-{{version}}/libexec/heappopotamus/
    tar -C dist/pkg -czf dist/heappopotamus-{{version}}-$(uname -m)-linux.tar.gz heappopotamus-{{version}}
    @echo dist/heappopotamus-{{version}}-$(uname -m)-linux.tar.gz

# a release: CHANGELOG.md's "Unreleased" becomes V (a new empty one above it), VERSION is V,
# committed as "V" and tagged vV. Pushing the tag (git push origin vV) makes the GitHub release
release v:
    @git diff --quiet && git diff --cached --quiet || { echo "commit or stash first"; exit 1; }
    @grep -qx '## Unreleased' CHANGELOG.md || { echo "CHANGELOG.md has no '## Unreleased'"; exit 1; }
    @! git rev-parse -q --verify "refs/tags/v{{v}}" > /dev/null || { echo "v{{v}} is tagged already"; exit 1; }
    sed -i 's/^## Unreleased$/## Unreleased\n\n## {{v}}/' CHANGELOG.md
    echo {{v}} > VERSION
    git commit -q -am "{{v}}"
    git tag -a v{{v}} -m "heappopotamus {{v}}"
    @echo "tagged v{{v}}; to publish: git push && git push origin v{{v}}"

# compile_commands.json, for a language server (clangd): every C file with the flags it is built with
# (the program's, the runtimes' plugins, the tap, the probes). Again after adding a file
compdb: bpf
    #!/bin/sh
    dir=$(pwd)
    flags='"-std=c11", "-Wall", "-Wextra", "-Wshadow", "-Wno-unused-function", "-Isrc", "-Idist", "-DHEAP_VERSION=\"{{version}}\""'
    for inc in $(pkg-config --cflags libbpf); do flags="$flags, \"$inc\""; done
    entry() { # FILE EXTRA-FLAGS (as JSON strings, each ending in a comma)
        printf '%s  { "directory": "%s", "file": "%s", "arguments": ["{{cc}}", %s %s, "-c", "%s"] }' "$sep" "$dir" "$1" "$2" "$flags" "$1"
        sep=',
    '
    }
    {
        echo '['
        sep=''
        for f in {{srcs}} tools/embed.c toys/toy.c; do entry "$f" ''; done
        for f in src/tap.c src/tap_walk.c; do entry "$f" '"-fPIC", "-fvisibility=hidden", "-DARCH_TAP_HEAD=\"{{taphead}}\"",'; done
        for f in runtimes/*.c languages/*/*.c; do entry "$f" '"-fPIC", "-fvisibility=hidden",'; done
        # the probes, as `bpf` compiles them: for the BPF machine, GNU C (no -std), their own headers
        bpf='"-target", "bpf", "-D__TARGET_ARCH_{{bpfarch}}", "-DARCH_HEAD=\"{{bpfhead}}\"", "-I.", "-O2", "-g", "-Wall"'
        for inc in {{bpfflags}}; do bpf="$bpf, \"$inc\""; done
        printf '%s  { "directory": "%s", "file": "src/heap_bpf.bpf.c", "arguments": ["{{bpfcc}}", %s, "-c", "src/heap_bpf.bpf.c"] }' "$sep" "$dir" "$bpf"
        printf '\n]\n'
    } > compile_commands.json
    echo "compile_commands.json: $(grep -c '"file"' compile_commands.json) files"

# the web page (docs/) on http://localhost:8010, for this machine only
serve port="8010":
    python3 -m http.server {{port}} --bind 127.0.0.1 --directory docs

# the C code formatted as .clang-format says
fmt:
    git ls-files -co --exclude-standard '*.c' '*.h' | xargs clang-format -i

# what CI checks: nothing that fmt would change
fmt-check:
    git ls-files -co --exclude-standard '*.c' '*.h' | xargs clang-format --dry-run -Werror

# the toy's map, as lopan's index, on stdout
index *args: build
    ./dist/heappopotamus index {{args}} dist/toy

# the toy in a lopan window (lopan on PATH, or LOPAN=path/to/lopan), read with this build
run prog="dist/toy": build
    ${LOPAN:-lopan} "$(realpath {{prog}})" --with "$(realpath dist/heappopotamus)"

clean:
    rm -rf dist
