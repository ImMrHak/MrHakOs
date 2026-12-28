#!/usr/bin/env python3
"""Wait until a log file contains a pattern: wait_log.py FILE REGEX SECONDS.

Smoke tests use this in place of fixed sleeps. It prints nothing on stdout
(that is the QEMU monitor), and the test's own checks decide pass or fail."""
import re, sys, time

path, pattern, limit = sys.argv[1], re.compile(sys.argv[2].encode(), re.M), float(sys.argv[3])
end = time.monotonic() + limit
while time.monotonic() < end:
    try:
        with open(path, "rb") as f:
            if pattern.search(f.read()):
                time.sleep(0.5)
                sys.exit(0)
    except FileNotFoundError:
        pass
    time.sleep(0.2)
print(f"wait_log: {pattern.pattern.decode()!r} not seen in {path} after {limit:g} s", file=sys.stderr)
