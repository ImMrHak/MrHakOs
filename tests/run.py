#!/usr/bin/env python3
"""Start MrHakOS in QEMU, type commands on its serial console and check the answers.

    tests/run.py                 all of tests/steps, on the 64-bit and the 32-bit system
    tests/run.py shell jobs      only these
    tests/run.py --bits 64 shell

Build first: make all64 all32. What the system said is in bin/tests/NAME.BITS.txt.

A file in tests/steps has one command on each line, and below it what has to come:
    ? TEXT      a line of the answer has this regular expression
    ! TEXT      no line has it
    @ SECONDS   how long the next command may take (30)
    # TEXT      a remark
"""
import argparse, os, pathlib, re, shutil, socket, subprocess, sys, tempfile, threading, time
from concurrent.futures import ThreadPoolExecutor

ROOT = pathlib.Path(__file__).resolve().parent.parent
IMAGE = {"64": ROOT / "bin/mrhakos64.img", "32": ROOT / "bin/mrhakos.img"}
PROMPT = re.compile(r"(\S+@\S+:[^\n]*[$#]|[Pp]assword[^\n]*:) $")


class Machine:
    """One virtual PC. `extra` are more options for QEMU."""

    def __init__(self, bits, extra=()):
        self.folder = tempfile.mkdtemp(prefix="mrhakos-")
        path = self.folder + "/serial"
        kvm = ["-enable-kvm", "-cpu", "host" if bits == "64" else "host,-lm"] if os.access("/dev/kvm", os.W_OK) else []
        self.qemu = subprocess.Popen(["qemu-system-x86_64", *kvm, "-m", "1024", "-drive", f"file={IMAGE[bits]},format=raw,if=ide,snapshot=on",
            "-netdev", "user,id=n", "-device", "rtl8139,netdev=n", "-serial", f"unix:{path},server", "-display", "none", "-no-reboot", *extra], stderr=subprocess.DEVNULL)
        self.serial, self.raw = socket.socket(socket.AF_UNIX), b""
        for _ in range(100):
            try:
                self.serial.connect(path)
                break
            except OSError:
                time.sleep(.05)
        threading.Thread(target=self.listen, daemon=True).start()
        self.booted = self.until(lambda t: "entering terminal" in t, 60)
        time.sleep(1.5)
        self.serial.sendall(b"\n")
        self.booted = self.booted and self.ready(15)

    def listen(self):
        while True:
            try:
                b = self.serial.recv(65536)
            except OSError:
                return
            if not b:
                return
            self.raw += b

    def text(self):  # without colours and movements of the cursor
        return re.sub(r"\x1b\[[0-9;?]*[A-Za-z]|\r", "", self.raw.decode("utf8", "replace"))

    def until(self, true, seconds):
        end = time.time() + seconds
        while time.time() < end:
            if true(self.text()):
                return True
            time.sleep(.05)
        return False

    def ready(self, seconds):
        return self.until(PROMPT.search, seconds)

    def type(self, line, seconds=30):
        """The answer to a command, or None if no prompt came back."""
        at = len(self.text())
        for i in range(0, len(line), 12):  # as fast as the port takes it
            self.serial.sendall(line[i:i + 12].encode())
            time.sleep(.005)
        self.serial.sendall(b"\n")
        self.until(lambda t: "\n" in t[at:], 5)
        if not self.ready(seconds):
            return None
        return "\n".join(self.text()[at:].split("\n")[1:-1])

    def off(self):
        self.qemu.kill()
        self.qemu.wait()
        shutil.rmtree(self.folder, ignore_errors=True)


def run(name, bits):
    problems, log, m, seconds, answer, line = [], [], Machine(bits), 30, "", ""
    try:
        if not m.booted:
            problems.append("it did not start")
        for l in [] if problems else (ROOT / "tests/steps" / name).read_text().splitlines():
            kind, rest = l[:2], l[2:]
            if not l.strip() or kind == "# ":
                continue
            if kind == "@ ":
                seconds = float(rest)
            elif kind in ("? ", "! "):
                if bool(re.search(rest, answer, re.M)) != (kind == "? "):
                    problems.append(f"`{line}`: {'missing' if kind == '? ' else 'not wanted'}: {rest}")
            else:
                line, answer = l, m.type(l, seconds)
                log.append(f"$ {l}\n{answer}")
                seconds = 30
                if answer is None:
                    problems.append(f"`{l}` did not come to an end")
                    break
    finally:
        log.append("---- everything it said ----\n" + m.text())
        m.off()
    out = ROOT / "bin/tests"
    out.mkdir(parents=True, exist_ok=True)
    (out / f"{name}.{bits}.txt").write_text("\n".join(log))
    print(f"{'ok    ' if not problems else 'FAILED'} {name} {bits}" + "".join("\n       " + p for p in problems), flush=True)
    return not problems


def main():
    p = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    p.add_argument("names", nargs="*")
    p.add_argument("--bits", choices=["64", "32"])
    a = p.parse_args()
    names = a.names or sorted(f.name for f in (ROOT / "tests/steps").iterdir())
    with ThreadPoolExecutor(4) as pool:
        good = list(pool.map(lambda j: run(*j), [(n, b) for n in names for b in ([a.bits] if a.bits else ["64", "32"])]))
    sys.exit(not all(good))


if __name__ == "__main__":
    main()
