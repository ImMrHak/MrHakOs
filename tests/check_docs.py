#!/usr/bin/env python3
"""Is every source file in the README of its folder, does every file named there exist, and do all links work?"""
import pathlib, re, sys

ROOT = pathlib.Path(__file__).resolve().parent.parent
bad = []


def anchor(title):  # as GitHub makes them
    return re.sub(r"[^\w\- ]", "", re.sub(r"[`*]", "", title).strip().lower()).replace(" ", "-")


for folder in sorted({f.parent for f in (ROOT / "src").rglob("*") if f.suffix in (".cpp", ".asm", ".inc", ".js", ".hpp")}):
    readme = folder / "README.md"
    if not readme.exists():
        bad.append(f"{folder.relative_to(ROOT)} has no README.md")
        continue
    named = set(re.findall(r"`([\w.]+\.(?:cpp|asm|inc|js|hpp|ld))`", "".join(l for l in readme.read_text().splitlines(True) if l.startswith("| `"))))
    there = {f.name for f in folder.iterdir() if f.is_file() and f.suffix in (".cpp", ".asm", ".inc", ".js", ".hpp", ".ld")}
    for f in sorted(there - named):
        if not (f.endswith(".hpp") and any(n.startswith(f[:-4]) for n in there - {f})):  # a header belongs to its source
            bad.append(f"{readme.relative_to(ROOT)} does not name {f}")
    bad += [f"{readme.relative_to(ROOT)} names {f}, which is not there" for f in sorted(named - there)]

def headings(page):  # one that comes again gets a number
    seen, all_ = {}, set()
    for title in re.findall(r"^#+ (.*)$", re.sub(r"```.*?```", "", page.read_text(), flags=re.S), re.M):
        a = anchor(title)
        all_.add(f"{a}-{seen[a]}" if a in seen else a)
        seen[a] = seen.get(a, 0) + 1
    return all_


names = {}
for f in (ROOT / "src").rglob("*.cpp"):
    if f.stem in names:
        bad.append(f"two files are called {f.name}: objects would overwrite each other")
    names[f.stem] = f

pages = [p for p in ROOT.rglob("*.md") if not {"bin", "build", ".git"} & set(p.relative_to(ROOT).parts)]
for page in pages:
    text = re.sub(r"```.*?```", "", page.read_text(), flags=re.S)
    for link in re.findall(r"\]\(([^)\s]+)\)", text) + re.findall(r'(?:src|href)="([^"]+)"', text):
        if re.match(r"[a-z]+:", link):
            continue
        path, _, part = link.partition("#")
        to = (page.parent / path).resolve() if path else page
        if not to.exists():
            bad.append(f"{page.relative_to(ROOT)}: {link} is not there")
        elif part and to.suffix == ".md" and part not in headings(to):
            bad.append(f"{page.relative_to(ROOT)}: {link} has no such heading")

print("\n".join(bad) or f"{len(pages)} pages, all in order")
sys.exit(bool(bad))
