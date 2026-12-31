#!/bin/sh
# Pages from scanners: made by jbig2_make.py, read by src/media/jbig2.cpp, then damaged at random.
set -e
from=$PWD
cd "$(dirname "$0")/../.."
here=$PWD
out=bin/tests/scans; mkdir -p $out
python3 tests/scans/jbig2_make.py $out/pages
inc=$(find src -type d | sed 's/^/-idirafter /' | tr '\n' ' ')
clang++ -std=c++20 -g -O1 -fwrapv -fsanitize=address,undefined -fno-sanitize-recover=undefined -w $inc tests/scans/scans.cpp src/media/jbig2.cpp src/media/jpeg2000.cpp -o $out/scans
export ASAN_OPTIONS=detect_leaks=1:allocator_may_return_null=1
$out/scans $out/pages $(cd $out/pages; ls *.page | sed 's/\.page//')
# With names of JPEG 2000 files: those as well.
[ $# = 0 ] || (cd "$from"; "$here/$out/scans" -2000 "$@")
