"""Simulated devices in virtual machines: devices.py IMAGE [NAME...]. Needs QEMU with KVM and mtools.
Network cards fetch a file, an SD card is read and written, a USB headset plays a tone."""
import functools, hashlib, http.server, math, os, re, socket, struct, subprocess, sys, tempfile, threading, time, wave

CARDS = ["rtl8139", "e1000", "e1000e", "igb", "virtio-net-pci"]


class Quiet(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *_):
        pass


class Machine:
    def __init__(self, image, folder, extra, card="e1000"):
        self.path = os.path.join(folder, f"serial{id(self)}")
        self.vm = subprocess.Popen(["qemu-system-x86_64", "-enable-kvm", "-cpu", "host", "-M", "q35", "-smp", "2", "-m", "512",
                                    "-drive", f"file={image},format=raw,if=none,id=boot,snapshot=on", "-device", "ide-hd,drive=boot,bootindex=0",
                                    "-netdev", "user,id=n", "-device", f"{card},netdev=n", *extra, "-serial", f"unix:{self.path},server", "-display", "none", "-no-reboot"], stderr=subprocess.DEVNULL)
        self.line, self.text = socket.socket(socket.AF_UNIX), b""
        for _ in range(200):
            try:
                self.line.connect(self.path)
                break
            except OSError:
                time.sleep(0.05)
        self.until(rb"entering terminal", 60)
        time.sleep(4)

    def until(self, pattern, seconds):
        end = time.time() + seconds
        while not re.search(pattern, self.text):
            self.line.settimeout(max(0.05, end - time.time()))
            try:
                got = self.line.recv(65536)
            except TimeoutError:
                got = b""
            if not got:
                raise AssertionError(f"did not see {pattern!r}; the end was {self.text[-400:]!r}")
            self.text += got

    def run(self, command, seconds=30):
        """The output of one command."""
        self.text = b""
        self.line.sendall(f"{command}; echo DO''NE\n".encode())
        self.until(rb"DONE\r?\n", seconds)
        return re.sub(rb"\x1b\[[0-9;?]*[A-Za-z]", b"", self.text).decode("latin1")

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.vm.kill()
        self.vm.wait()


def network(card, image, folder, port, digest):
    with Machine(image, folder, [], card) as m:
        m.run(f"curl -s -o /tmp/b http://10.0.2.2:{port}/data", 40)
        assert digest in m.run("sha256sum /tmp/b"), "the file is damaged"


def card_reader(image, folder, port, digest):
    disk = os.path.join(folder, "card.img")
    with open(disk, "wb") as f:
        f.truncate(256 << 20)
    subprocess.run(["mkfs.fat", "-F", "32", "-n", "PHOTOS", disk], check=True, stdout=subprocess.DEVNULL)
    subprocess.run(["mcopy", "-i", disk, os.path.join(folder, "data"), "::data"], check=True)
    with Machine(image, folder, ["-device", "sdhci-pci", "-drive", f"if=none,id=c,format=raw,file={disk}", "-device", "sd-card,drive=c"]) as m:
        assert digest in m.run("sha256sum /media/PHOTOS/data"), "reading"
        m.run("cp /media/PHOTOS/data /media/PHOTOS/copy")
        time.sleep(4)
        assert "pull it out" in m.run("stick eject PHOTOS")
    got = subprocess.run(["mtype", "-i", disk, "::copy"], check=True, stdout=subprocess.PIPE).stdout
    assert hashlib.sha256(got).hexdigest() == digest, "writing"


def headset(image, folder, port, digest):
    out = os.path.join(folder, "played.wav")
    with Machine(image, folder, ["-device", "qemu-xhci", "-audiodev", f"wav,id=a,path={out},out.frequency=48000", "-device", "usb-audio,audiodev=a"]) as m:
        m.run(f"curl -s -o /tmp/t.wav http://10.0.2.2:{port}/tone.wav")
        m.run("play /tmp/t.wav")
        time.sleep(1)
    d = open(out, "rb").read()[44:]
    left = [struct.unpack_from("<h", d, i)[0] for i in range(0, len(d) - 3, 4)]
    loud = [i for i, v in enumerate(left) if abs(v) > 300]
    assert loud and loud[-1] - loud[0] > 48000 * 2.8, "no sound, or too short"
    turn = 2 * math.cos(2 * math.pi * 440 / 48000)  # a pure tone: each value follows from the two before it
    jumps = sum(abs(left[i + 1] - turn * left[i] + left[i - 1]) > 60 for i in range(loud[0] + 500, loud[-1] - 500))
    assert not jumps, f"{jumps} gaps in the sound"


def main():
    image, wanted = os.path.realpath(sys.argv[1]), sys.argv[2:]
    with tempfile.TemporaryDirectory() as folder:
        data = os.urandom(20_000_000)
        open(os.path.join(folder, "data"), "wb").write(data)
        with wave.open(os.path.join(folder, "tone.wav"), "wb") as w:
            w.setnchannels(2); w.setsampwidth(2); w.setframerate(48000)
            w.writeframes(b"".join(struct.pack("<hh", *[int(12000 * math.sin(2 * math.pi * 440 * i / 48000))] * 2) for i in range(48000 * 3)))
        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), functools.partial(Quiet, directory=folder))
        threading.Thread(target=server.serve_forever, daemon=True).start()
        tests = {c: functools.partial(network, c) for c in CARDS} | {"sd": card_reader, "headset": headset}
        bad = 0
        for name, test in tests.items():
            if wanted and name not in wanted:
                continue
            try:
                test(image, folder, server.server_port, hashlib.sha256(data).hexdigest())
                print(f"{name}: all right", flush=True)
            except AssertionError as e:
                bad += 1
                print(f"{name}: {e}", flush=True)
        sys.exit(bad != 0)


main()
