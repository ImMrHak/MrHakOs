#!/bin/sh
# threads.c and sockets.c in a virtual machine with a number of cores: threads.sh IMAGE [CORES]
# Needs KVM, python3 and a C compiler that can link statically.
set -e
image=$(realpath "$1"); cores=${2:-4}
cd "$(dirname "$0")/../.."
out=$PWD/bin/tests/cores; mkdir -p "$out"
cc -O2 -static -pthread -w tests/cores/threads.c -o "$out/threads" -lm
cc -O2 -static -pthread -w tests/cores/sockets.c -o "$out/sockets"
exec python3 tests/cores/threads.py "$image" "$cores" "$out"
