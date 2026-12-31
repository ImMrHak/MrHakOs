#!/usr/bin/env python3
"""Pair simulated Bluetooth devices with MrHakOS and use them: tests/bluetooth/pair.py [CASE...]

Needs python-cryptography and a QEMU with usbredir. Build first: make all64."""
import os, pathlib, re, sys, tempfile, threading, time
from concurrent.futures import ThreadPoolExecutor

HERE = pathlib.Path(__file__).resolve().parent
sys.path[:0] = [str(HERE), str(HERE.parent)]
import air
from run import Machine, ROOT

KEYS = {c: 4 + i for i, c in enumerate("abcdefghijklmnopqrstuvwxyz1234567890")} | {"\n": 40, " ": 44, "-": 45}
# name: device, newer kind of pairing, how it cheats, what has to be said in the end
CASES = {"mouse": ("mouse", True, "", "is connected"), "keyboard": ("keyboard", True, "", "is connected"),
    "old-mouse": ("mouse", False, "", "is connected"), "old-keyboard": ("keyboard", False, "", "is connected"),
    "wrong-number": ("keyboard", True, "typo", "number was not right"), "old-wrong-number": ("keyboard", False, "typo", "number was not right"),
    "weak-key": ("keyboard", True, "weak", "only knows weak keys"), "mirror": ("keyboard", True, "mirror", "sends back what we say"),
    "old-mirror": ("keyboard", False, "mirror", "sends back what we say"), "wrong-curve": ("keyboard", True, "curve", "sent a wrong key"),
    "wrong-check": ("keyboard", True, "check", "keys do not agree"), "garbage": ("keyboard", True, "flood", "rules of pairing|did not answer|refused")}


def device(kind, newer, flaw):
    if kind == "mouse":
        return air.Dev("Test Mouse", "c1a2a3a4a5a6", 0x3C2, air.MOUSE, [1], 3, newer, newer, flaw)
    return air.Dev("Test Keyboard", "d1b2b3b4b5b6", 0x3C1, air.KEYS, [1, 2], 2, newer, False, flaw)


def case(name):
    kind, newer, flaw, want = CASES[name]
    folder = tempfile.mkdtemp(prefix="mrhakos-air-")
    d, m, over = device(kind, newer, flaw), None, threading.Event()

    def number():  # a person reads it on the screen and types it on the keyboard
        found = re.findall(r"Type (\d{6}) on", m.text())
        return int(found[-1]) if found else None

    def tick():
        while not over.wait(.1):
            try:
                a.tick()
            except (OSError, AttributeError):
                pass
    log = ROOT / "bin/tests"
    log.mkdir(parents=True, exist_ok=True)
    a = air.Air(folder + "/usb", [d], str(log / f"air-{name}.txt"), passkey=number)
    m = Machine("64", ["-device", "qemu-xhci", "-chardev", f"socket,id=r,path={folder}/usb", "-device", "usb-redir,chardev=r"])
    threading.Thread(target=tick, daemon=True).start()
    try:
        m.type("bluetooth on")
        m.type("bluetooth search", 40)
        said = m.type("bluetooth pair 1", 60) or ""
        good = bool(re.search(want, said))
        if good and want == "is connected" and kind == "keyboard":
            for c in "echo by-air\n":
                a.report(d, 1, bytes([0, 0, KEYS[c], 0, 0, 0, 0, 0]))
                time.sleep(.03)
                a.report(d, 1, bytes(8))
                time.sleep(.03)
            good = m.until(lambda t: "\nby-air" in t, 5)
            said = said if good else "it paired, but what was typed did not arrive"
        if good and want == "is connected":  # it goes away and comes back by itself
            a.hang(d, 8)
            good = m.until(lambda t: d.enc, 10)
            said = said if good else "it did not come back"
    finally:
        over.set()
        (log / f"bluetooth-{name}.txt").write_text(m.text())
        m.off()
    print(f"{'ok    ' if good else 'FAILED'} {name}" + ("" if good else f": {said.strip()}"), flush=True)
    return good


if __name__ == "__main__":
    if set(sys.argv[1:]) - set(CASES):
        sys.exit(f"{__doc__}\n\nCases: {' '.join(CASES)}")
    with ThreadPoolExecutor(4) as pool:
        sys.exit(not all(list(pool.map(case, sys.argv[1:] or CASES))))
