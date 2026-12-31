# Storage: files

All files live in memory. This folder has that file system, and the ways to keep something after switching off.

**Start reading at** `filesystem.hpp`: `Node` and `FileSystem`.

| File | What it does |
|---|---|
| `filesystem.cpp` | The tree of files in memory, with rights and users |
| `procfs.cpp` | `/proc`, `/dev` and the default files in `/etc` |
| `stick.cpp` | USB sticks with FAT and exFAT in `/media` |
| `keep.cpp` | The encrypted storage |
| `install.cpp` | Puts the system on a disk, and updates it |

## Good to know

### Files

File size and the number of files are limited only by the memory. Files under `/proc` and some under `/dev` are made by a function when read.

### USB sticks

`stick.cpp` puts the names and sizes into the normal tree when a stick is plugged in; `Node::away` says where a file lies. Its contents come when somebody asks (`stickRead`, or `stickLoad` for code that uses `Node::data`) and go again after half a minute. **`data.len` is 0 for a file that is only on the stick: use `fileSize()`.** Everybody changes the tree as usual, and the task "sticks" compares it with the stick and writes the difference: new contents to free clusters, then the table, then the folders, and only then are the old clusters free. A pulled plug leaves a file old or new, never half. The driver was built as a normal program with memory checks and run on images: random work checked by `fsck`, stops after any sector, changes while it writes, and damaged images.

### Encrypted storage

`src/storage/keep.cpp` saves the file system behind the second place for the system, from sector 397312 (194 MiB) on. The partition table
has an entry for it, so that other systems leave it alone, but it is found by its place. The comment at the top of the file
describes the format: the main key locked with Argon2id (`argon2.cpp`), two alternating states, and pieces of up to 4 MiB in
ChaCha20-Poly1305, each with a random key of its own. Nothing that counts is overwritten; one sector switches from the old
list of files to the new one.

- Whoever changes the contents of a `Node` outside `filesystem.cpp` calls `FileSystem::changed(node)`, or the change is not saved.
- Files that the system makes at every start are marked (`Node::made`) and only stored once somebody has changed them.
- `settings.cpp` turns the choices of the user and the known Wi-Fi networks into files in `/etc/mrhakos`. A new setting needs a line there.
- Saving gives the other tasks their turn. A file that changes meanwhile is written again.

It was tested with a second reader written in Python, and with the recorded writes of a virtual stick cut off at more than 300 places.

### Installed systems and updates

`src/storage/install.cpp` writes them, `drives.cpp` (NVMe, AHCI) and `usb.cpp` (USB) move the sectors.
A disk has two places of 96 MiB for the system, at sectors 2048 and 198656, and two for GRUB. An update goes to
the place not in use, is read back and compared, and then one sector is written: the GPT header, or the boot
sector on disks set up from a BIOS computer. Before that sector the old system counts, after it the new one.
The version is in the serial number of the FAT partition (`4D48` and 1402 for 14.2).

How an update is published: [Building](../../docs/BUILDING.md#publishing-a-release).

---
[All folders](../README.md) · [Architecture](../../docs/ARCHITECTURE.md)
