#!/bin/sh
# What heappopotamus is built with on Ubuntu 24.04 (CI's ubuntu job, releases):
# clang (C, and the probes for BPF), libbpf 1.3 (uprobe multi links), libelf, zlib, zstd (all four linked in by `just package`), just.
set -e
sudo apt-get update -q
sudo apt-get install -y -q clang llvm libbpf-dev libelf-dev zlib1g-dev libzstd-dev pkg-config just
