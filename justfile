cc     := env_var_or_default("CC", "clang")
# the version, in one place: VERSION
version := `cat VERSION`
warn   := "-std=c11 -Wall -Wextra -Wshadow -Wno-unused-function -Isrc -DHEAP_VERSION=\\\"" + version + "\\\""

# lopan's base and OS layer (copied from lopan: keep them as they are there)
base   := "src/base_arena.c src/base_string.c src/base_hash.c src/base_intern.c src/base_sort.c src/os_posix.c"
srcs   := base + " src/heap_proc.c src/heap_model.c src/heap_map.c src/heap_serve.c src/main.c"

# list recipes
default:
    @just --list

# optimized build -> dist/heappopotamus, dist/libheappopotamus.so, dist/toy
build: (tap "-O2 -g") toy
    mkdir -p dist
    {{cc}} {{warn}} -O2 -g {{srcs}} -lm -lpthread -o dist/heappopotamus

# the tap, loaded into the program with LD_PRELOAD -> dist/libheappopotamus.so
tap flags="-O2 -g":
    mkdir -p dist
    {{cc}} {{warn}} {{flags}} -fPIC -shared -fvisibility=hidden src/tap.c -lpthread -o dist/libheappopotamus.so

# the program to look at, built so its functions have names -> dist/toy
toy:
    mkdir -p dist
    {{cc}} -std=c11 -D_GNU_SOURCE -O1 -g -fno-omit-frame-pointer toys/toy.c -lpthread -o dist/toy

# -O0 + AddressSanitizer/UBSan for heappopotamus itself (the tap stays plain: it lives in another program)
debug: (tap "-O0 -g") toy
    mkdir -p dist
    {{cc}} {{warn}} -g -O0 -fsanitize=address,undefined -fno-omit-frame-pointer {{srcs}} -lm -lpthread -o dist/heappopotamus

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
