#!/usr/bin/env python3
"""Wait for vitaGL memory reclamation to complete before retrying allocation."""
from __future__ import annotations

import argparse
from pathlib import Path


OLD = """\tsceKernelWaitSema(gc_mutex[1], 1, NULL);
\tsceKernelSignalSema(gc_mutex[0], 1);
\tsceKernelDelayThread(1000000);"""

NEW = """\tsceKernelWaitSema(gc_mutex[1], 1, NULL);
\tsceKernelSignalSema(gc_mutex[0], 1);
\t// The collector signals completion on gc_mutex[1]. Wait for that work,
\t// then restore its idle token for the next allocation or buffer swap.
\tsceKernelWaitSema(gc_mutex[1], 1, NULL);
\tsceKernelSignalSema(gc_mutex[1], 1);"""


def patched_text(text: str) -> str:
    old_count, new_count = text.count(OLD), text.count(NEW)
    if old_count == 0 and new_count == 2:
        return text
    if old_count != 2 or new_count != 0:
        raise ValueError(
            f"unexpected vitaGL collection waits: old={old_count}, new={new_count}"
        )
    return text.replace(OLD, NEW)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="vitaGL source directory")
    args = parser.parse_args()
    path = args.source / "utils/gpu_utils.c"
    try:
        original = path.read_text()
        updated = patched_text(original)
    except (OSError, ValueError) as error:
        parser.error(str(error))
    if updated != original:
        path.write_text(updated)
    print("vitaGL allocation collection waits: ready")


if __name__ == "__main__":
    main()
