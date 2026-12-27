#!/usr/bin/env python3
"""Fail the build if the renderer isn't something the loader can safely place in the PS5's interface."""
import struct
import sys

elf = open(sys.argv[1], "rb").read()
ALLOWED = set("fclose fflush fopen fprintf fputc fread freopen fseek ftell fwrite getpid memcpy memset memcmp snprintf strcmp usleep vfprintf "
              "close connect gettimeofday pthread_create pthread_mutex_lock pthread_mutex_unlock recv send setsockopt socket".split())
kind, entry, phoff, shoff = struct.unpack_from("<H6xQQQ", elf, 16)
phnum, shentsize, shnum = struct.unpack_from("<HHH", elf, 56)
problems = [] if kind == 3 else ["not a shared module"]
for i in range(phnum):
    p_type, flags, offset, address, _, filesz, memsz, _ = struct.unpack_from("<IIQQQQQQ", elf, phoff + 56 * i)
    if p_type == 3:
        problems.append("has an interpreter")
    if p_type == 1 and memsz and address % 0x4000:
        problems.append(f"segment at 0x{address:x} doesn't start on a page")
sections = [struct.unpack_from("<IIQQQQIIQQ", elf, shoff + 64 * i) for i in range(shnum)]
for name, s_type, flags, address, offset, size, link, info, align, entsize in sections:
    if s_type in (14, 15, 16) and size:
        problems.append("needs start-up code, which never runs")
    if s_type == 4:
        found = {struct.unpack_from("<Q", elf, offset + 24 * i + 8)[0] & 0xffffffff for i in range(size // 24)}
        if found - {1, 6, 8}:
            problems.append(f"relocation types {found} the loader can't apply")
    if s_type == 11:
        strings = sections[link][4]
        for i in range(1, size // 24):
            at, _, _, section = struct.unpack_from("<IBBH", elf, offset + 24 * i)
            symbol = elf[strings + at:elf.index(b"\0", strings + at)].decode()
            if section == 0 and symbol not in ALLOWED and not symbol.startswith("mono_"):
                problems.append(f"uses {symbol}")
if b"/data" in elf:
    problems.append("mentions /data, which hangs the interface")
sys.exit("\n".join(f"{sys.argv[1]}: {p}" for p in problems) or 0)
