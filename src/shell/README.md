# Shell and commands

The terminal, the language that is typed there, and the commands.

**Start reading at** `shell.hpp`, then a short command in `unix.cpp`.

| File | What it does |
|---|---|
| `terminal.cpp` | Screen, keys and the line that is edited |
| `shell.cpp` | The language: pipes, variables, loops, functions, jobs |
| `shell_tokens.inc` | Cuts a line into words and signs |
| `shell_expand.inc` | Variables, patterns and `$( )` in words |
| `shell_run.inc` | Runs what a line says |
| `shell_jobs.inc` | Commands that run in a task of their own |
| `shell_builtins.inc` | Commands that change the shell itself |
| `coreutils.cpp` | `ls`, `cat`, `grep`, `sed`, `sort`, `find` and more |
| `unix.cpp` | `ln`, `tree`, `diff`, `ps`, `uname` and more |
| `nettools.cpp` | `net`, `dns`, `ping`, `traceroute`, `curl`, `nc` |
| `system.cpp` | `sys`, `wifi`, switching off, and the table of system commands |
| `users.cpp` | Users, passwords, `sudo` |
| `torcmd.cpp` | `tor` |
| `top.cpp` | The task manager in the terminal |
| `editor.cpp` | `nano` and `less` |
| `play.cpp` | `play` and `volume` |

## Good to know

### A new command

This is the easiest way to add something. Write the function in the file that fits, and add one line to the table at its end:

```cpp
static int cmdHello(int argc, char** argv) {
    if (argc > 2) return usageError("hello");
    out("Hello %s\n", argc == 2 ? argv[1] : "you");
    return 0;                                   // 0: it went well
}
// in the table, for example UNIX_COMMANDS in unix.cpp:
{"hello", cmdHello, "hello [NAME]", "greet somebody", G_SYSTEM},
```

`help` and the Tab key find it by themselves. Print with `out`, complain with `err`, and in long loops ask `interruptRequested()`, so that Ctrl+C works. Then add a few lines
to `tests/steps` ([how](../../tests/README.md)).

The stages of a pipeline run one after the other, each passing its full output to the next.

---
[All folders](../README.md) · [Architecture](../../docs/ARCHITECTURE.md)
