"""Starts the image, fetches the program from this computer and waits for its last line."""
import functools, http.server, os, socket, subprocess, sys, threading, time

image, cores, out = sys.argv[1:4]


class Quiet(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *_):
        pass


server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), functools.partial(Quiet, directory=out))
threading.Thread(target=server.serve_forever, daemon=True).start()
path = os.path.join(out, "serial")
if os.path.exists(path):
    os.unlink(path)
vm = subprocess.Popen(["qemu-system-x86_64", "-enable-kvm", "-cpu", "host", "-smp", cores, "-m", "512",
                       "-drive", f"file={image},format=raw,if=ide,snapshot=on", "-netdev", "user,id=n", "-device", "e1000,netdev=n",
                       "-serial", f"unix:{path},server", "-display", "none", "-no-reboot"], stderr=subprocess.DEVNULL)
line = socket.socket(socket.AF_UNIX)
text = b""


def until(word, seconds):
    global text
    end = time.time() + seconds
    while word not in text:
        line.settimeout(max(0.1, end - time.time()))
        try:
            got = line.recv(65536)
        except TimeoutError:
            got = b""
        if not got:
            print(text.decode("latin1")[-1500:])
            sys.exit(f"cores: did not see {word.decode()!r}")
        text += got


try:
    for _ in range(100):
        try:
            line.connect(path)
            break
        except OSError:
            time.sleep(0.05)
    until(b"entering terminal", 60)
    time.sleep(3)
    line.sendall(f"curl -s -o /tmp/t http://10.0.2.2:{server.server_port}/threads; chmod +x /tmp/t; curl -s -o /tmp/s http://10.0.2.2:{server.server_port}/sockets; chmod +x /tmp/s; /tmp/s; /tmp/t\n".encode())
    until(b"ALL DONE bad ", 60)
    while b"\n" not in text.split(b"ALL DONE")[1]:
        text += line.recv(65536)
    got = text.decode("latin1").replace("\r", "")
    print("\n".join(k for k in got.split("\n") if k.startswith(("sockets", "cpus", "one ", "forks", "ALL DONE"))))
    sys.exit(0 if f"cpus {cores}" in got and "ALL DONE bad 0" in got and "sockets bad 0" in got else "cores: something went wrong")
finally:
    vm.kill()
