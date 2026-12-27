#!/usr/bin/env python3
"""CLI client for the local-only BF1VR research named pipe (\\\\.\\pipe\\bf1vr)."""

import sys
from typing import List

PIPE_PATH = r"\\.\pipe\bf1vr"


def send_command(cmd_line: str) -> str:
    with open(PIPE_PATH, "r+b", buffering=0) as pipe:
        pipe.write((cmd_line.strip() + "\n").encode("utf-8"))
        buf = bytearray()
        while True:
            ch = pipe.read(1)
            if not ch or ch == b"\n":
                break
            if ch != b"\r":
                buf.extend(ch)
        return buf.decode("utf-8", errors="replace")


def main(argv: List[str]) -> int:
    if len(argv) < 2:
        print("Usage: bf1_pipe.py <command> [args...]", file=sys.stderr)
        print("Commands: status | mode <theater|projection|toggle> | recenter | peek <hex_addr> <len> | peekmany <len> <addr...> | dump <path> | watch <hex_addr> [len] [ms]", file=sys.stderr)
        return 2

    cmd_line = " ".join(argv[1:])
    try:
        resp = send_command(cmd_line)
    except OSError as exc:
        print(f"ERR pipe connection failed: {exc}", file=sys.stderr)
        return 1

    print(resp)
    return 0 if resp.startswith("OK") else 1


if __name__ == "__main__":
    sys.exit(main(sys.argv))
