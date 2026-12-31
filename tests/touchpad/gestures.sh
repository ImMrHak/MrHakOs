#!/bin/sh
# Taps, double taps, holding and dragging: touch.cpp with simulated fingers. Runs on this computer.
set -e
cd "$(dirname "$0")/../.."
out=bin/tests/gestures; mkdir -p $out
inc=$(find src -type d | sed 's/^/-idirafter /' | tr '\n' ' ')
clang++ -std=c++20 -g -O1 -fsanitize=address,undefined -w $inc tests/touchpad/gestures.cpp src/drivers/touchpad/touch.cpp  -o $out/gestures
$out/gestures
