# Programs made for Linux (64-bit)

Runs unmodified x86-64 programs, such as GCC, Python or Node.js, by answering their system calls. No code of Linux is involved.

**Start reading at** `linux_mem.hpp`, then the table of calls in `linux.cpp`.

| File | What it does |
|---|---|
| `linux.cpp` | The system calls: processes, threads, signals, files, pipes, network |
| `linux_mem.cpp` | Memory of a program: page tables of its own |
| `fence.cpp` | What an installed program may reach, and the command `allow` |
| `pkg.cpp`, `pkg_key.inc` | `pkg install`: packages of Alpine Linux, with their signatures |

## Good to know

- **Two worlds.** A program's tables contain only the first 4 MB of the kernel (`USER_LOW`), closed to user mode. That is why code, constants and the section `.bss.low` have to end below 4 MB: the descriptor tables, the stack for faults, and what the way in and out needs. The other variables may lie above, up to 4.9 MB. Every system call, interrupt and fault switches to the kernel's own tables (`isr64.asm`), and `linuxReturn` switches back.
- **Threads are tasks.** Each thread is a cooperative task with a 384 KB kernel stack. The timer gives the others a turn while a program computes.
- **Waiting.** `relax()` waits and says when a signal ends the wait. Futex waiters are known by address and by memory, because a page moves when it is written after `fork`.
- **Network.** Outgoing TCP only, through `TcpConn`, or `torModeConnect` while Tor is on, with no way around it. Packets to port 53 are answered by the system's own `dnsQuery`.
- **The fence** (`fence.cpp`). `g_fence`, a value of each task like `g_cred`, holds what a program may reach; all its processes share it. `FileSystem::may()` asks `fenceLets()` first, so every way to a file passes it: a new function of the file system that does not call `may()` has to ask itself. `closedPlace()` knows the closed places by where they lie, which is why their parents cannot be renamed. `AsRoot` lifts the fence for the system's own work. Signals reach only processes behind the same fence, and only the program in front reads keys.
- **Open files** remember what they were opened for. `canRead()` and `canWrite()` check that, as nothing else does later. A shared mapping of a file opened for reading stays read-only (`Vma::fixed`).
- **A missing call** returns `ENOSYS` and is named once in the serial log: `[linux] NAME asked for system call N, which is missing`.

`pkg.cpp` reads Alpine's index, checks its RSA signature with the key in `pkg_key.inc`, works out what a package needs, and checks each file against the index. Scripts inside packages are not run; the links of busybox and the list of certificate authorities are taken care of in `pkg.cpp`.

---
[All folders](../README.md) · [Architecture](../../docs/ARCHITECTURE.md)
