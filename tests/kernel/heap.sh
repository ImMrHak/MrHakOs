#!/bin/sh
# The heap of the kernel with random work and checks. Runs on this computer.
set -e
cd "$(dirname "$0")/../.."
out=bin/tests/heap; mkdir -p $out
inc=$(find src -type d | sed 's/^/-idirafter /' | tr '\n' ' ')
clang++ -std=c++20 -g -O1 -w $inc -c src/kernel/heap.cpp -o $out/heap.o
# This program keeps the new and delete of its own library.
llvm-objcopy --localize-symbol=_Znwm --localize-symbol=_Znam --localize-symbol=_ZdlPv --localize-symbol=_ZdaPv --localize-symbol=_ZdlPvm --localize-symbol=_ZdaPvm $out/heap.o
clang++ -std=c++20 -g -O1 -w $inc tests/kernel/heap.cpp $out/heap.o -o $out/heap
$out/heap
