#!/usr/bin/env python3
"""Check real ARM64 OHOS SDK file arguments in host rendezvous tests, including the 0.1.4 regression.

This is NOT ARM64 execution or a HongMeng kernel test. The SDK preprocessor supplies target O_* constants;
the real production backend uses those constants on an x86-64 Linux host. A strict openat adapter checks
the target arguments before converting a validated request to host flags. Host ISB remains a test fence.
The unchanged 56448ab backend must fail normal preparation with task.open EINVAL, while the repaired
backend must pass the same normal case and every existing rendezvous scenario.
"""
from __future__ import annotations

import argparse
import ast
import hashlib
import json
import operator
import os
from pathlib import Path
import re
import subprocess

from harmony_publish_rendezvous import SCENARIOS, proc_diagnostic_result


FILE_FLAGS = (
    "O_RDONLY", "O_WRONLY", "O_RDWR", "O_ACCMODE", "O_CREAT", "O_EXCL", "O_NOCTTY", "O_TRUNC",
    "O_APPEND", "O_NONBLOCK", "O_DSYNC", "O_ASYNC", "O_DIRECT", "O_LARGEFILE", "O_DIRECTORY",
    "O_NOFOLLOW", "O_CLOEXEC", "O_SYNC", "O_PATH", "O_TMPFILE", "O_NOATIME", "AT_FDCWD",
)
BACKEND = "src/common/cpu/recompiler/loader/code_publish_ohos.c"
HOST_SOURCES = ["tests/harmony_publish_rendezvous.c", "src/common/platform/vm.c", "src/common/utilities/base.c",
                "src/common/cpu/recompiler/loader/code_memory_ohos.c"]
ADAPTER_REPORT = re.compile(
    r"target file ABI: task_opens=(\d+) status_opens=(\d+) rejected=(\d+) "
    r"last_flags=(0x[0-9a-f]+) expected=(0x[0-9a-f]+)"
)


def c_integer(expression: str) -> int:
    """Evaluate only preprocessed integer operations; never execute C/header text as Python code."""
    def literal(match: re.Match[str]) -> str:
        value = re.sub(r"[uUlL]+$", "", match.group())
        base = 16 if value.lower().startswith("0x") else 8 if len(value) > 1 and value[0] == "0" else 10
        return str(int(value, base))

    expression = re.sub(r"\b(?:0[xX][0-9a-fA-F]+|[0-9]+)[uUlL]*\b", literal, expression)
    binary = {ast.BitOr: operator.or_, ast.BitAnd: operator.and_, ast.BitXor: operator.xor,
              ast.LShift: operator.lshift, ast.RShift: operator.rshift, ast.Add: operator.add,
              ast.Sub: operator.sub}
    unary = {ast.USub: operator.neg, ast.UAdd: operator.pos, ast.Invert: operator.invert}

    def visit(node: ast.AST) -> int:
        if isinstance(node, ast.Constant) and type(node.value) is int:
            return node.value
        if isinstance(node, ast.BinOp) and type(node.op) in binary:
            return binary[type(node.op)](visit(node.left), visit(node.right))
        if isinstance(node, ast.UnaryOp) and type(node.op) in unary:
            return unary[type(node.op)](visit(node.operand))
        raise ValueError(f"Unsupported target integer expression: {expression!r}")

    return visit(ast.parse(expression.strip(), mode="eval").body)


def run(command: list[str], repo: Path, timeout: int = 120, env: dict[str, str] | None = None) -> dict:
    try:
        result = subprocess.run(command, cwd=repo, env=env, text=True, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, timeout=timeout)
        return {"command": command, "exit": result.returncode, "output": result.stdout}
    except subprocess.TimeoutExpired as error:
        output = error.stdout.decode(errors="replace") if isinstance(error.stdout, bytes) else error.stdout
        return {"command": command, "exit": "timeout", "output": output or ""}


def adapter_result(item: dict) -> dict | None:
    match = ADAPTER_REPORT.search(item["output"])
    if not match:
        return None
    return dict(zip(("task_opens", "status_opens", "rejected", "last_flags", "expected_flags"),
                    (int(value, 0) for value in match.groups())))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--out", type=Path, required=True)
    parser.add_argument("--sdk", type=Path, required=True, help="Native OHOS SDK root containing llvm/ and sysroot/")
    parser.add_argument("--cc", default="cc", help="x86-64 Linux host C compiler")
    parser.add_argument("--baseline-ref", default="56448ab", help="Git revision containing the known 0.1.4 bug")
    parser.add_argument("--baseline-source", type=Path,
                        help="Exact saved 0.1.4 code_publish_ohos.c for a source archive without Git history")
    args = parser.parse_args()
    repo = Path(__file__).resolve().parent.parent
    out, sdk = args.out.resolve(), args.sdk.resolve()
    out.mkdir(parents=True, exist_ok=True)
    target = [str(sdk / "llvm/bin/clang"), "--target=aarch64-linux-ohos", f"--sysroot={sdk / 'sysroot'}"]
    report = {
        "scope": "Real ARM64 OHOS SDK preprocessing/layout compilation and target file-flag semantics in a "
                 "host syscall adapter. Real host threads/signals/futex/proc; x86-64 generated code; host ISB "
                 "fence. Does not validate ARM64 instruction execution, HongMeng permissions, or a physical phone.",
        "sdk": str(sdk), "baseline_ref": args.baseline_ref, "scenarios": [], "passed": False,
        "sources": {name: hashlib.sha256((repo / name).read_bytes()).hexdigest() for name in
                    [BACKEND, *HOST_SOURCES, "tests/harmony_file_abi_adapter.h",
                     "tests/harmony_file_abi.py", "tests/harmony_publish_rendezvous.py"]},
    }
    env = dict(os.environ, ASAN_OPTIONS="detect_leaks=0:halt_on_error=1", UBSAN_OPTIONS="halt_on_error=1")

    def require(item: dict, description: str) -> None:
        if item["exit"] != 0:
            raise RuntimeError(f"{description} failed: {item['output']}")

    def build(backend: Path, binary: Path) -> dict:
        # Only the publisher and its adapter see target file constants. Other host support TUs keep
        # their normal libc feature macros and ABI; pre-including fcntl.h globally would change them.
        directory = out / (binary.name + "-objects")
        directory.mkdir(exist_ok=True)
        flags = ["-std=gnu2x", "-O1", "-g", "-Isrc", "-I", str(out), "-Wall", "-Wextra", "-Werror",
                 "-Wno-error=format-truncation", "-DSNX_OHOS_PUBLISH_TEST", "-ffunction-sections",
                 "-fdata-sections", "-fsanitize=address,undefined", "-fno-omit-frame-pointer"]
        result = {"steps": [], "exit": 0, "output": ""}
        objects = []
        for index, source in enumerate([*HOST_SOURCES, str(backend)]):
            obj = directory / f"{index}_{Path(source).stem}.o"
            adapter = ["-include", str(repo / "tests/harmony_file_abi_adapter.h")] if index == 0 or Path(source) == backend else []
            step = run([args.cc, *flags, *adapter, "-c", source, "-o", str(obj)], repo)
            result["steps"].append(step)
            result["output"] += step["output"]
            if step["exit"] != 0:
                result["exit"] = step["exit"]
                return result
            objects.append(str(obj))
        step = run([args.cc, "-fsanitize=address,undefined", *objects, "-Wl,--gc-sections",
                    "-Wl,--wrap=syscall,--wrap=snx_vm_flush_code,--wrap=sigaction,--wrap=mmap,--wrap=mprotect",
                    "-pthread", "-o", str(binary)], repo)
        result["steps"].append(step)
        result["exit"] = step["exit"]
        result["output"] += step["output"]
        return result

    try:
        metadata = sdk / "oh-uni-package.json"
        if metadata.exists():
            report["sdk_metadata"] = json.loads(metadata.read_text())
        headers = ["fcntl.h", "aarch64-linux-ohos/bits/fcntl.h", "aarch64-linux-ohos/bits/dirent.h"]
        report["sdk_header_sha256"] = {
            name: hashlib.sha256((sdk / "sysroot/usr/include" / name).read_bytes()).hexdigest() for name in headers
        }
        probe = out / "target_flags.c"
        probe.write_text("#define _GNU_SOURCE\n#include <fcntl.h>\n" +
                         "".join(f"SNX_ABI_VALUE_{name} = {name};\n" for name in FILE_FLAGS))
        preprocessed = run([*target, "-E", "-P", str(probe)], repo)
        report["preprocess"] = {key: value for key, value in preprocessed.items() if key != "output"}
        (out / "target_flags.i").write_text(preprocessed["output"])
        require(preprocessed, "Target SDK preprocessing")
        expanded = dict(re.findall(r"^SNX_ABI_VALUE_([A-Z_]+)\s*=\s*(.+);$", preprocessed["output"], re.MULTILINE))
        values = {name: c_integer(expanded[name]) for name in FILE_FLAGS}
        report["target_flags"] = values
        report["target_flag_expressions"] = {name: expanded[name] for name in FILE_FLAGS}
        (out / "harmony_file_abi_values.h").write_text(
            "/* Generated from the real ARM64 OHOS SDK preprocessor. Test-only; do not ship. */\n" +
            "".join(f"#define SNX_OHOS_{name} ({value})\n" for name, value in values.items()))

        # Include the real production TU so these assertions cannot validate an unused copy of its structure.
        layout = out / "target_layout.c"
        layout.write_text(f'#include {json.dumps(str(repo / BACKEND))}\n#include <dirent.h>\n' +
                          "".join(f'_Static_assert(offsetof(KernelDirent, {member}) == offsetof(struct dirent, {sdk_member}), '
                                  f'"getdents64 {member} target offset");\n'
                                  for member, sdk_member in [("inode", "d_ino"), ("offset", "d_off"),
                                                            ("record_length", "d_reclen"), ("type", "d_type"),
                                                            ("name", "d_name")]) +
                          '_Static_assert(sizeof(((struct dirent*)0)->d_ino) == sizeof(uint64_t), "64-bit inode ABI");\n'
                          '_Static_assert(sizeof(((struct dirent*)0)->d_off) == sizeof(int64_t), "64-bit offset ABI");\n'
                          '_Static_assert(offsetof(KernelDirent, name) == 19, "getdents64 name offset");\n'
                          '_Static_assert(_Alignof(KernelDirent) == _Alignof(struct dirent), "getdents64 alignment");\n')
        report["target_layout_compile"] = run([*target, "-std=gnu2x", "-O1", "-Isrc", "-Wall", "-Wextra", "-Werror",
                                               "-Wno-constant-logical-operand",
                                               "-c", str(layout), "-o", str(out / "target_layout.o")], repo)
        require(report["target_layout_compile"], "Production getdents64 target layout assertions")

        if args.baseline_source:
            baseline = {"output": args.baseline_source.resolve().read_text(), "exit": 0}
        else:
            baseline = run(["git", "show", f"{args.baseline_ref}:{BACKEND}"], repo)
            require(baseline, "Known-bad backend retrieval; --baseline-source accepts the saved source without Git history")
        old_source = out / "baseline_code_publish_ohos.c"
        old_source.write_text(baseline["output"])
        report["baseline_sha256"] = hashlib.sha256(old_source.read_bytes()).hexdigest()
        report["baseline_compile"] = build(old_source, out / "baseline")
        require(report["baseline_compile"], "Known-bad backend host build")
        negative = run([str(out / "baseline"), "normal"], repo, timeout=20, env=env)
        negative["adapter"] = adapter_result(negative)
        rejected = negative["adapter"]
        negative["expected_failure"] = bool(
            negative["exit"] == 1 and "task.open failed: errno=22" in negative["output"] and rejected and
            rejected["rejected"] > 0 and rejected["task_opens"] == 0 and
            rejected["last_flags"] & values["O_DIRECT"] and
            not rejected["last_flags"] & values["O_DIRECTORY"] and
            rejected["expected_flags"] == values["O_RDONLY"] | values["O_CLOEXEC"] | values["O_DIRECTORY"])
        report["negative_baseline"] = negative
        print(f"56448ab normal rejects wrong target flags: {'PASS' if negative['expected_failure'] else 'FAIL'}", flush=True)
        if not negative["expected_failure"]:
            raise RuntimeError("The adapter did not reproduce the known-bad task.open EINVAL regression")

        report["fixed_compile"] = build(repo / BACKEND, out / "rendezvous")
        require(report["fixed_compile"], "Current production backend host build")
        for name in SCENARIOS:
            item = run([str(out / "rendezvous"), name], repo, timeout=20, env=env)
            item["name"] = name
            item["adapter"] = adapter_result(item)
            item["diagnostic"] = proc_diagnostic_result(name, item["output"])
            item["passed"] = bool(item["exit"] == 0 and item["adapter"] and not item["adapter"]["rejected"]
                                  and item["diagnostic"]["passed"])
            if name == "normal":
                item["passed"] = bool(item["passed"] and item["adapter"]["task_opens"] and item["adapter"]["status_opens"])
            report["scenarios"].append(item)
            print(f"ARM64 file arguments / host {name}: {'PASS' if item['passed'] else 'FAIL'}", flush=True)
        report["passed"] = len(report["scenarios"]) == len(SCENARIOS) and all(item["passed"] for item in report["scenarios"])
    except (OSError, ValueError, KeyError, RuntimeError) as error:
        report["error"] = str(error)
        print(f"FAIL: {error}", flush=True)
    (out / "results.json").write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n")
    print(f"Report: {out / 'results.json'}")
    return 0 if report["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
