#!/usr/bin/env python3
"""Generate C arrays from the pinned, OFL-licensed Open Sans faces."""
import argparse
import hashlib
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
FONTS = ROOT / "assets/fonts/opensans"
EXPECTED = {
    "Regular": "c53aceea2dcf5b4098099c0c4d0a061d17e178a049317b42a422b1a9f7f8eb59",
    "Bold": "27da758f4dcac9a65abe914c13b463b42982b9909bc65713424099f4810bd1e6",
}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("output_dir", type=Path)
    args = parser.parse_args()
    args.output_dir.mkdir(parents=True, exist_ok=True)
    for style, expected in EXPECTED.items():
        data = (FONTS / f"OpenSans-{style}.ttf").read_bytes()
        if hashlib.sha256(data).hexdigest() != expected:
            raise SystemExit(f"Open Sans {style} checksum mismatch")
        symbol = f"OpenSans_OFL_{style}_ttf"
        rows = [", ".join(f"0x{x:02x}" for x in data[i:i + 16])
                for i in range(0, len(data), 16)]
        output = ("/* Open Sans, Copyright 2020 The Open Sans Project Authors; "
                  "SIL OFL 1.1. See assets/fonts/opensans/OFL.txt. */\n"
                  f"unsigned char {symbol}[] = {{\n  "
                  + ",\n  ".join(rows) + "\n};\n")
        (args.output_dir / f"opensans_ofl_{style.lower()}.h").write_text(output)


if __name__ == "__main__":
    main()
