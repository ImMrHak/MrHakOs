#!/usr/bin/env python3
"""Turn the browser's program into the piece that the kernel carries (src/libc/cage.cpp).

    pack_cage.py PROGRAM.elf OUTPUT

OUTPUT: the unpacked size, then LZMA (src/boot/unlzma.cpp) of: magic, size in memory, size
of the bytes, entry, end of the code, end of the constants, number of addresses; the bytes;
and where the addresses lie that depend on the place in memory.
"""
import struct
import sys

from pack_kernel import calls, pack


def main():
    elf = open(sys.argv[1], "rb").read()
    entry, _, table = struct.unpack_from("<QQQ", elf, 24)
    size, count, names = struct.unpack_from("<HHH", elf, 58)
    sections = [struct.unpack_from("<IIQQQQIIQQ", elf, table + i * size) for i in range(count)]
    symbols, relocations = {}, []
    memory = bytearray()
    for name, kind, flags, address, offset, length, link, _, _, each in sections:
        if kind == 2:                                   # the table of symbols
            text = sections[link][4]
            for at in range(offset, offset + length, each):
                n, _, _, _, value, _ = struct.unpack_from("<IBBHQQ", elf, at)
                symbols[elf[text + n:elf.index(b"\0", text + n)].decode()] = value
        elif kind == 4:                                 # addresses to change
            for at in range(offset, offset + length, 24):
                place, what, add = struct.unpack_from("<QQq", elf, at)
                if what != 8:
                    sys.exit(f"pack_cage: relocation of kind {what & 0xFFFFFFFF} at {place:#x}")
                relocations.append((place, add))
        if flags & 2 and kind != 8 and kind != 4 and length:
            memory.extend(bytes(max(0, address + length - len(memory))))
            memory[address:address + length] = elf[offset:offset + length]
    code, const, end, whole = (symbols[n] for n in ("cageCodeEnd", "cageConstEnd", "cageFileEnd", "cageEnd"))
    end = (end + 7) & ~7
    memory.extend(bytes(max(0, end - len(memory))))
    memory = memory[:end]
    for place, add in relocations:
        struct.pack_into("<Q", memory, place, add)
    places = sorted(p for p, _ in relocations)
    data = struct.pack("<7I", 0x45474143, whole, end, entry, code, const, len(places)) + memory + struct.pack(f"<{len(places)}I", *places)
    packed = pack(calls(data))
    open(sys.argv[2], "wb").write(struct.pack("<I", len(data)) + packed)
    print(f"=> The browser's program: {code // 1024} KB of code, {len(data) // 1024} KB in all, {len(packed) // 1024} KB packed")


if __name__ == "__main__":
    main()
