# The closed program (64-bit)

The browser, and the decoders for PDF, pictures, music and films, read what strangers send. On 64-bit systems they run as a program without rights: if one is taken
over, the rest of the system stays out of reach.

**Start reading at** `cage.hpp`.

| File | What it does |
|---|---|
| `cage.hpp` | All calls between that program and the kernel: the wall |
| `cage.cpp` | The kernel's side: checks every call |
| `helper.cpp`, `helper.hpp` | The kernel's side for documents, pictures and films |
| `program.cpp` | The program's side: offers the browser what it expects of a kernel |
| `decoders.cpp` | The program's work on documents, pictures and films |
| `program.ld` | How the program lies in memory |

## Good to know

`cage.hpp` lists all calls between the browser and the kernel. The browser and the page engine are built twice: into the 32-bit kernel, and with `-DCAGE` into a program for the unprivileged mode (`bin/cage`). `src/cage/program.cpp` supplies what they expect of a kernel, such as `taskStart`, `TcpConn` or `soundWrite`, made of those calls. TLS and the certificates are on the browser's side; the kernel carries bytes. `scripts/build/pack_cage.py` makes one packed piece of the program, `cage.cpp` puts it at a random address in a `Space` of its own (`linux_mem.cpp`), and `linux.cpp` runs its threads.

- **Believe nothing.** The program may be in the hands of an attacker. `cage.cpp` checks every number and copies everything with `copyIn` and `copyOut`. A new call needs a reason why it is harmless when anybody can make it at any time.
- **One thread at a time.** The browser was written for cooperative tasks. `cageTake` and `cageGive` let only one of its threads run its code, and change only in calls that wait. The timer still gives the rest of the system its turns.
- **Tor cannot be left.** Whether a process uses Tor is settled when it starts.
- **Memory.** Pages come when they are first touched (`cageRoom` refuses before the PC runs out), and are overwritten when they go (`Space::secret`).
- The 64-bit kernel is linked with `--gc-sections`, so code that only this program uses is not in it.

The same program also takes files from strangers apart for the desktop (`CageKind`): one process for each PDF document, picture or film. `src/cage/decoders.cpp` is the work inside. `helper.cpp` offers the functions of `pdf.hpp` and `player.hpp`, `decodeImage` and `tuneTags` to the rest of the kernel as before, and hands the work over. The 32-bit kernel does it all by itself.

- Such a process sees its one file, lent for reading without a copy (`spaceLend`), and may make only the few calls in `forHelpers`: no network, no other file, no window.
- `helper.cpp` checks every size and number that comes back. A broken decoder can show a wrong picture, nothing more; the window then says that the document or film was closed.
- The file must stay in memory until `helperEnd` has returned.

---
[All folders](../README.md) · [Architecture](../../docs/ARCHITECTURE.md)
