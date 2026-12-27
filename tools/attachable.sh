#!/bin/sh
# attachable.sh: the archive `just package` made, unpacked as who downloads it does, with the rights to attach
# (`just caps`). Prints where the program is, for the tests' HEAP_ATTACH: they attach with the very file that is
# given out. (0.4.0's x86-64 one could not: the kernel refused the probes as Ubuntu's clang had made them, and
# nothing had tried)
set -e
rm -rf dist-attach && mkdir dist-attach
tar xzf dist/heappopotamus-*-"$(uname -m)"-linux.tar.gz -C dist-attach --strip-components=1
sudo setcap cap_bpf,cap_perfmon,cap_sys_ptrace+ep dist-attach/bin/heappopotamus
echo dist-attach/bin/heappopotamus
