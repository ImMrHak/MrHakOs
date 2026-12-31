# Contributing

Help is welcome: a report from a real PC, a test, a sentence that was hard to understand, or code.

**New here?** [docs/LEARNING.md](docs/LEARNING.md) shows the code step by step. [docs/ROADMAP.md](docs/ROADMAP.md) has what is missing, with easy things marked.

## The way of a change

1. For something larger, [open an issue](https://github.com/ImMrHak/MrHakOs/issues/new) first, so that nobody works in vain.
2. Fork inside GitHub, make a branch.
3. Find the folder: [src/README.md](src/README.md). Read its README before you change something there.
4. Make the change. Small ones are looked at sooner.
5. Run `make test` and `make check-docs`.
6. Open a pull request. Say what it does, why, and how you tried it. If something is not tested, say so.

## Where does it go?

| You add | Put it | And then |
|---|---|---|
| a command | a file in `src/shell` | one line in the table at its end; lines in `tests/steps` |
| a driver | a folder in `src/drivers` | call its start from `kernel_main` or from the one who uses it; a boot word to leave it out |
| a switch in Settings | a page in `src/desktop/apps.cpp` | a line in `settings.cpp`, or it is forgotten |
| a file format | `src/media` | the closed process: `decoders.cpp`, and `CAGE_NAMES` in `mk/sources.mk` |
| a source file | the folder of its topic | a row in that folder's README; the build finds it by itself. Its name must be unique |

## Rules

- **C, C++ and assembly only** for the system. Scripts for building are Python.
- **No code from other projects**, whatever their license. Work from specifications and manuals, and name them at the top of the file. Data under a free license goes into
  [THIRD-PARTY.md](THIRD-PARTY.md).
- **What comes from outside is hostile.** Check lengths and numbers before you use them. A parser goes on the list `WARY` in `mk/sources.mk`.
- **Both systems** have to build: 32-bit and 64-bit.
- **Test on virtual disks**, never on real ones.
- **No tricks against others:** nothing that gets around the checks of websites, and nothing that hides from the user what the system does.

The rules for memory, tasks and floating point are in [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md#rules-that-hold-everywhere).

## Style

- Look at the file you are in, and write like it: 4 spaces, `camelCase` for functions, `g_name` for variables of the whole file, `UPPER_CASE` for constants.
- Functions that nobody else needs are `static`.
- Remarks say *why*, in plain words. What the code does, it says itself.
- Messages for the user are short, polite and without jargon: what happened, and what to do.

## Your rights

You keep the copyright of what you send, and allow the author to use it as part of MrHakOS. MrHakOS is not open source: [section 3 of the license](LICENSE) has the details. If you do not agree with that, please don't send code.

## Security

Found a hole? Please don't write it into a public issue. Use "Report a vulnerability" on the
[Security page](https://github.com/ImMrHak/MrHakOs/security), or, if that is not offered, open an issue that only asks for a contact.
