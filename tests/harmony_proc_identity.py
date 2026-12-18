#!/usr/bin/env python3
"""Exercise proc/syscall PID namespace consistency with real host threads and signals.

The proc view exposes reversible outer IDs while the real host signal syscalls still require real host IDs.
This is a controlled behavioral model, NOT a reproduction of an identified HongMeng kernel implementation.
The exact 0.1.6 source must fail the translated-ID model; the current backend must validate and normalize it.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess

from harmony_publish_rendezvous import PROC_SCENARIOS, proc_diagnostic_result


BACKEND = "src/common/cpu/recompiler/loader/code_publish_ohos.c"
SOURCES = ["tests/harmony_publish_rendezvous.c", "src/common/cpu/recompiler/loader/code_memory_ohos.c",
           "src/common/platform/vm.c", "src/common/utilities/base.c"]


def run(command: list[str], repo: Path, env: dict[str, str], timeout: int = 120) -> dict:
    try:
        p = subprocess.run(command, cwd=repo, env=env, text=True, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, timeout=timeout)
        return {"command": command, "exit": p.returncode, "output": p.stdout}
    except subprocess.TimeoutExpired as e:
        output = e.stdout.decode(errors="replace") if isinstance(e.stdout, bytes) else e.stdout
        return {"command": command, "exit": "timeout", "output": output or ""}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--cc", default="cc")
    parser.add_argument("--baseline-ref", default="ba3ecf3")
    parser.add_argument("--baseline-source", type=Path,
                        help="Exact saved 0.1.6 code_publish_ohos.c for source archives without Git history")
    args = parser.parse_args()
    repo = Path(__file__).resolve().parent.parent
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    env = dict(os.environ, ASAN_OPTIONS="detect_leaks=0:halt_on_error=1", UBSAN_OPTIONS="halt_on_error=1")
    report = {"scope": "Controlled outer-proc / inner-syscall PID namespace model with real x86-64 Linux "
              "threads, signals, futexes, status files, executable mappings and generated functions. "
              "OHOS membarrier results are injected; ARM64 ISB is a host fence. "
              "Does not establish the target phone's root cause or validate HongMeng/ARM64 execution.",
              "phone_execution": False, "passed": False, "scenarios": [],
              "source_sha256": {name: hashlib.sha256((repo / name).read_bytes()).hexdigest()
                                for name in [BACKEND, *SOURCES, "tests/harmony_proc_identity.py",
                                             "tests/harmony_publish_rendezvous.py"]},
              "sanitizers": {"address": True, "undefined_behavior": True, "leak": False}}

    def build(backend: Path, binary: Path) -> dict:
        command = [args.cc, "-std=gnu2x", "-O1", "-g", "-Isrc", "-Wall", "-Wextra", "-Werror",
                   "-Wno-error=format-truncation", "-DSNX_OHOS_PUBLISH_TEST", "-ffunction-sections",
                   "-fdata-sections", "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
                   *SOURCES, str(backend), "-Wl,--gc-sections",
                   "-Wl,--wrap=syscall,--wrap=snx_vm_flush_code,--wrap=sigaction,--wrap=mmap,--wrap=mprotect",
                   "-pthread", "-o", str(binary)]
        return run(command, repo, env)

    try:
        if args.baseline_source:
            source = args.baseline_source.resolve().read_text()
        else:
            original = run(["git", "show", f"{args.baseline_ref}:{BACKEND}"], repo, env)
            if original["exit"]:
                raise RuntimeError("Baseline retrieval failed; use --baseline-source with the saved 0.1.6 source")
            source = original["output"]
        baseline_source = out / "baseline_code_publish_ohos_0.1.6.c"
        baseline_source.write_text(source)
        report["baseline_ref"] = args.baseline_ref
        report["baseline_sha256"] = hashlib.sha256(baseline_source.read_bytes()).hexdigest()
        report["baseline_compile"] = build(baseline_source, out / "baseline")
        if report["baseline_compile"]["exit"]:
            raise RuntimeError("Baseline compile failed: " + report["baseline_compile"]["output"])
        negative = run([str(out / "baseline"), "proc_namespace"], repo, env, timeout=20)
        outer = re.search(r"proc model: .*queue_outer=(\d+).*queue_delivered=(\d+)", negative["output"])
        negative["expected_failure"] = bool(
            negative["exit"] == 1 and outer and int(outer.group(1)) > 0 and int(outer.group(2)) == 0 and
            "acknowledged=0" in negative["output"] and "errno=110" in negative["output"] and
            ("proc.deadline" in negative["output"] or "rendezvous.timeout" in negative["output"]) and
            "normal publication succeeds after the modeled fault is removed" not in negative["output"])
        report["negative_baseline"] = negative
        print("0.1.6 untranslated proc IDs: " + ("EXPECTED FAILURE" if negative["expected_failure"] else "FAIL"), flush=True)
        if not negative["expected_failure"]:
            raise RuntimeError("The controlled model did not reproduce the old namespace assumption")
        report["fixed_compile"] = build(repo / BACKEND, out / "rendezvous")
        if report["fixed_compile"]["exit"]:
            raise RuntimeError("Current compile failed: " + report["fixed_compile"]["output"])
        for name in PROC_SCENARIOS:
            item = run([str(out / "rendezvous"), name], repo, env, timeout=20)
            item["name"] = name
            item["diagnostic"] = proc_diagnostic_result(name, item["output"])
            item["passed"] = item["exit"] == 0 and item["diagnostic"]["passed"]
            report["scenarios"].append(item)
            print(f"{name}: {'PASS' if item['passed'] else 'FAIL'}", flush=True)
        report["passed"] = len(report["scenarios"]) == len(PROC_SCENARIOS) and all(x["passed"] for x in report["scenarios"])
        report["checks"] = sum(int(m.group(1)) for x in report["scenarios"]
                               for m in [re.search(r"PASS: .*?: (\d+) checks", x["output"])] if m)
    except (OSError, ValueError, RuntimeError) as e:
        report["error"] = str(e)
        print("FAIL: " + str(e), flush=True)
    # The record describes exactly the files that were compiled; reject concurrent source changes.
    mismatches = [name for name, digest in report["source_sha256"].items()
                  if hashlib.sha256((repo / name).read_bytes()).hexdigest() != digest]
    if mismatches:
        report["passed"] = False
        report["changed_during_run"] = mismatches
    (out / "results.json").write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n")
    print(f"Report: {out / 'results.json'}")
    return 0 if report["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
