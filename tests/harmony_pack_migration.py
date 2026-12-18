#!/usr/bin/env python3
"""Build/run the narrow OHOS migration regression on a Linux host, without a GUI or phone.

Needs the already configured build-harmony generated headers and cached SDL/libdeflate headers.
All native test objects and logs stay in --output (by default beside the checkout in verification/).
The executed production decisions, synthetic compiler boundary and limitations are in the JSON report.
"""
from __future__ import annotations

import argparse
import concurrent.futures
import ctypes.util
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
    parser.add_argument("--output", type=Path, default=root.parent / "verification" / "pack-migration-0.1.3")
    parser.add_argument("--cc", default=os.environ.get("CC", "cc"))
    parser.add_argument("--jobs", type=int, default=4)
    args = parser.parse_args()
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=True)
    sdl = next((root / ".cache/cpm/sdl3").glob("*/include"), None)
    if sdl is None:
        parser.error("configure build-harmony first: its cached SDL headers are required")
    sources = [
        "tests/harmony_pack_migration.c", "tests/harmony_pack_migration_gui.c",
        "tests/harmony_pack_migration_driver.c", "src/gui/browser.c", "src/common/utilities/common.c",
        "src/common/utilities/base.c", "src/common/utilities/ini_lines.c", "src/common/utilities/config_file.c",
        "src/common/utilities/game_ini.c", "src/common/utilities/mods.c", "src/common/utilities/patches.c",
        "src/common/utilities/cheat_list.c", "src/common/platform/file.c", "src/common/platform/file_replace.c",
        "src/nx/runtime/driver/game_name.c", "src/nx/loader/loader.c",
    ]
    observed = sources + [
        "tests/harmony_pack_migration.py", "src/gui/main.c", "src/nx/runtime/driver/driver.c",
        "src/common/cpu/aarch64/cpu.h",
    ]

    def hashes() -> dict[str, str]:
        return {s: hashlib.sha256((root / s).read_bytes()).hexdigest() for s in observed}

    before = hashes()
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
    ] + ["-I" + str(p) for p in includes]
    commands: list[list[str]] = []
    objects: list[Path] = []
    for source in sources:
        obj = out / (source.replace("/", "_") + ".o")
        objects.append(obj)
        commands.append(flags + ["-c", str(root / source), "-o", str(obj)])

    def compile_one(i: int) -> tuple[int, int]:
        run = subprocess.run(commands[i], cwd=root, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        (out / (objects[i].name + ".log")).write_text(run.stdout)
        return i, run.returncode

    with concurrent.futures.ThreadPoolExecutor(max_workers=max(1, args.jobs)) as pool:
        compiled = list(pool.map(compile_one, range(len(sources))))
    bad = [(sources[i], code) for i, code in compiled if code]
    if bad:
        print("Compile failed; see per-source logs:", bad, file=sys.stderr)
        return 1
    binary = out / "pack-migration"
    libdeflate = ctypes.util.find_library("deflate")
    if not libdeflate:
        parser.error("host libdeflate shared library required")
    link = [args.cc, "-fsanitize=address,undefined", "-Wl,--gc-sections"] + [str(p) for p in objects] + [
        "-l:" + libdeflate, "-ldl", "-pthread", "-o", str(binary),
    ]
    linked = subprocess.run(link, cwd=root, text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    (out / "link.txt").write_text(linked.stdout)
    if linked.returncode:
        print(linked.stdout, file=sys.stderr)
        return linked.returncode
    env = dict(os.environ, ASAN_OPTIONS="detect_leaks=0:halt_on_error=1", UBSAN_OPTIONS="halt_on_error=1")
    run = subprocess.run([str(binary)], cwd=root, env=env, text=True,
                         stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=30)
    (out / "pack-migration-tests-0.1.3.txt").write_text(run.stdout)
    after = hashes()
    match = re.search(r"PASS (\d+) checks; (\d+) explicitly synthetic compiler calls", run.stdout)
    clean = not re.search(r"AddressSanitizer|runtime error:|UndefinedBehaviorSanitizer", run.stdout)
    passed = run.returncode == 0 and bool(match) and clean and before == after
    report = {
        "version": "0.1.3", "passed": passed, "returncode": run.returncode,
        "checks": int(match[1]) if match else None, "synthetic_compiler_calls": int(match[2]) if match else None,
        "git_head": subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=root, text=True).strip(),
        "host_compiler": subprocess.check_output([args.cc, "--version"], text=True).splitlines()[0],
        "preprocessor": "__OHOS__ defined; host Linux filesystem/runtime",
        "asan": True, "ubsan": True, "leak_sanitizer": False, "source_hashes_unchanged_during_test": before == after,
        "source_sha256": after, "compile_commands": commands, "link_command": link,
        "run_command": [str(binary)],
        "run_environment": {"ASAN_OPTIONS": env["ASAN_OPTIONS"], "UBSAN_OPTIONS": env["UBSAN_OPTIONS"]},
        "production_paths_executed": [
            "gui/browser.c discovery, folder selection, source-missing detection and gui_ready_game",
            "gui/main.c static made_here and program_base through a source-include shim",
            "runtime/driver/driver.c prepared_game and play_dump_at through its existing PLAY_PREPARE boundary",
            "actual common file/path/ini/mod/stamp helpers and loader.c NPDM/ExeFS helpers",
        ],
        "injection_scope": [
            "snx_run_stage: only Recompilation accepted; validates selected source/outdir; writes synthetic pack+stamp, returns 7, or returns success without pack",
            "snx_extract_title and snx_extract_icon: fail-fast if reached; neither is executed",
            "snx_game_stamp: supplies SNX_ABI to production snx_game_stamp_for instead of linking the full recompiler",
            "snx_tr: identity translation only",
        ],
        "cases": [
            "legacy DSO with matching ABI remains discoverable but GUI rejects ready status",
            "recorded already imported dump used for migration, without import or deletion",
            "legacy and pack together produce one entry in the recompiled parent folder, preferring pack",
            "current pack with matching stamp skips recompilation, including entry via old DSO path",
            "successful compiler status without required new pack is rejected; nonzero compiler status propagates",
            "missing recorded source with no usable ExeFS returns failure before compiler, preserving DSO/keys/save/ini/ABI bytes",
            "retained main.nro reused by driver without the source dump",
            "current pack with stale ABI triggers recompilation; pack-only folder remains discoverable",
        ],
        "limits": [
            "No actual game extraction, recompilation, relocation, JIT publication, graphics or phone execution",
            "Synthetic marker packs only test presence and readiness gates; pack format validation has separate tests",
            "Driver test stops at PLAY_PREPARE; complete GUI event flow and runtime launch are not executed",
            "Discovery fixtures use the app's standard recompiled/<name>/<name>_code.* layout",
        ],
    }
    (out / "pack-migration-summary-0.1.3.json").write_text(json.dumps(report, ensure_ascii=False, indent=2) + "\n")
    print(run.stdout, end="")
    print("Report:", out / "pack-migration-summary-0.1.3.json")
    return 0 if passed else 1


if __name__ == "__main__":
    raise SystemExit(main())
