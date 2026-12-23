#!/bin/sh
# notes.sh X.Y.Z: that version's part of CHANGELOG.md (under "## X.Y.Z", up to the next "## ")
awk -v v="$1" '$0 == "## " v { on = 1; next } on && /^## / { exit } on' CHANGELOG.md
