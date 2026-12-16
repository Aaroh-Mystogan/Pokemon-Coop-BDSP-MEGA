#!/usr/bin/env python3
"""Fail if a subsdk NSO exports exlaunch's internals, or imports something
the game doesn't provide.

Every exlaunch module carries its own hook engine. If one module exports it
(exl::hook::..., exl_main, __fake_heap, ...), the game's loader can link a
later module's references to the earlier module's copy, so two modules share
one hook pool and the game hangs at boot. Only the names given with --allow
may be exported.
"""

import argparse
import fnmatch
import struct
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
from verify_nso import lz4_block  # noqa: E402


def image(path: Path) -> bytes:
    data = path.read_bytes()
    flags = struct.unpack_from("<I", data, 0x0C)[0]
    img = bytearray()
    for k in range(3):
        file_off, mem_off, size = struct.unpack_from("<III", data, 0x10 + k * 0x10)
        comp = struct.unpack_from("<I", data, 0x60 + k * 4)[0]
        seg = data[file_off : file_off + comp]
        if flags & (1 << k):
            seg = lz4_block(seg, size)
        if len(img) < mem_off + len(seg):
            img += b"\0" * (mem_off + len(seg) - len(img))
        img[mem_off : mem_off + len(seg)] = seg
    return bytes(img)


def symbols(path: Path) -> tuple[list[str], list[str]]:
    img = image(path)
    mod0 = struct.unpack_from("<I", img, 4)[0]
    if img[mod0 : mod0 + 4] != b"MOD0":
        raise SystemExit(f"{path}: no MOD0 header")
    dyn = mod0 + struct.unpack_from("<i", img, mod0 + 4)[0]
    tags: dict[int, int] = {}
    pos = dyn
    while pos + 16 <= len(img):
        tag, val = struct.unpack_from("<qQ", img, pos)
        pos += 16
        if tag == 0:
            break
        tags.setdefault(tag, val)
    symtab, strtab = tags[6], tags[5]
    if 4 in tags:  # DT_HASH: nchain = number of symbols
        count = struct.unpack_from("<I", img, tags[4] + 4)[0]
    else:  # DT_GNU_HASH
        gh = tags[0x6FFFFEF5]
        nbuckets, symoffset, bloom, _ = struct.unpack_from("<IIII", img, gh)
        buckets = gh + 16 + bloom * 8
        chains = buckets + nbuckets * 4
        count = max(struct.unpack_from(f"<{nbuckets}I", img, buckets))
        if count:
            while not struct.unpack_from("<I", img, chains + (count - symoffset) * 4)[0] & 1:
                count += 1
            count += 1
    names, imports = [], []
    for i in range(count):
        name_off, info, _, shndx, _, _ = struct.unpack_from("<IBBHQQ", img, symtab + i * 24)
        name = img[strtab + name_off :].split(b"\0", 1)[0].decode(errors="replace")
        if not name:
            continue
        if shndx == 0:
            imports.append(name)  # must come from the game or the SDK
        elif (info >> 4) != 0:
            names.append(name)
    return names, imports


# Imports the game and its SDK provide. Anything else is a bug in this module
# (for example a C function declared without extern "C", or an inline wrapper
# that was never emitted) and crashes the game when it's first called.
IMPORT_OK = ("_ZN2nn", "_ZNK2nn", "__syscall_")


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("nso", type=Path)
    parser.add_argument("--allow", action="append", default=[], help="glob of names that may be exported")
    parser.add_argument("--allow-import", action="append", default=[], help="glob of extra names that may be imported")
    args = parser.parse_args()
    names, imports = symbols(args.nso)
    bad = [n for n in names if not any(fnmatch.fnmatchcase(n, a) for a in args.allow)]
    exl = [n for n in bad if n.startswith(("_ZN3exl", "exl_", "__fake_heap", "__init_array", "__module_start"))]
    print(f"{args.nso}: {len(names)} exported symbols, {len(bad)} not allowed, {len(exl)} from exlaunch")
    for n in bad[:40]:
        print("  ", n)
    stray = [n for n in imports if not n.startswith(IMPORT_OK) and not any(fnmatch.fnmatchcase(n, a) for a in args.allow_import)]
    print(f"{len(imports)} imports, {len(stray)} the game doesn't provide")
    for n in stray:
        print("  ", n)
    if bad:
        raise SystemExit("unexpected exports: this module could clash with other mods")
    if stray:
        raise SystemExit("imports nothing provides: the game would crash when they're called")


if __name__ == "__main__":
    main()
