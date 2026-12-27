#!/bin/sh
# version.sh: what this heappopotamus calls itself (heappopotamus version).
#
# The number in VERSION stands for what people can download. At its tag, and
# in an archive without git, it is said alone; between releases the commit
# stands with it, 0.4.1+a1b2c3d, so that two builds are not taken for one.
# HEAPPOPOTAMUS_VERSION, if set, is said instead: a nix build has no git, and
# flake.nix tells a release by the changelog, by nothing standing under
# "Unreleased". So there, and only there, a commit after a release that adds
# no line to the changelog still says the number alone.
set -eu
root=$(cd "$(dirname "$0")/.." && pwd)

if [ -n "${HEAPPOPOTAMUS_VERSION:-}" ]; then
    echo "$HEAPPOPOTAMUS_VERSION"
    exit
fi

version=$(cat "$root/VERSION")

# a repository of its own: not one that an unpacked archive happens to lie in
commit=
if [ -e "$root/.git" ]; then
    commit=$(git -C "$root" rev-parse --short=7 HEAD 2> /dev/null) || commit=
fi

if [ -z "$commit" ] || git -C "$root" tag --points-at HEAD | grep -qx "v$version"; then
    echo "$version"
else
    echo "$version+$commit"
fi
