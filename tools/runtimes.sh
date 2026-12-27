#!/bin/sh
# runtimes.sh: the suite with the languages that are not in the dev shell: GHC, OCaml, a JDK, PHP and Erlang,
# from the flake's nixpkgs. Without one of them its checks are skipped, and the suite passes all the same; here
# that is a failure, so that what a release says of the five has been tried. CI's job `runtimes`:
#
#   nix develop -c sh tools/runtimes.sh
set -eu
cd "$(dirname "$0")/.."

# (and nixpkgs' gcc: OCaml links with the first `gcc` there is, and a program linked by the system's, against an
# older C library, can't load the tap)
if [ "${1:-}" != inside ]; then
    exec nix shell --inputs-from . nixpkgs#gcc nixpkgs#ghc nixpkgs#ocaml nixpkgs#jdk21_headless nixpkgs#php nixpkgs#erlang \
        --command sh tools/runtimes.sh inside
fi

just build
just toy-hs
just toy-ml

said=$(mktemp)
trap 'rm -f "$said"' EXIT
status=0
{ sh tests/run.sh dist || echo "the suite failed"; } | tee "$said"
grep -qx "the suite failed" "$said" && status=1

for language in ghc ocaml jvm php erlang; do
    if grep "^skip  $language[:,]" "$said"; then
        echo "FAIL  $language was to be tried here, and was skipped"
        status=1
    fi
done
exit $status
