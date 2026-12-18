#!/usr/bin/env python3
"""Run the actual OHOS loader's anonymous W^X regression and its known-bad file-backed baseline.

Real Linux x86-64 mapping, ELF relocation, generated-function execution and concurrent old code; injected
mapping policy/failures and publication outcomes. This is not an ARM64/HongMeng device or game test.
"""
from __future__ import annotations
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess

BACKEND = "src/common/cpu/recompiler/loader/code_loader.c"
SOURCES = [
    "tests/harmony_code_publish.c",
    "src/common/cpu/recompiler/loader/code_memory_ohos.c",
    "src/common/cpu/recompiler/object/elf_object.c",
    "src/common/cpu/recompiler/object/link.c",
    "src/common/cpu/recompiler/object/link_coff.c",
    "src/common/cpu/recompiler/loader/code_loader_coff.c",
    "src/common/cpu/recompiler/loader/gdb_jit.c",
    "src/common/platform/vm.c",
    "src/common/utilities/base.c",
]


def run(command: list[str], repo: Path, env: dict[str, str], timeout: int = 120) -> dict:
    try:
        result = subprocess.run(command, cwd=repo, env=env, text=True, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, timeout=timeout)
        return {"command": command, "exit": result.returncode, "output": result.stdout}
    except subprocess.TimeoutExpired as error:
        output = error.stdout.decode(errors="replace") if isinstance(error.stdout, bytes) else error.stdout
        return {"command": command, "exit": "timeout", "output": output or ""}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--cc", default="cc")
    parser.add_argument("--baseline-ref", default="4919e58")
    parser.add_argument("--baseline-source", type=Path, help="Exact saved 0.1.5 code_loader.c, for use without Git history")
    args = parser.parse_args()
    repo = Path(__file__).resolve().parent.parent
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ, ASAN_OPTIONS="detect_leaks=0:halt_on_error=1", UBSAN_OPTIONS="halt_on_error=1")
    tracked = [*SOURCES, BACKEND, "src/common/cpu/recompiler/loader/code_loader_int.h",
               "src/common/cpu/recompiler/loader/code_memory_ohos.h", "tests/harmony_code_memory.py"]
    report = {"scope": __doc__, "passed": False, "phone_execution": False,
              "source_sha256": {name: hashlib.sha256((repo / name).read_bytes()).hexdigest() for name in tracked},
              "sanitizers": {"address": True, "undefined_behavior": True, "leak": False},
              "faults": ["prepare", "reserve", "begin-code with partial protection change",
                         "begin-rodata with partial protection change", "seal-code", "seal-rodata", "data-protect",
                         "publish", "publish plus rollback failure", "all-execution denied"],
              "behavior": ["file-backed executable requests denied", "real relocated ELF function executes",
                           "cross-load call and read-only-data reference", "concurrent old-code execution",
                           "no WRITE or removed EXEC on old pages", "no RWX", "page-separated tiny batches",
                           "no output address/symbol/used on failed load", "unpublished-page rollback and retry",
                           "rollback-failure disables future loads", "capacity boundary", "separately measured runtime/main exceeds 64 KiB with padding",
                           "RODATA-only and empty loads", "descriptor/mapping cleanup"]}
    flags = [args.cc, "-std=gnu2x", "-O1", "-g", "-Isrc", "-Wall", "-Wextra", "-Werror",
             "-Wno-error=format-truncation", "-ffunction-sections", "-fdata-sections",
             "-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
    link = ["-Wl,--gc-sections", "-Wl,--wrap=syscall,--wrap=mmap,--wrap=mprotect,--wrap=munmap,--wrap=close,--wrap=snx_vm_flush_code",
            "-pthread"]
    try:
        if args.baseline_source:
            baseline = args.baseline_source.resolve().read_text()
        else:
            result = run(["git", "show", f"{args.baseline_ref}:{BACKEND}"], repo, env)
            if result["exit"] != 0:
                raise RuntimeError("Baseline retrieval failed; use --baseline-source with the saved 0.1.5 source")
            baseline = result["output"]
        old_source = out / "legacy_code_loader.c"
        old_source.write_text(baseline)
        report["baseline_ref"] = args.baseline_ref
        report["baseline_sha256"] = hashlib.sha256(old_source.read_bytes()).hexdigest()
        report["baseline_compile"] = run([*flags, '-DSNX_CODE_LOADER_SOURCE="' + str(old_source) + '"',
                                           *SOURCES, *link, "-o", str(out / "baseline")], repo, env)
        if report["baseline_compile"]["exit"] != 0:
            raise RuntimeError("Known-bad loader could not be compiled")
        report["negative_baseline"] = run([str(out / "baseline"), "legacy-memfd-baseline"], repo, env, 35)
        report["negative_baseline"]["expected_refusal_verified"] = (
            report["negative_baseline"]["exit"] == 0 and "PASS: legacy baseline:" in report["negative_baseline"]["output"]
            and "mmap executable view" in report["negative_baseline"]["output"]
            and "errno=13" in report["negative_baseline"]["output"])
        if not report["negative_baseline"]["expected_refusal_verified"]:
            raise RuntimeError("Known-bad actual loader did not reproduce expected file-backed RX EACCES")
        print("Actual 0.1.5 loader / denied file-backed RX: expected failure verified", flush=True)
        report["fixed_compile"] = run([*flags, *SOURCES, *link, "-o", str(out / "code-memory")], repo, env)
        if report["fixed_compile"]["exit"] != 0:
            raise RuntimeError("Current loader could not be compiled")
        report["fixed_run"] = run([str(out / "code-memory")], repo, env, 35)
        match = re.search(r"PASS: (\d+) checks, 0 failures;", report["fixed_run"]["output"])
        report["checks"] = int(match.group(1)) if match else 0
        report["passed"] = bool(report["fixed_run"]["exit"] == 0 and match)
        if not report["passed"]:
            raise RuntimeError("Current loader memory regression failed")
        for name, digest in report["source_sha256"].items():
            if hashlib.sha256((repo / name).read_bytes()).hexdigest() != digest:
                raise RuntimeError("Source changed during compilation/run: " + name)
    except (OSError, ValueError, RuntimeError) as error:
        report["passed"] = False
        report["error"] = str(error)
        print("FAIL:", error)
        for name in ("baseline_compile", "negative_baseline", "fixed_compile", "fixed_run"):
            item = report.get(name, {})
            if item.get("exit", 0) != 0:
                print(name, item.get("output", "")[-8000:])
    (out / "results.json").write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n")
    print("PASS" if report["passed"] else "FAIL", "checks", report.get("checks", 0), "report", out / "results.json")
    return 0 if report["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
