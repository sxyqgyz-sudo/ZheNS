#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright 2026 the ScarletNX contributors
"""Concatenate collected license files into a single UTF-8 open-source-notices.txt."""

from __future__ import annotations

import argparse
from pathlib import Path
import sys


def collect_notice_files(licenses_dir: Path) -> list[Path]:
    files: list[Path] = []
    for item in sorted(licenses_dir.rglob("*")):
        if item.is_symlink():
            raise ValueError(f"Symlink is not allowed in licenses directory: {item}")
        if item.is_file():
            files.append(item)
    return files


def component_heading(licenses_dir: Path, file_path: Path) -> str:
    rel = file_path.relative_to(licenses_dir)
    parts = rel.parts
    if len(parts) >= 2:
        component = "/".join(parts[:-1])
        filename = parts[-1]
        return f"=== {component} - {filename} ==="
    return f"=== {parts[0]} ==="


def generate_notices(licenses_dir: Path, out_path: Path) -> int:
    if not licenses_dir.is_dir():
        raise ValueError(f"Licenses directory does not exist: {licenses_dir}")
    files = collect_notice_files(licenses_dir)
    if not files:
        raise ValueError(f"No license files found in: {licenses_dir}")

    sections: list[str] = []
    for file_path in files:
        heading = component_heading(licenses_dir, file_path)
        raw = file_path.read_bytes()
        text = raw.decode("utf-8", errors="replace").replace("\r\n", "\n").replace("\r", "\n").strip()
        sections.append(f"{heading}\n\n{text}\n")

    output = "\n".join(sections)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_text(output, encoding="utf-8", newline="\n")
    return len(files)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--licenses-dir", type=Path, required=True, help="Directory containing collected license files")
    parser.add_argument("--out", type=Path, required=True, help="Output UTF-8 notices text file")
    args = parser.parse_args()
    try:
        count = generate_notices(args.licenses_dir.resolve(strict=True), args.out)
    except (ValueError, OSError) as error:
        print(f"gen-notices: {error}", file=sys.stderr)
        return 1
    print(f"Generated {args.out} from {count} license files.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
