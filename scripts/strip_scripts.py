#!/usr/bin/env python3
"""Copy the browser's scripts without comment lines and indentation, to keep the
kernel small. Usage: strip_scripts.py OUT_DIR FILE...

Only whole lines of comment go away. The scripts must not have template texts
that reach over several lines, as those would lose their indentation.
"""
import pathlib
import sys

out = pathlib.Path(sys.argv[1])
out.mkdir(parents=True, exist_ok=True)
for name in sys.argv[2:]:
    lines = [line.strip() for line in pathlib.Path(name).read_text().split("\n")]
    text = "\n".join(line for line in lines if line and not line.startswith("//"))
    (out / pathlib.Path(name).name).write_text(text + "\n")
