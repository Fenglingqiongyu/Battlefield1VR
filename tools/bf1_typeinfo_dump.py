#!/usr/bin/env python3
"""Offline PE header + string/TypeInfo scanner for dumped x64 images (Python 3.9+)."""

import argparse
import re
import struct
import sys
from typing import List, Optional, Tuple


def parse_pe_info(data: bytes) -> Tuple[int, int, List[Tuple[str, int, int]]]:
    if len(data) < 0x100 or data[0:2] != b"MZ":
        raise ValueError("Not a valid MZ/PE image")
    e_lfanew = struct.unpack_from("<I", data, 0x3C)[0]
    if data[e_lfanew:e_lfanew + 4] != b"PE\x00\x00":
        raise ValueError("Missing PE signature")

    coff_off = e_lfanew + 4
    _, num_sections, _, _, _, opt_size, _ = struct.unpack_from("<HHIIIHH", data, coff_off)
    opt_off = coff_off + 20
    magic = struct.unpack_from("<H", data, opt_off)[0]
    if magic != 0x20B:
        raise ValueError(f"Expected PE32+ (0x20B), got 0x{magic:X}")

    image_base = struct.unpack_from("<Q", data, opt_off + 24)[0]
    size_of_image = struct.unpack_from("<I", data, opt_off + 56)[0]

    sections: List[Tuple[str, int, int]] = []
    sec_off = opt_off + opt_size
    for i in range(num_sections):
        entry = sec_off + i * 40
        if entry + 40 > len(data):
            break
        raw_name = data[entry:entry + 8].split(b"\x00", 1)[0].decode("ascii", errors="replace")
        vsize, va = struct.unpack_from("<II", data, entry + 8)
        sections.append((raw_name, va, vsize))
    return image_base, size_of_image, sections


def scan_strings(data: bytes, base_addr: int, pattern: Optional[str], limit: int) -> List[Tuple[int, str]]:
    rx = re.compile(pattern) if pattern else None
    results: List[Tuple[int, str]] = []
    for m in re.finditer(rb"[A-Za-z_][A-Za-z0-9_.:]{3,80}", data):
        s = m.group(0).decode("ascii", errors="replace")
        if rx and not rx.search(s):
            continue
        results.append((base_addr + m.start(), s))
        if len(results) >= limit:
            break
    return results


def main() -> int:
    ap = argparse.ArgumentParser(description="Inspect dumped x64 PE image with optional ASLR --base override.")
    ap.add_argument("dump_path", help="Path to PE image dumped via ControlPipe `dump <path>`")
    ap.add_argument("--base", type=lambda x: int(x, 0), default=None, help="Override ASLR runtime base address (hex/dec)")
    ap.add_argument("--pattern", default=None, help="Regex filter for ASCII symbol/TypeInfo strings")
    ap.add_argument("--limit", type=int, default=50, help="Max string matches to print (default: 50)")
    args = ap.parse_args()

    with open(args.dump_path, "rb") as f:
        data = f.read()

    pe_base, size_of_image, sections = parse_pe_info(data)
    effective_base = args.base if args.base is not None else pe_base
    print(f"PE ImageBase=0x{pe_base:X} EffectiveBase=0x{effective_base:X} SizeOfImage=0x{size_of_image:X} FileBytes=0x{len(data):X}")
    for name, va, vsize in sections:
        print(f"  Section {name:8s} RVA=0x{va:08X} VA=0x{effective_base + va:X} VSize=0x{vsize:X}")

    if args.pattern is not None:
        matches = scan_strings(data, effective_base, args.pattern, args.limit)
        print(f"Matches ({len(matches)}):")
        for va, text in matches:
            print(f"  0x{va:X} (RVA 0x{va - effective_base:X}): {text}")

    return 0


if __name__ == "__main__":
    sys.exit(main())
