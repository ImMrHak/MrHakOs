# Kernel: the core

Start, memory, tasks and interrupts, and the few helpers that everything uses. This is the part to understand first; the rest builds on it.

**Start reading at** `kernel.cpp`. `kernel_main` is the table of contents of the whole system.

| File | What it does |
|---|---|
| `kernel.cpp` | `kernel_main`: starts everything in order |
| `entry.asm`, `entry64.asm` | The first instructions; they set up the stack and call `kernel_main` |
| `linker.ld`, `linker64.ld` | Where code, constants and variables lie in memory |
| `memory.cpp` | Page tables: code cannot be changed, data cannot run (W^X) |
| `heap_setup.cpp`, `heap.cpp` | Finds the memory of the PC, and gives it out: `kmalloc`, `kmallocAny`, `kfree`, `Buffer` |
| `task.cpp` | Tasks: starting, switching, waiting |
| `cores.cpp`, `wake64.asm` | The other cores of the processor: wakes them and lets programs calculate there |
| `interrupts.cpp`, `isr.asm`, `isr64.asm` | Interrupts, the clock, PS/2 keyboard and mouse |
| `fault.cpp` | When the processor refuses something: ends the task that made the mistake, not the system |
| `cpu.cpp` | Name and speed of the processor |
| `erase.cpp` | The end of every session: overwrites all memory, then switches off |
| `text.cpp` | `formatText`, numbers and dates as text |
| `string.cpp` | `strlen`, `memcpy` and the other few that the compiler needs |
| `serial.cpp` | The log: serial port, and `sys log` |
| `idt.cpp` | A small helper of the 32-bit kernel |
| `io.hpp` | `inb`, `outb`: ports of the processor |

## Good to know

### Tasks and the timer

`task.cpp` runs the tasks of the system. Most code gives up the processor only in `cpuRelax()` and `interruptRequested()`, so it needs no locks between those calls. The timer steps in three times:

- **Programs and the browser** are interrupted anywhere.
- **`TaskOpen`** marks a long calculation on memory that no other task uses, such as unpacking or sorting. There the timer lets the others run after 15 ms. Memory may be allocated inside; files, windows and other shared things may not be touched.
- **The watchdog**: a task that lets nobody run for 10 seconds is closed, like one that made a mistake. Code that holds `g_noSwitch` is left alone.

`taskWaitUntil(ms)` lets the others run and puts this task first when the time has come; the movements of the desktop use it between two pictures. `sys busy` lists the longest times in which one task let no other run, with the address in the kernel: `llvm-addr2line -f -e bin/kernel64.elf ADDRESS` names the function.

### Memory

- `kmalloc` gives memory below 4 GiB, which every device can reach. For data that only the processor touches use `kmallocAny`. Both return null when there is no more: check it.
- The kernel's own stack has 64 KiB, a task has what `taskStart` says (128 KiB if nothing). Put large arrays into the heap, or make them `static` if only one task comes there.
- There are no static constructors: nobody would call them. Objects with a constructor are made in place (see `Vga` in `kernel.cpp`).

### Switching off

`erase.cpp` ends every session. It stops the devices that write into memory, moves to a stack and page tables of its own, overwrites all usable memory with random data and then switches off or restarts. Only that room and the kernel's code and constants stay. Nothing in `lastSteps()` may use another variable, call the heap or wait for an interrupt.

---
[All folders](../README.md) · [Architecture](../../docs/ARCHITECTURE.md)
