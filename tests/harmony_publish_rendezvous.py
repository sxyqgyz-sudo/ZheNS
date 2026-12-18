#!/usr/bin/env python3
"""Build and run the real host rendezvous checks; never reports ARM64 device execution."""
from __future__ import annotations
import argparse
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess


PROC_SCENARIOS = ["proc_namespace", "proc_namespace_thread", "proc_same_namespace", "proc_missing_namespace", "proc_bad_tgid",
                  "proc_bad_namespace_head", "proc_bad_namespace_depth", "proc_ambiguous_namespace",
                  "proc_bad_thread_self", "proc_duplicate_tid", "proc_disappearing_entry", "proc_self_only", "proc_empty", "proc_partial",
                  "proc_drop_delivery", "proc_reject_pid", "proc_reject_code", "proc_reject_token",
                  "proc_zero_pid", "proc_zero_code", "proc_zero_token", "proc_zero_epoch", "proc_zero_tid",
                  "proc_zero_process"]
SCENARIOS = ["normal", "blocked", "transient_blocked", "task_denied", "dents_error", "status_error", "send_error",
             "incomplete", "bad_count", "occupied", "replaced", "probe", "sync_core", "sync_failure",
             "dents_eintr", "status_eintr", "wait_error", "wake_error", "late_signal", "query_unavailable",
             "register_denied", "churn", "logical_handler", "probe_execute_denied", "probe_file_execute_denied",
             *PROC_SCENARIOS]


def proc_diagnostic_result(scenario: str, output: str) -> dict:
    """Check the actual post-release stderr record, independently of the shorter UI error buffer."""
    if scenario == "proc_zero_pid":
        lines = [line for line in output.splitlines()
                 if line.startswith("HarmonyOS code publish: backend=") and ", complete," in line]
        fields = [dict(re.findall(r"([A-Za-z_]+)=([^,\s]+)", line)) for line in lines]
        try:
            passed = len(fields) == 3 and all(int(item["synchronized_threads"]) == 2 for item in fields)
            passed = passed and all(int(item["handler_zero_sender_seen"]) >= 2 for item in fields[:2])
            passed = passed and int(fields[2]["handler_zero_sender_seen"]) == 0
            passed = passed and "HarmonyOS code publish diagnostics:" not in output
            return {"required": True, "passed": passed, "fields": fields}
        except (KeyError, ValueError, IndexError) as error:
            return {"required": True, "passed": False, "reason": str(error), "fields": fields}
    if scenario not in PROC_SCENARIOS or scenario in ("proc_namespace", "proc_namespace_thread", "proc_same_namespace", "proc_disappearing_entry"):
        return {"required": False, "passed": True}
    lines = [line for line in output.splitlines() if line.startswith("HarmonyOS code publish diagnostics:")]
    if len(lines) != 1:
        return {"required": True, "passed": False, "reason": f"Expected one failure diagnostic, got {len(lines)}"}
    fields = dict(re.findall(r"([A-Za-z_]+)=([^,\s]+)", lines[0]))
    required = ("stage", "operation", "path", "proc_tid", "pending_tid", "proc_pid", "syscall_pid",
                "namespace_index", "namespace_levels", "rounds", "task_count", "slots", "queue_ok",
                "queue_esrch", "acknowledged", "Threads", "live_pending", "handler_entered", "handler_rejected",
                "reject_reason", "reject_tid", "reject_code", "reject_pid", "reject_token", "handler_zero_sender_seen")
    missing = [name for name in required if name not in fields]
    if missing:
        return {"required": True, "passed": False, "missing": missing, "fields": fields}
    try:
        queued, entered, rejected, ack = (int(fields[name], 0)
                                          for name in ("queue_ok", "handler_entered", "handler_rejected", "acknowledged"))
        task_count = int(fields["task_count"])
        passed = True
        if scenario in ("proc_self_only", "proc_empty"):
            passed = queued == entered == rejected == ack == 0 and task_count == (1 if scenario == "proc_self_only" else 0)
        elif scenario == "proc_partial":
            passed = queued > 0 and entered > 0 and ack > 0 and int(fields["Threads"]) > ack + 1
        elif scenario == "proc_drop_delivery":
            passed = queued >= 2 and entered == rejected == ack == 0 and int(fields["live_pending"]) >= 2
        elif scenario in ("proc_reject_pid", "proc_reject_code", "proc_reject_token"):
            reason = {"proc_reject_pid": "sender", "proc_reject_code": "code", "proc_reject_token": "token"}[scenario]
            passed = queued >= 2 and entered >= 2 and rejected >= 2 and ack == 0 and fields["reject_reason"] == reason
        elif scenario.startswith("proc_zero_"):
            reason = {"proc_zero_code": "code", "proc_zero_token": "token", "proc_zero_epoch": "epoch",
                      "proc_zero_tid": "thread", "proc_zero_process": "sender"}[scenario]
            passed = queued >= 2 and entered >= 2 and rejected >= 2 and ack == 0 and fields["reject_reason"] == reason
            passed = passed and int(fields["reject_pid"]) == 0 and int(fields["handler_zero_sender_seen"]) >= 2
        else:
            passed = fields["stage"].startswith("identity.") and queued == 0
        return {"required": True, "passed": passed, "fields": fields}
    except ValueError as error:
        return {"required": True, "passed": False, "reason": str(error), "fields": fields}


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--cc", default="cc")
    args = parser.parse_args()
    repo = Path(__file__).resolve().parent.parent
    out = args.out.resolve()
    out.mkdir(parents=True, exist_ok=True)
    sources = [
        "tests/harmony_publish_rendezvous.c",
        "src/common/cpu/recompiler/loader/code_publish_ohos.c",
        "src/common/cpu/recompiler/loader/code_memory_ohos.c",
        "src/common/platform/vm.c",
        "src/common/utilities/base.c",
    ]
    compiler = subprocess.run([args.cc, "--version"], text=True, stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, timeout=10)
    # Generated test/probe instructions have no compiler-emitted function-type prefix. Keep ASan and the
    # remaining UBSan checks, but do not make Clang inspect metadata before an arbitrary generated-code address.
    sanitizer_options = ["-fno-sanitize=function"] if "clang" in compiler.stdout.lower() else []
    command = [args.cc, "-std=gnu2x", "-O1", "-g", "-Isrc", "-Wall", "-Wextra", "-Werror", "-Wno-error=format-truncation",
               "-DSNX_OHOS_PUBLISH_TEST", "-ffunction-sections", "-fdata-sections",
               "-fsanitize=address,undefined", *sanitizer_options, "-fno-omit-frame-pointer", *sources,
               "-Wl,--gc-sections", "-Wl,--wrap=syscall,--wrap=snx_vm_flush_code,--wrap=sigaction,--wrap=mmap,--wrap=mprotect", "-pthread",
               "-o", str(out / "rendezvous")]
    compile_result = subprocess.run(command, cwd=repo, text=True, stdout=subprocess.PIPE,
                                    stderr=subprocess.STDOUT, timeout=120)
    report = {
        "scope": "Real host pthread/signals/futex/proc/dual aliases, anonymous W^X probe and x86-64 generated code; "
                 "OHOS membarrier results injected and ARM64 ISB replaced by host fence. No device claim.",
        "sources": {name: hashlib.sha256((repo / name).read_bytes()).hexdigest() for name in sources},
        "compiler": compiler.stdout,
        "compile_command": command, "compile_exit": compile_result.returncode,
        "compile_output": compile_result.stdout, "scenarios": [],
    }
    env = dict(os.environ, ASAN_OPTIONS="detect_leaks=0:halt_on_error=1", UBSAN_OPTIONS="halt_on_error=1")
    if compile_result.returncode == 0:
        for name in SCENARIOS:
            try:
                run = subprocess.run([str(out / "rendezvous"), name], cwd=repo, env=env, text=True,
                                     stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=20)
                item = {"name": name, "exit": run.returncode, "output": run.stdout}
            except subprocess.TimeoutExpired as error:
                item = {"name": name, "exit": "timeout", "output": str(error.stdout)}
            item["diagnostic"] = proc_diagnostic_result(name, item["output"])
            item["passed"] = item["exit"] == 0 and item["diagnostic"]["passed"]
            report["scenarios"].append(item)
            print(f"{name}: {'PASS' if item['passed'] else 'FAIL'}", flush=True)
    report["passed"] = compile_result.returncode == 0 and len(report["scenarios"]) == len(SCENARIOS) and all(
        item["passed"] for item in report["scenarios"])
    (out / "results.json").write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n")
    if compile_result.returncode:
        print(compile_result.stdout)
    print(f"Report: {out / 'results.json'}")
    return 0 if report["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
