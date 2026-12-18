#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Disk-boundary regression for the diagnostic SPIR-V extractor; no GPU or game data."""
import importlib.util
import json
from pathlib import Path
import struct
import tempfile

path = Path(__file__).resolve().parents[1] / "scripts" / "extract-harmony-gpu-captures.py"
spec = importlib.util.spec_from_file_location("capture_extract", path)
module = importlib.util.module_from_spec(spec)
spec.loader.exec_module(module)

data = struct.pack("<5I", 0x07230203, 0x00010600, 0, 1, 0)
blob = (f"BLOB name=SPIRV-BYTES-HEX bytes={len(data)} encoding=bytes-hex fnv1a64={module.fnv1a64(data)}\n"
        + data.hex() + "\nEND-BLOB name=SPIRV-BYTES-HEX\n")


def input_blob(name, value):
    return (f"BLOB name={name} bytes={len(value)} encoding=bytes-hex fnv1a64={module.fnv1a64(value)}\n"
            + (value.hex() + "\n" if value else "") + f"END-BLOB name={name}\n")


with tempfile.TemporaryDirectory(prefix="snx-capture-extract-") as temporary:
    root = Path(temporary)
    source = root / "export.txt"
    source.write_text("----- current-game/gpu-diagnostics/current/capture-003.txt -----\n"
                      "SCARLETNX-GPU-CAPTURE 1\nsession=7 sequence=3 slot=3 pid=12 tid=13\n"
                      "STAGE index=0 stage=16 module=1 entry=main\n" + blob + blob, encoding="utf-8")
    result = module.extract(source, root / "valid")
    assert result["unique_modules"] == 1 and len(result["modules"]) == 2 and not result["errors"]
    assert (root / "valid" / result["modules"][0]["file"]).read_bytes() == data
    assert result["modules"][0]["context"]["stage"].startswith("STAGE index=0")
    assert json.loads((root / "valid" / "index.json").read_text())["spirv_validation"] == "not_run"
    source.write_text(blob.replace(data.hex(), data[:-1].hex() + "01"), encoding="utf-8")
    result = module.extract(source, root / "corrupt")
    assert not result["modules"] and "hash mismatch" in result["errors"][0]["reason"]
    source.write_text(blob.split("END-BLOB")[0], encoding="utf-8")
    result = module.extract(source, root / "truncated")
    assert not result["modules"] and "before END-BLOB" in result["errors"][0]["reason"]
    source.write_text(blob.replace("bytes=20", "bytes=24"), encoding="utf-8")
    result = module.extract(source, root / "length")
    assert not result["modules"] and "Byte count mismatch" in result["errors"][0]["reason"]
    source.write_text("INCOMPLETE name=SPIRV-BYTES-HEX reason=capture_byte_cap\n", encoding="utf-8")
    result = module.extract(source, root / "omitted")
    assert not result["modules"] and len(result["incomplete_markers"]) == 1
    source.write_text("INCOMPLETE_marks_missing_data; begin_without_complete_may_mean_crash_or_currently_running\n"
                      "Capture absence, INCOMPLETE markers or missing completion records are diagnostic gaps.\n"
                      "capture_status=COMPLETE_INPUTS\n" + blob, encoding="utf-8")
    result = module.extract(source, root / "policy-not-an-error")
    assert len(result["modules"]) == 1 and not result["incomplete_markers"]
    source.write_text("capture_status=INCOMPLETE\n"
                      "gpu-diagnostics: INCOMPLETE reason=all_slots_in_flight\n"
                      "[  12.50] gpu-diagnostics: begin sequence=3 slot=2 tid=7 capture=INCOMPLETE flushed=yes\n"
                      "----- current-game/gpu-diagnostics/current/capture-003.txt (INCOMPLETE SNAPSHOT) -----\n"
                      "[EXPORT GAP: omitted=3 bytes]\n", encoding="utf-8")
    result = module.extract(source, root / "actual-incomplete-records")
    assert len(result["incomplete_markers"]) == 5
    source.write_text("----- capture-A -----\nsession=1\noperation=graphics hash=aaaaaaaa\n"
                      "STAGE index=0 stage=1 module=1 entry=main\n" + blob.split("END-BLOB")[0] +
                      "----- capture-B -----\nSCARLETNX-GPU-CAPTURE 1\nsession=2\n"
                      "operation=graphics hash=bbbbbbbb\nSTAGE index=0 stage=16 module=2 entry=main\n" + blob,
                      encoding="utf-8")
    result = module.extract(source, root / "recover-context")
    assert len(result["errors"]) == 1 and len(result["modules"]) == 1
    context = result["modules"][0]["context"]
    assert context["session"] == "session=2" and "bbbbbbbb" in context["operation"]
    assert "stage=16" in context["stage"] and "capture-B" in context["section"]
    # Guest code is a separate kind of evidence even if its bytes happen to look like a SPIR-V header. ABI blobs
    # may be empty (no constant-buffer reads); preserving that is different from losing the blob during export.
    guest = input_blob("MAXWELL-CODE-BYTES-HEX", data)
    initial = input_blob("SHADER-INITIAL-INFO-ABI-HEX", bytes(range(32)))
    empty = input_blob("SHADER-CBUF-READS-ABI-HEX", b"")
    source.write_text("----- capture-failed -----\nSCARLETNX-GPU-CAPTURE 1\nsession=3\n"
                      "operation=shader-translate-failed hash=123456789abcdef0\n"
                      "SHADER-FAILURE stage=4 isa=maxwell phase=runtime scan_bytes=16 stored_bytes=20 window_bytes=1048576\n"
                      "reason=untracked texture handle R10 of TEX.B\nconfiguration=maximal_reconvergence=0\n"
                      "shader_info_bytes=32 caps_bytes=0 key_bytes=0 cbuf_count=0 cbuf_bytes=0 native_endian=little pointer_bytes=8\n"
                      "code_coverage=scanner_prefix_with_lookahead; tail_outside_prefix_not_captured\n"
                      "replay=not_verified; initial_info_and_caps_are_native_ABI; external_cbuf_reads_need_replay\n"
                      + guest + initial + empty + guest + "capture_status=COMPLETE_SHADER_EVIDENCE\n"
                      "SHADER-TRANSLATE-FAILED sequence=1 driver_call=not_attempted\n", encoding="utf-8")
    result = module.extract(source, root / "guest-failure")
    assert not result["modules"] and not result["errors"] and not result["incomplete_markers"]
    assert result["unique_shader_inputs"] == 3 and len(result["shader_inputs"]) == 4
    item = result["shader_inputs"][0]
    assert item["kind"] == "maxwell-code" and (root / "guest-failure" / item["file"]).read_bytes() == data
    assert "stage=4" in item["context"]["shader_failure"] and "untracked" in item["context"]["reason"]
    assert "not_verified" in item["context"]["replay"] and item["file"].endswith(".bin")
    source.write_text(guest.replace(data.hex(), data[:-1].hex() + "01"), encoding="utf-8")
    result = module.extract(source, root / "guest-corrupt")
    assert not result["shader_inputs"] and "hash mismatch" in result["errors"][0]["reason"]
    source.write_text("operation=shader-translate-failed hash=111\n" + guest.split("END-BLOB")[0] +
                      "----- capture-driver -----\nSCARLETNX-GPU-CAPTURE 1\nsession=4\n"
                      "operation=graphics hash=222\nSTAGE index=0 stage=16 module=3 entry=main\n" + blob,
                      encoding="utf-8")
    result = module.extract(source, root / "guest-cut-before-driver")
    assert len(result["errors"]) == 1 and not result["shader_inputs"] and len(result["modules"]) == 1
    assert "222" in result["modules"][0]["context"]["operation"]
    assert "shader_failure" not in result["modules"][0]["context"]
    source.write_text("BLOB name=MAXWELL-CODE-BYTES-HEX bytes=1048577 encoding=bytes-hex fnv1a64=0000000000000000\n"
                      "END-BLOB name=MAXWELL-CODE-BYTES-HEX\n"
                      "gpu-diagnostics: shader_failure sequence=1 slot=0 stage=4 capture=INCOMPLETE flushed=yes\n",
                      encoding="utf-8")
    result = module.extract(source, root / "guest-size-cap")
    assert not result["shader_inputs"] and "Excessive" in result["errors"][0]["reason"]
    assert len(result["incomplete_markers"]) == 1
    try:
        module.extract(source, root / "valid")
    except FileExistsError:
        pass
    else:
        raise AssertionError("Existing evidence directory was reused")
print("PASS: 13 GPU capture extraction scenarios (SPIR-V and guest-byte fidelity, deduplication, corruption, truncation, omissions, policy text, incomplete records, context recovery, caps, empty ABI blobs, reuse)")
