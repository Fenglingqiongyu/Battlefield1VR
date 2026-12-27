#!/usr/bin/env python3
"""Runtime memory / matrix / write-watch probe via \\\\.\\pipe\\bf1vr (Python 3.9+)."""

import argparse
import struct
import sys
from typing import List

from bf1_pipe import send_command


def hex_to_bytes(hex_str: str) -> bytes:
    return bytes.fromhex(hex_str)


def format_mat4(raw: bytes) -> List[str]:
    vals = struct.unpack_from("<16f", raw, 0)
    lines: List[str] = []
    for r in range(4):
        row = vals[r * 4:(r + 1) * 4]
        lines.append(f"  [{row[0]:10.4f}, {row[1]:10.4f}, {row[2]:10.4f}, {row[3]:10.4f}]")
    return lines


def main() -> int:
    ap = argparse.ArgumentParser(description="Probe runtime addresses via BF1VR ControlPipe.")
    ap.add_argument("--addr", type=lambda x: int(x, 0), required=True, help="Target runtime address (hex/dec)")
    ap.add_argument("--len", type=int, default=64, help="Bytes to peek (default: 64)")
    ap.add_argument("--matrix", action="store_true", help="Format first 64 bytes as a 4x4 float32 matrix")
    ap.add_argument("--watch", action="store_true", help="Run hardware write-watch on --addr")
    ap.add_argument("--watch-len", type=int, default=8, choices=[1, 2, 4, 8], help="Watch size (1,2,4,8)")
    ap.add_argument("--ms", type=int, default=1000, help="Watch duration in ms (50..5000)")
    args = ap.parse_args()

    if args.watch:
        resp = send_command(f"watch 0x{args.addr:X} {args.watch_len} {args.ms}")
        print(resp)
        return 0 if resp.startswith("OK") else 1

    resp = send_command(f"peek 0x{args.addr:X} {args.len}")
    if not resp.startswith("OK "):
        print(resp, file=sys.stderr)
        return 1

    raw = hex_to_bytes(resp[3:].strip())
    if args.matrix and len(raw) >= 64:
        print(f"Matrix @ 0x{args.addr:X}:")
        for line in format_mat4(raw):
            print(line)
    else:
        print(f"0x{args.addr:X} ({len(raw)} bytes): {raw.hex().upper()}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
