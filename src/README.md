# The source code

Each folder has a README that says what its files do and where to begin. Headers lie beside their sources, and `#include <name.hpp>` finds them in every folder.

| Folder | What is in it | Good to read when you want to know |
|---|---|---|
| [`boot`](boot/README.md) | from the firmware to the kernel | what happens when a PC is switched on |
| [`kernel`](kernel/README.md) | start, memory, tasks, interrupts | how a kernel works |
| [`drivers`](drivers/README.md) | hardware: screen, USB, disks, network, sound | how software talks to devices |
| [`storage`](storage/README.md) | files, USB sticks, encrypted storage, installing | how files are kept |
| [`crypto`](crypto/README.md) | hashes, ciphers, signatures | what is under HTTPS |
| [`net`](net/README.md) | IP, TCP, DNS, TLS, HTTP | how a web page gets here |
| [`tor`](tor/README.md) | the Tor client | how onion routing works |
| [`shell`](shell/README.md) | terminal and commands | how a shell works; **the easiest place to add something** |
| [`linux`](linux/README.md) | runs programs made for Linux | what a system call is |
| [`desktop`](desktop/README.md) | windows and the programs with them | how a desktop is drawn |
| [`fonts`](fonts/README.md) | letters as data | |
| [`media`](media/README.md) | pictures, sound, video, PDF | how files become pixels and sound |
| [`browser`](browser/README.md) | the web browser and its JavaScript | how a browser works |
| [`cage`](cage/README.md) | the wall around the browser | how to contain a program |

Who uses whom, from the top to the bottom:

```
        desktop   shell   linux
           │        │       │
     browser, media │       │        behind the wall of cage/ on 64-bit
           │        │       │
           └── tor ─┴─ net ─┴─ storage
                    │
              crypto, drivers
                    │
                 kernel
                    │
                  boot
```

New here? [docs/LEARNING.md](../docs/LEARNING.md) is a tour through all of this.
