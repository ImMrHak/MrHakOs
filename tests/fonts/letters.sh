#!/bin/sh
# letters.cpp with the two fonts that the system fetches: letters.sh EAST.ttf EMOJI.ttf [ROUNDS]
# They come from the packages font-droid-nonlatin and font-twemoji of Alpine Linux.
set -e
east=$(realpath "$1"); emoji=$(realpath "$2"); rounds=${3:-2000}
cd "$(dirname "$0")/../.."
out=bin/tests/fonts; mkdir -p $out
inc=$(find src -type d | sed 's/^/-idirafter /' | tr '\n' ' ')
clang++ -std=c++20 -g -O1 -fwrapv -fsanitize=address,undefined -fno-sanitize-recover=undefined -w $inc tests/fonts/letters.cpp src/browser/letters.cpp -o $out/letters
ASAN_OPTIONS=detect_leaks=0 $out/letters "$east" "$emoji" "$rounds"
