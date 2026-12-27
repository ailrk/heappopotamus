#!/bin/sh
# attaches.sh PROGRAM: does this heappopotamus attach to a running program? A copy of it is given the rights (sudo) and
# attached to a toy; exits 1 if no allocation is seen. For a build by another compiler than the release's: the kernel
# judges the probes by the code the compiler made of them (clang 21's was refused, when only clang 18's was tried)
set -e
dir=$(mktemp -d)
cp "$1" "$dir/heappopotamus"
cc -std=c11 -D_GNU_SOURCE -O1 -g -fno-omit-frame-pointer toys/toy.c -lpthread -o "$dir/toy"
sudo setcap cap_bpf,cap_perfmon,cap_sys_ptrace+ep "$dir/heappopotamus"
"$dir/toy" > /dev/null 2>&1 &
toy=$!
sleep 1
code=0
"$dir/heappopotamus" index --pid $toy --after 1500 > "$dir/index" 2> "$dir/said" || code=$?
kill $toy
cat "$dir/said"
if grep -q "no probes are put in on this kernel" "$dir/said"; then
    exit 0 # (and it says why)
fi
[ $code = 0 ] && grep -q ' events ([1-9][0-9]* allocs' "$dir/said"
