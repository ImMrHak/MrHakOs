#!/bin/sh
# The driver for I2C touchpads against a model of the controller and of a pad, and the search in
# the firmware's tables against made-up and damaged ones. Runs on this computer; needs iasl.
set -e
cd "$(dirname "$0")/../.."
out=bin/tests/touchpad; mkdir -p $out
iasl -p $out/amd tests/touchpad/amd.asl > $out/iasl.txt 2>&1
# The model takes the place of the two functions that reach the registers.
sed -e 's/^static uint32_t reg(int r) {.*/uint32_t modelRead(uintptr_t,int); void modelWrite(uintptr_t,int,uint32_t); static uint32_t reg(int r) { return modelRead(g_bus, r); }/' \
    -e 's/^static void set(int r, uint32_t v) {.*/static void set(int r, uint32_t v) { modelWrite(g_bus, r, v); }/' src/drivers/touchpad/touch_i2c.cpp > $out/driver.cpp
inc=$(find src -type d | sed 's/^/-idirafter /' | tr '\n' ' ')
clang++ -std=c++20 -g -O1 -fsanitize=address,undefined -fno-sanitize-recover=undefined -w $inc tests/touchpad/model.cpp $out/driver.cpp \
    src/drivers/touchpad/touch_acpi.cpp src/drivers/platform/aml.cpp src/kernel/text.cpp -o $out/model
export ASAN_OPTIONS=detect_leaks=0
for mode in "0 a pad" "1 a controller that starts slowly" "2 a table without _DSM" "3 a dead controller" "4 nobody at the address"; do
    echo "== $mode"; timeout 50 $out/model $out/amd.aml "${mode%% *}" | tail -n 1
done
timeout 200 $out/model $out/amd.aml 101 2000
