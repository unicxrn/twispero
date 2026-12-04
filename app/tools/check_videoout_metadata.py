#!/usr/bin/env python3
"""Check the PS5 high-refresh metadata used by Twispero's VideoOut path.

Community PS5 hardware reports associate attribute3=0x80040 with a 1080p/120 Hz
output quirk on displays that accept 120 Hz only at 1080p, even when an app
selects 4K/59.94 Hz. The meaning of bit 0x80000 remains undocumented. This
fixed-refresh HFR configuration retains bit 0x40 alone.
"""

import json
import sys
from pathlib import Path


HFR_FLAG = 0x40


def validate_attribute3(value: object) -> None:
    if isinstance(value, bool) or not isinstance(value, int):
        raise ValueError("attribute3 must be an integer")
    if (value & HFR_FLAG) == 0:
        raise ValueError("attribute3 must retain the PS5 HFR flag 0x40")
    if value != HFR_FLAG:
        raise ValueError(
            f"attribute3 must be exactly 0x40 for Twispero's current fixed-refresh HFR configuration; got {value:#x}"
        )


def main() -> int:
    if len(sys.argv) != 2:
        print(f"usage: {Path(sys.argv[0]).name} path/to/param.json", file=sys.stderr)
        return 2

    path = Path(sys.argv[1])
    try:
        with path.open(encoding="utf-8") as stream:
            param = json.load(stream)
        validate_attribute3(param.get("attribute3"))
    except (OSError, json.JSONDecodeError, AttributeError, ValueError) as error:
        print(f"{path}: {error}", file=sys.stderr)
        return 1

    value = param["attribute3"]
    print(f"{path}: attribute3={value:#x} (fixed-refresh HFR mode)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
