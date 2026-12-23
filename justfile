cc     := env_var_or_default("CC", "clang")
# the version, in one place: VERSION
version := `cat VERSION`
warn   := "-std=c11 -Wall -Wextra -Wshadow -Wno-unused-function -Isrc -Idist -DHEAP_VERSION=\\\"" + version + "\\\""
# the probes are compiled for the BPF machine: clang (unwrapped under nix), with libbpf's and the kernel's headers
bpfcc    := env_var_or_default("BPF_CC", "clang")
bpfflags := env_var_or_default("BPF_CFLAGS", "")
bpfarch  := if arch() == "aarch64" { "arm64" } else { "x86" }

# lopan's base and OS layer (copied from lopan: keep them as they are there)
base   := "src/base_arena.c src/base_string.c src/base_hash.c src/base_intern.c src/base_sort.c src/os_posix.c"
srcs   := base + " src/heap_proc.c src/heap_model.c src/heap_walk.c src/heap_alloc.c src/heap_runtime.c src/heap_bpf.c src/heap_map.c src/heap_serve.c src/main.c"
libs   := "-lm -lpthread $(pkg-config --libs libbpf)"

# list recipes
default:
    @just --list

# optimized build -> dist/heappopotamus, dist/libheappopotamus.so, dist/toy
build: (tap "-O2 -g") toy bpf
    {{cc}} {{warn}} -O2 -g {{srcs}} {{libs}} -o dist/heappopotamus

# the probes for attaching to a running program (src/heap_bpf.bpf.c), as a C array -> dist/heap_bpf_o.h;
# and the built-in allocator specs (allocators/*.spec), one after another -> dist/allocators_txt.h
bpf:
    mkdir -p dist
    {{bpfcc}} -target bpf -D__TARGET_ARCH_{{bpfarch}} -O2 -g -Wall {{bpfflags}} -c src/heap_bpf.bpf.c -o dist/heap_bpf.o
    {{cc}} -O1 tools/embed.c -o dist/embed
    ./dist/embed dist/heap_bpf.o heap_bpf_o > dist/heap_bpf_o.h
    cat allocators/*.spec > dist/allocators.txt
    ./dist/embed dist/allocators.txt allocators_txt > dist/allocators_txt.h

# let heappopotamus attach to running programs: eBPF and reading another process's memory need these
# (asks for your password; again after every build, which writes a new binary)
caps:
    sudo setcap cap_bpf,cap_perfmon,cap_sys_ptrace+ep dist/heappopotamus
    getcap dist/heappopotamus

# the tap, loaded into the program with LD_PRELOAD -> dist/libheappopotamus.so
tap flags="-O2 -g":
    mkdir -p dist
    {{cc}} {{warn}} {{flags}} -fPIC -shared -fvisibility=hidden src/tap.c -lpthread -o dist/libheappopotamus.so

# the program to look at, built so its functions have names -> dist/toy
toy:
    mkdir -p dist
    {{cc}} -std=c11 -D_GNU_SOURCE -O1 -g -fno-omit-frame-pointer toys/toy.c -lpthread -o dist/toy

# a Haskell program to look at, if GHC is there (the tests use it when it is built) -> dist/toy-hs
toy-hs ghc="ghc":
    mkdir -p dist/hs
    {{ghc}} -O -threaded -rtsopts -outputdir dist/hs -o dist/toy-hs toys/hs/Toy.hs

# -O0 + AddressSanitizer/UBSan for heappopotamus itself (the tap stays plain: it lives in another program)
debug: (tap "-O0 -g") toy bpf
    {{cc}} {{warn}} -g -O0 -fsanitize=address,undefined -fno-omit-frame-pointer {{srcs}} {{libs}} -o dist/heappopotamus

# end to end: the toy's map, and the protocol as lopan speaks it
test: debug
    sh tests/run.sh dist

# the C code formatted as .clang-format says
fmt:
    git ls-files '*.c' '*.h' | xargs clang-format -i

# what CI checks: nothing that fmt would change
fmt-check:
    git ls-files '*.c' '*.h' | xargs clang-format --dry-run -Werror

# the toy's map, as lopan's index, on stdout
index *args: build
    ./dist/heappopotamus index {{args}} dist/toy

# the toy in a lopan window (lopan on PATH, or LOPAN=path/to/lopan); the settings it needs are in README.md
run prog="dist/toy": build
    ${LOPAN:-lopan} "heap:$(realpath {{prog}})"

clean:
    rm -rf dist
