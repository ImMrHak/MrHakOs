#!/bin/sh
# The key functions of bluetooth.cpp against the examples in the Bluetooth specification
# (volume 3 part H, appendix D), and damaged descriptions of reports. Runs on this computer.
set -e
cd "$(dirname "$0")/../.."
out=bin/tests/keys; mkdir -p $out
inc=$(find src -type d | sed 's/^/-idirafter /' | tr '\n' ' ')
# Only the part between these two headings needs no kernel around it.
{ printf '#include <stdint.h>\n#include "crypto.hpp"\n#include "hid.hpp"\nstatic void turned(uint8_t* to, const uint8_t* from, int n);\n'
  sed -n '/^\/\/ Keys (volume 3/,/^\/\/ The adapter$/p' src/drivers/usb/bluetooth.cpp; } > $out/part.cpp
flags="-std=c++20 -g -O1 -w $inc"
clang++ $flags -fsanitize=address,undefined -fno-sanitize-recover=undefined -c $out/part.cpp -o $out/part.o
clang++ $flags -c src/crypto/crypto.cpp -o $out/crypto.o
clang++ $flags -fsanitize=address,undefined tests/bluetooth/keys.cpp $out/part.o $out/crypto.o -Wl,--unresolved-symbols=ignore-all -o $out/keys
$out/keys
