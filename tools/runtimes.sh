#!/bin/sh
# runtimes.sh: the suite with the languages that are not in the dev shell: GHC, OCaml, a JDK, PHP, Erlang and Rust, and
# clang's own C++ library, from the flake's nixpkgs. Without one of them its checks are skipped, and the suite passes all
# the same; here that is a failure, so that what a release says of them has been tried. CI's job `runtimes`:
#
#   nix develop -c sh tools/runtimes.sh
set -eu
cd "$(dirname "$0")/.."

said=$(mktemp)
trap 'rm -f "$said"' EXIT
# a step's own words, if it fails: on GitHub a note on the run, as anybody can read those and not the log
step() {
    "$@" > "$said" 2>&1 && return
    cat "$said"
    [ -z "${GITHUB_ACTIONS:-}" ] || echo "::error title=$* ($(uname -m))::$(tail -c 1500 "$said" | sed 's/%/%25/g' | awk '{ printf "%s%%0A", $0 }')"
    exit 1
}

# (and nixpkgs' gcc: OCaml links with the first `gcc` there is, and a program linked by the system's, against an
# older C library, can't load the tap)
if [ "${1:-}" != inside ]; then
    for name in gcc ghc ocaml jdk21_headless php erlang rustc llvmPackages.libcxx llvmPackages.libcxx.dev; do
        step nix build --no-link --inputs-from . "nixpkgs#$name"
    done
    libcxx=$(nix build --no-link --print-out-paths --inputs-from . nixpkgs#llvmPackages.libcxx.out)
    headers=$(nix build --no-link --print-out-paths --inputs-from . nixpkgs#llvmPackages.libcxx.dev)
    # (what clang++ of the dev shell wants to find it, for tests/run.sh)
    export LIBCXX="-nostdinc++ -isystem $headers/include/c++/v1 -L$libcxx/lib -Wl,-rpath,$libcxx/lib"
    exec nix shell --inputs-from . nixpkgs#gcc nixpkgs#ghc nixpkgs#ocaml nixpkgs#jdk21_headless nixpkgs#php nixpkgs#erlang nixpkgs#rustc \
        --command sh tools/runtimes.sh inside
fi

unset JAVA_HOME # (GitHub has a JDK of its own there, an older one, and the tests would take that)
for tool in ghc ocamlopt javac php erl rustc; do
    step command -v $tool
done
step just build
step just toy-hs
step just toy-ml

status=0
{ sh tests/run.sh dist || echo "the suite failed"; } | tee "$said"
grep -qx "the suite failed" "$said" && status=1

for language in ghc ocaml jvm php erlang rust libc++; do
    if grep "^skip  $language[:,]" "$said"; then
        echo "FAIL  $language was to be tried here, and was skipped"
        [ -z "${GITHUB_ACTIONS:-}" ] || echo "::error title=$language skipped ($(uname -m))::$(grep "^skip  $language[:,]" "$said" | head -1)"
        status=1
    fi
done
exit $status
