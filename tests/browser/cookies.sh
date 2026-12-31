#!/bin/sh
# cookies.cpp with src/browser/privacy.cpp, on this computer. Needs clang.
set -e
cd "$(dirname "$0")/../.."
out=bin/tests/browser; mkdir -p $out
inc=$(find src -type d | sed 's/^/-idirafter /' | tr '\n' ' ')
# The text helpers of the kernel come as they are; their memcpy and the like stay those of this computer.
clang++ -std=c++20 -g -O1 -fwrapv -fsanitize=address,undefined -fno-sanitize-recover=undefined -w $inc tests/browser/cookies.cpp src/browser/privacy.cpp src/kernel/text.cpp -o $out/cookies
$out/cookies
