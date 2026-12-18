#!/usr/bin/env python3
"""Build and run the synthetic native-pack regression on a Linux host; no device or game files needed."""
import argparse
import json
import os
from pathlib import Path
import subprocess


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--cc", default="clang", help="Clang for the unsanitized generated-code fixtures")
    parser.add_argument("--harness-cc", default="cc", help="C23 compiler with ASan/UBSan runtimes")
    parser.add_argument("--generated-dir", default="build-harmony", help="Configured build with generated headers/settings")
    parser.add_argument("--out", required=True, help="Separate directory for test objects, executable and results.json")
    args = parser.parse_args()
    root = Path(__file__).resolve().parents[1]
    generated = (root / args.generated_dir).resolve()
    out = Path(args.out).resolve()
    out.mkdir(parents=True, exist_ok=True)
    records = []

    def run(command, label, environment=None):
        env = os.environ.copy()
        if environment:
            env.update(environment)
        result = subprocess.run(command, cwd=root, env=env, text=True, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT)
        records.append({"label": label, "command": command, "environment": environment or {},
                        "exit": result.returncode, "output": result.stdout})
        (out / "results.json").write_text(json.dumps(records, indent=2) + "\n")
        print(f"{label}: exit={result.returncode}", flush=True)
        if result.returncode:
            print(result.stdout)
            raise SystemExit(result.returncode if result.returncode > 0 else 1)
        return result.stdout

    fixture_flags = [args.cc, "-std=gnu23", "-O2", "-fvisibility=hidden", "-fno-semantic-interposition",
                     "-foptimize-sibling-calls", "-fno-stack-protector", "-fPIC", "-Isrc"]
    if os.uname().machine in ("x86_64", "amd64"):
        fixture_flags.append("-mcx16")
    elif os.uname().machine in ("aarch64", "arm64"):
        fixture_flags.append("-mno-outline-atomics")
    fixtures = [
        ("rtlib", "src/common/cpu/recompiler/rtlib/rtlib.c", []),
        ("armlib", "src/common/cpu/recompiler/rtlib/armlib.c", []),
        ("fixture", "tests/harmony_pack_fixture.c", []),
        ("bad-abi", "tests/harmony_pack_fixture.c", ["-DSNX_PACK_FIXTURE_ABI=999"]),
        ("arm-fixture", "tests/harmony_pack_fixture.c", ["-DSNX_PACK_FIXTURE_ARM"]),
    ]
    for name, source, defines in fixtures:
        run(fixture_flags + defines + ["-c", source, "-o", str(out / f"{name}.o")], f"fixture/{name}")
    sources = [
        "tests/harmony_native_pack.c", "src/nx/runtime/guest_jit.c",
        "src/common/cpu/recompiler/loader/pack_loader.c", "src/common/cpu/recompiler/loader/code_loader.c",
        "src/common/cpu/recompiler/loader/code_loader_coff.c", "src/common/cpu/recompiler/object/objects_pack.c",
        "src/common/cpu/recompiler/object/elf_object.c", "src/common/cpu/recompiler/object/link.c",
        "src/common/cpu/recompiler/object/link_coff.c", "src/common/cpu/recompiler/variants.c",
        "src/common/utilities/base.c", "src/common/utilities/common.c", "src/common/utilities/old_llvm_caches.c",
        "src/common/platform/file.c", "src/common/platform/file_map.c", "src/common/platform/file_replace.c",
        "src/common/platform/dl.c", "src/common/platform/vm.c", "src/common/platform/thread.c",
        "src/common/runtime/cas128.c", str(generated / "settingsgen/settings.c"),
    ]
    includes = ["-Isrc", f"-I{generated / 'settingsgen'}", f"-I{generated / 'generated/include'}",
                f"-I{generated / 'src/common/decodetree/a64'}", "-I.cache/cpm/libdeflate/v1.26",
                "-I.cache/cpm/vulkan-headers/v1.4.367/include", "-I.cache/cpm/volk/vulkan-sdk-1.4.363.0"]
    binary = out / "harmony-native-pack"
    run([args.harness_cc, "-std=gnu23", "-O1", "-g", "-D__OHOS__"] + includes +
        ["-ffunction-sections", "-fdata-sections", "-Wall", "-Wextra", "-pthread",
         "-fsanitize=address,undefined", "-fno-omit-frame-pointer"] + sources +
        ["-Wl,--gc-sections", "-Wl,--wrap=snx_code_pack_load,--wrap=snx_code_loader_free", "-latomic", "-lm",
         "-ldl", "-o", str(binary)], "harness/build")
    # This environment traces child processes, which prevents LeakSanitizer from enumerating threads at exit.
    # ASan and UBSan remain enabled and stop at the first error. Loader frees are also observed by the harness.
    output = run([str(binary)] + [str(out / f"{name}.o") for name in
                                  ("rtlib", "fixture", "bad-abi", "armlib", "arm-fixture")],
                 "harness/execute", {"ASAN_OPTIONS": "detect_leaks=0:halt_on_error=1",
                                      "UBSAN_OPTIONS": "halt_on_error=1:print_stacktrace=1"})
    print(output.strip().splitlines()[-1])


if __name__ == "__main__":
    main()
