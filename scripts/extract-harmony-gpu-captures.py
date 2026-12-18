#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Recover exact SPIR-V and failed shader input blobs from a HarmonyOS diagnostic export, checking size and hash.

This does not retranslate a guest shader, validate SPIR-V semantics, or reconstruct native Vulkan pointers.
Use a new output directory; the generated index retains the log positions and capture/stage context.
"""
from __future__ import annotations

import argparse
import hashlib
import json
from pathlib import Path
import re
import sys

INPUT_NAMES = {
    "MAXWELL-CODE-BYTES-HEX": "maxwell-code",
    "SM86-CODE-BYTES-HEX": "sm86-code",
    "SHADER-INITIAL-INFO-ABI-HEX": "initial-info",
    "SHADER-CAPS-ABI-HEX": "caps",
    "SHADER-KEY-WORDS-HEX": "key",
    "SHADER-CBUF-READS-ABI-HEX": "cbuf-reads",
}
BLOB = re.compile(r"^BLOB name=(SPIRV-BYTES-HEX|" + "|".join(INPUT_NAMES) +
                  r") bytes=(\d+) encoding=bytes-hex fnv1a64=([0-9a-fA-F]{16})$")
MAX_MODULE = 8 * 1024 * 1024
MAX_SHADER_INPUT = 1024 * 1024
INCOMPLETE_DIAGNOSTIC = re.compile(
    r"^(?:\[\s*\d+(?:\.\d+)?\]\s*)?gpu-diagnostics: "
    r"(?:INCOMPLETE(?:\s|$)|(?:begin|shader_failure) .*\bcapture=INCOMPLETE(?:\s|$))"
)


def incomplete_marker(line: str) -> bool:
    # The session header and export footer explain the word INCOMPLETE. They are not missing inputs.
    return (line.startswith(("INCOMPLETE ", "[EXPORT GAP:")) or line == "capture_status=INCOMPLETE"
            or (line.startswith("----- ") and line.endswith(" (INCOMPLETE SNAPSHOT) -----"))
            or INCOMPLETE_DIAGNOSTIC.match(line) is not None)


def fnv1a64(data: bytes) -> str:
    value = 14695981039346656037
    for byte in data:
        value = ((value ^ byte) * 1099511628211) & 0xffffffffffffffff
    return f"{value:016x}"


def extract(source: Path, destination: Path) -> dict:
    # A separate directory prevents a rerun from mixing two devices' captures or overwriting evidence.
    destination.mkdir(parents=True, exist_ok=False)
    result = {
        "schema": 2,
        "source": source.name,
        "spirv_validation": "not_run",
        "pipeline_replay_ready": False,
        "note": "Only complete, byte-count/hash-verified module blobs are extracted. Native pipeline pointers "
                "and unknown/omitted state require separate reconstruction and validation. Failed shader input "
                "blobs are separate binary evidence, not SPIR-V; code prefixes, native ShaderInfo/capability ABI "
                "and recorded constant-buffer dependencies require explicit offline replay setup.",
        "modules": [],
        "shader_inputs": [],
        "errors": [],
        "incomplete_markers": [],
    }
    context: dict[str, str] = {}
    active = None
    written = {}
    written_inputs = {}

    def reject(reason: str, line: int) -> None:
        result["errors"].append({"line": line, "reason": reason})

    with source.open("r", encoding="utf-8", errors="strict") as stream:
        for number, raw in enumerate(stream, 1):
            line = raw.rstrip("\r\n")
            found = BLOB.fullmatch(line)
            if found:
                if active is not None:
                    reject("Missing END-BLOB before the next captured blob", active["line"])
                blob_name, count = found.group(1), int(found.group(2))
                active = {"line": number, "blob_name": blob_name, "bytes": count, "fnv1a64": found.group(3).lower(),
                          "context": dict(context), "data": bytearray(), "error": None}
                if blob_name == "SPIRV-BYTES-HEX" and (count < 20 or count > MAX_MODULE or count % 4):
                    active["error"] = f"Invalid or excessive SPIR-V byte count: {count}"
                elif blob_name != "SPIRV-BYTES-HEX" and count > MAX_SHADER_INPUT:
                    active["error"] = f"Excessive shader input byte count: {count}"
                continue
            # A bounded export may cut a blob and then continue with another capture. Do not attribute the
            # next complete module to the truncated capture's pipeline, session or shader stage.
            boundary = line.startswith(("----- ", "SCARLETNX-GPU-CAPTURE", "session=", "operation=", "kind=", "STAGE ", "BLOB "))
            if active is not None and boundary:
                reject("Missing END-BLOB before a capture/stage boundary", active["line"])
                active = None
            if active is not None:
                if line == f"END-BLOB name={active['blob_name']}":
                    data = bytes(active.pop("data"))
                    error = active.pop("error")
                    if not error and len(data) != active["bytes"]:
                        error = f"Byte count mismatch: expected {active['bytes']}, got {len(data)}"
                    if not error and fnv1a64(data) != active["fnv1a64"]:
                        error = "FNV-1a hash mismatch; exported bytes were changed or truncated"
                    is_spirv = active["blob_name"] == "SPIRV-BYTES-HEX"
                    if not error and is_spirv and data[:4] != b"\x03\x02\x23\x07":
                        error = "Not a little-endian SPIR-V module (unexpected magic)"
                    if error:
                        reject(error, active["line"])
                    else:
                        digest = hashlib.sha256(data).hexdigest()
                        kind = "spirv" if is_spirv else INPUT_NAMES[active["blob_name"]]
                        name = f"shader-{digest}.spv" if is_spirv else f"input-{kind}-{digest}.bin"
                        entries = written if is_spirv else written_inputs
                        key = digest if is_spirv else (kind, digest)
                        if key not in entries:
                            with (destination / name).open("xb") as output:
                                output.write(data)
                            entries[key] = name
                        active.update({"sha256": digest, "file": name, "kind": kind})
                        result["modules" if is_spirv else "shader_inputs"].append(active)
                    active = None
                    continue
                if not active["error"]:
                    if len(line) % 2 or not re.fullmatch(r"[0-9a-fA-F]+", line):
                        active["error"] = "Non-hex text interrupts the captured blob"
                    elif len(active["data"]) + len(line) // 2 > active["bytes"]:
                        active["error"] = "Blob contains more bytes than declared"
                    else:
                        active["data"].extend(bytes.fromhex(line))
                continue
            if line.startswith("----- "):
                context = {"section": line}
            elif line.startswith("SCARLETNX-GPU-CAPTURE"):
                context = {"section": context.get("section", ""), "capture_format": line}
            elif line.startswith("session="):
                context["session"] = line
            elif line.startswith("operation=") or line.startswith("kind="):
                context["operation"] = line
            elif line.startswith("STAGE "):
                context["stage"] = line
            elif line.startswith("SHADER-FAILURE "):
                context["shader_failure"] = line
            elif line.startswith(("reason=", "build=", "configuration=", "shader_info_bytes=", "code_coverage=", "replay=")):
                context[line.split("=", 1)[0]] = line
            if incomplete_marker(line):
                result["incomplete_markers"].append({"line": number, "message": line[:2048]})
    if active is not None:
        reject("End of file before END-BLOB", active["line"])
    result["unique_modules"] = len(written)
    result["unique_shader_inputs"] = len(written_inputs)
    with (destination / "index.json").open("x", encoding="utf-8") as output:
        json.dump(result, output, ensure_ascii=False, indent=2)
        output.write("\n")
    return result


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path, help="Exported .txt or a single capture-*.txt")
    parser.add_argument("--out", required=True, type=Path, help="New directory for .spv/.bin files and index.json")
    args = parser.parse_args()
    try:
        result = extract(args.log, args.out)
    except (OSError, UnicodeError, ValueError) as error:
        print(f"Extraction failed: {error}", file=sys.stderr)
        return 1
    print(f"Recovered {result['unique_modules']} unique SPIR-V modules from {len(result['modules'])} blobs; "
          f"{result['unique_shader_inputs']} unique failed shader input blobs; "
          f"{len(result['errors'])} errors; {len(result['incomplete_markers'])} incomplete markers. "
          f"Index: {args.out / 'index.json'}")
    if result["errors"]:
        return 1
    return 0 if result["modules"] or result["shader_inputs"] else 2


if __name__ == "__main__":
    raise SystemExit(main())
