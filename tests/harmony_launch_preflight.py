#!/usr/bin/env python3
"""Exercise the production OHOS launch gate and GUI error decisions on Linux with injected publication outcomes.

Generated headers/SDL headers from build-harmony are required. This does not run the ARM64 probe, a game, an
ArkTS surface or a phone; the separate code-publication suite and device validation cover those boundaries.
"""
from __future__ import annotations

import argparse
import concurrent.futures
import hashlib
import json
import os
from pathlib import Path
import re
import subprocess
import sys


def main() -> int:
    root = Path(__file__).resolve().parents[1]
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", type=Path, default=root.parent / "verification" / "launch-preflight")
    parser.add_argument("--cc", default=os.environ.get("CC", "cc"))
    args = parser.parse_args()
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=True)
    sdl = next((root / ".cache/cpm/sdl3").glob("*/include"), None)
    if sdl is None:
        parser.error("configure build-harmony first: its cached SDL headers are required")

    sources = [root / source for source in [
        "tests/harmony_launch_preflight.c", "src/gui/harmony_launch.c", "src/gui/model.c", "src/gui/i18n.c",
    ]]
    observed = sources + [root / path for path in [
        "tests/harmony_launch_preflight.py", "src/gui/harmony_launch.h", "src/gui/main.c",
        "po/zh-Hans-CN.po", "po/scarletnx.pot",
    ]]
    before = {str(path.relative_to(root)): hashlib.sha256(path.read_bytes()).hexdigest() for path in observed}
    catalog = out / "gui_cn.c"
    generate = [sys.executable, str(root / "scripts/build-languages.py"), "--out", str(catalog),
                str(root / "po/zh-Hans-CN.po")]
    generated = subprocess.run(generate, cwd=root, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    (out / "catalog.txt").write_text(generated.stdout)
    if generated.returncode:
        print(generated.stdout, file=sys.stderr)
        return generated.returncode
    sources.append(catalog)
    includes = [
        root / "src", root / "build-harmony/generated/include", root / "build-harmony/generated",
        root / "build-harmony/settingsgen", root / "build-harmony/src/common/decodetree/a64", sdl,
        root / ".cache/cpm/libdeflate/v1.26", root / ".cache/cpm/lz4/v1.10.0/lib",
        root / "build-harmony/openssl/include",
    ]
    flags = [
        args.cc, "-std=gnu23", "-O1", "-g", "-D__OHOS__", "-D_GNU_SOURCE", '-DSNX_TRACY_VERSION="test"',
        "-ffunction-sections", "-fdata-sections", "-fsanitize=address,undefined", "-fno-omit-frame-pointer",
        "-Wno-unused-function",
    ] + ["-I" + str(path) for path in includes]
    objects = [out / f"{i}-{source.stem}.o" for i, source in enumerate(sources)]
    commands = [flags + ["-c", str(source), "-o", str(obj)] for source, obj in zip(sources, objects)]

    def compile_one(i: int) -> tuple[int, int]:
        result = subprocess.run(commands[i], cwd=root, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (out / f"{objects[i].name}.log").write_text(result.stdout)
        return i, result.returncode

    with concurrent.futures.ThreadPoolExecutor(max_workers=4) as pool:
        failed = [(str(sources[i]), code) for i, code in pool.map(compile_one, range(len(sources))) if code]
    if failed:
        print(f"Compile failed; see per-source logs in {out}: {failed}", file=sys.stderr)
        return 1
    binary = out / "launch-preflight"
    link = [args.cc, "-fsanitize=address,undefined", "-Wl,--gc-sections", "-Wl,--wrap=calloc,--wrap=strdup,--wrap=free"] + [
        str(obj) for obj in objects
    ] + ["-ldl", "-pthread", "-o", str(binary)]
    linked = subprocess.run(link, cwd=root, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    (out / "link.txt").write_text(linked.stdout)
    if linked.returncode:
        print(linked.stdout, file=sys.stderr)
        return linked.returncode
    # LSan cannot inspect processes in this runner's ptrace environment. The fixture tracks every launch argv
    # allocation and free explicitly; ASan and UBSan still check their accesses and lifetimes.
    env = dict(os.environ, ASAN_OPTIONS="detect_leaks=0:halt_on_error=1", UBSAN_OPTIONS="halt_on_error=1")
    run = subprocess.run([str(binary)], cwd=root, env=env, text=True, stdout=subprocess.PIPE,
                         stderr=subprocess.STDOUT, timeout=30)
    (out / "run.txt").write_text(run.stdout)
    after = {str(path.relative_to(root)): hashlib.sha256(path.read_bytes()).hexdigest() for path in observed}
    match = re.search(r"PASS (\d+) checks; (\d+) synthetic publication probes", run.stdout)
    clean = not re.search(r"AddressSanitizer|runtime error:|UndefinedBehaviorSanitizer|LeakSanitizer", run.stdout)
    passed = run.returncode == 0 and match is not None and clean and before == after
    report = {
        "passed": passed, "checks": int(match[1]) if match else None,
        "synthetic_publication_probes": int(match[2]) if match else None,
        "returncode": run.returncode, "asan": True, "ubsan": True, "leak_sanitizer": False,
        "launch_allocations_explicitly_tracked": True,
        "source_hashes_unchanged": before == after, "source_sha256": after,
        "compile_commands": commands, "link_command": link, "generate_catalog_command": generate,
        "run_command": [str(binary)],
        "run_environment": {key: env[key] for key in ["ASAN_OPTIONS", "UBSAN_OPTIONS"]},
        "production_paths": ["gui_harmony_play/played", "play_harmony", "play_harmony_error", "say_failure",
                             "gui_confirm_open", "snx_tr and the generated Simplified Chinese catalog"],
        "coverage": ["failed/repeated probes preserve menu and selection", "every attempt probes again",
                     "compile-finished error restored after run-screen transition",
                     "allocation and partial-copy failure retry", "missing and bounded diagnostics",
                     "only success commits a deep argv copy", "second click preserves accepted hand-off"],
        "limitations": ["publication outcome is injected; no real AArch64 synchronization executes",
                        "LeakSanitizer cannot run under this runner's ptrace environment",
                        "no phone, ArkTS rendering, game runtime or GPU is exercised"],
    }
    (out / "report.json").write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n")
    print(run.stdout, end="")
    print(f"Report: {out / 'report.json'}")
    return 0 if passed else 1


if __name__ == "__main__":
    sys.exit(main())
