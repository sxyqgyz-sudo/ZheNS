#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright 2026 the ScarletNX contributors
"""Build the real OHOS ARM64 runtime on Linux/WSL using an installed SDK.

The SDK is never patched. Modern Clang supplies its matching intrinsic headers;
the vendor SDK supplies the sysroot, linker, libc++, and compiler-rt. A private
resource-directory overlay joins those two inputs for this build only.
"""

import argparse
import hashlib
import json
import os
from pathlib import Path
import platform
import re
import shlex
import shutil
import subprocess
import sys


def fail(message):
    raise RuntimeError(message)


def executable(name):
    path = shutil.which(str(name))
    if path is None:
        fail(f"Required executable not found: {name}")
    # Do not resolve clang++'s symlink: argv[0] selects C++ driver behavior.
    return Path(path).absolute()


def output(argv, **kwargs):
    return subprocess.check_output([str(x) for x in argv], text=True, **kwargs).strip()


def run(argv, env=None):
    print("+ " + shlex.join([str(x) for x in argv]), flush=True)
    subprocess.run([str(x) for x in argv], env=env, check=True)


def require(path):
    if not path.exists():
        fail(f"Required SDK/compiler input missing: {path}")
    return path


def symlink_owned(link, target):
    if link.is_symlink():
        if link.resolve() == target.resolve():
            return
        link.unlink()
    elif link.exists():
        fail(f"Refusing to replace non-symlink toolchain input: {link}")
    link.symlink_to(target, target_is_directory=True)


def sha256(path):
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--sdk-native", type=Path, required=True,
                        help=".../sdk/default/openharmony/native from the installed SDK")
    parser.add_argument("--clang", default="clang-19")
    parser.add_argument("--clangxx", default="clang++-19")
    parser.add_argument("--host-cc", help="Host C23 compiler (defaults to --clang)")
    parser.add_argument("--cmake", default="cmake")
    parser.add_argument("--build-dir", type=Path, default=Path("build-harmony"))
    parser.add_argument("--jobs", type=int, default=3)
    parser.add_argument("--check-toolchain-only", action="store_true",
                        help="Compile/link real ARM64 probes, then stop before CMake")
    parser.add_argument("--configure-only", action="store_true")
    args = parser.parse_args()
    if platform.system() != "Linux":
        fail("This recipe supports Linux and WSL2. Use the Linux SDK inside WSL2 on Windows.")
    if args.jobs < 1:
        fail("--jobs must be a positive integer")

    source = Path(__file__).resolve().parents[1]
    sdk = args.sdk_native.resolve()
    build = args.build_dir.resolve()
    # Some upstream Autoconf/Meson invocations flatten flags into strings.
    for path in (source, sdk, build):
        if any(c.isspace() for c in str(path)):
            fail(f"Use a path without whitespace for this cross-build: {path}")
    clang = executable(args.clang)
    clangxx = executable(args.clangxx)
    host_cc = executable(args.host_cc or args.clang)
    versions = [output([p, "--version"]).splitlines()[0] for p in (clang, clangxx)]
    majors = []
    for version in versions:
        match = re.search(r"clang version (\d+)", version)
        if not match or int(match.group(1)) < 19:
            fail(f"Use Clang 19 or later for this C23 recipe; found: {version}")
        majors.append(match.group(1))
    if majors[0] != majors[1]:
        fail("The C and C++ frontend major versions must match")

    require(sdk / "build/cmake/ohos.toolchain.cmake")
    require(sdk / "sysroot/usr/include")
    sdk_bin = require(sdk / "llvm/bin")
    sdk_runtime = require(sdk / "llvm/lib/aarch64-linux-ohos")
    sdk_cxx = require(sdk / "llvm/include/libcxx-ohos/include/c++/v1")
    sdk_resource = Path(output([sdk_bin / "clang", "-print-resource-dir"])).resolve()
    frontend_resource = Path(output([clang, "-print-resource-dir"])).resolve()
    require(frontend_resource / "include/arm_neon.h")
    require(sdk_resource / "lib")
    require(sdk_runtime / "libc++_shared.so")

    private = build / "harmony-toolchain"
    marker = private / "scarletnx-generated.json"
    if private.exists() and any(private.iterdir()) and not marker.is_file():
        fail(f"Refusing to modify a directory not created by this script: {private}")
    private.mkdir(parents=True, exist_ok=True)
    resource = private / "resource"
    resource.mkdir(exist_ok=True)
    symlink_owned(resource / "include", frontend_resource / "include")
    symlink_owned(resource / "lib", sdk_resource / "lib")
    common = [f"-resource-dir={resource}", f"-B{sdk_bin}",
              f"-L{sdk_runtime}", "-Qunused-arguments"]
    wrappers = []
    for name, compiler, flags in (("ohos-clang", clang, common),
                                 ("ohos-clang++", clangxx,
                                  common + ["-isystem", str(sdk_cxx)])):
        wrapper = private / name
        wrapper.write_text("#!/bin/sh\nexec " + shlex.join([str(compiler), *flags])
                           + ' "$@"\n', encoding="utf-8")
        wrapper.chmod(0o755)
        wrappers.append(wrapper)
    manifest = {
        "schema": 1, "source": str(source), "sdk_native": str(sdk),
        "c_compiler": str(clang), "cxx_compiler": str(clangxx),
        "compiler_versions": versions, "host_cc": str(host_cc),
        "frontend_headers": str(frontend_resource / "include"),
        "sdk_resource_libraries": str(sdk_resource / "lib"),
        "sdk_modified": False, "target": "aarch64-linux-ohos",
        "toolchain_probe": "pending", "runtime_built": False,
    }
    marker.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")

    # These are compile/link checks, never represented as device execution.
    target = ["--target=aarch64-linux-ohos", f"--sysroot={sdk / 'sysroot'}"]
    macros = output([wrappers[0], *target, "-dM", "-E", "-x", "c", "-"], input="")
    if "#define __OHOS__ 1" not in macros or "#define __aarch64__ 1" not in macros:
        fail("Compiler did not select the real OHOS ARM64 target")
    probe_c = private / "probe.c"
    probe_c.write_text(
        "#include <stdint.h>\n#include <stdatomic.h>\n#include <arm_neon.h>\n"
        "static _Atomic unsigned count;\n"
        "uint64_t harmony_probe(uint64_t x) { return x + "
        "atomic_fetch_add_explicit(&count, 1, memory_order_relaxed); }\n"
        "__attribute__((target(\"dotprod\"))) uint32x4_t harmony_neon_probe("
        "uint32x4_t a, uint8x16_t b, uint8x16_t c) { return vdotq_u32(a, b, c); }\n",
        encoding="utf-8")
    probe_cpp = private / "probe.cpp"
    probe_cpp.write_text(
        "#include <string>\n#include <cstdint>\nextern \"C\" uint64_t "
        "harmony_cxx_probe() { return std::string(\"OHOS ARM64\").size(); }\n",
        encoding="utf-8")
    for compiler, std, src, name in ((wrappers[0], "c23", probe_c, "c"),
                                     (wrappers[1], "c++23", probe_cpp, "cxx")):
        run([compiler, *target, f"-std={std}", "-fPIC", "-shared", "-Wl,--no-undefined",
             src, "-o", private / f"probe-{name}.so"])
        header = output([sdk_bin / "llvm-readelf", "-h", private / f"probe-{name}.so"])
        if "AArch64" not in header or "DYN" not in header:
            fail(f"Unexpected ELF type or machine in {name} probe")
    manifest["toolchain_probe"] = "real OHOS ARM64 C23/C++23 shared libraries linked; not executed"
    marker.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    if args.check_toolchain_only:
        print(f"Toolchain compile/link checks passed. Record: {marker}")
        return

    cmake = executable(args.cmake)
    for tool in ("ninja", "make", "perl", "meson", "git"):
        executable(tool)
    env = os.environ.copy()
    env["CMAKE_BUILD_PARALLEL_LEVEL"] = str(args.jobs)
    configure = [cmake, "-S", source, "-B", build, "-G", "Ninja",
                 f"-DCMAKE_TOOLCHAIN_FILE={source / 'cmake/ohos.cmake'}",
                 f"-DSNX_OHOS_SDK_NATIVE={sdk}",
                 f"-DSNX_OHOS_C_COMPILER={wrappers[0]}",
                 f"-DSNX_OHOS_CXX_COMPILER={wrappers[1]}",
                 f"-DSNX_HOST_CC={host_cc}", "-DOHOS_ARCH=arm64-v8a",
                 "-DOHOS_STL=c++_shared", "-DSNX_LTO=OFF", "-DSNX_BUILD_TESTING=OFF",
                 "-DCMAKE_BUILD_TYPE=RelWithDebInfo", "-DCMAKE_EXPORT_COMPILE_COMMANDS=ON"]
    manifest["configure_argv"] = [str(x) for x in configure]
    marker.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    run(configure, env=env)
    if args.configure_only:
        print(f"Configured: {build}. No HAP or native runtime has been produced by this invocation.")
        return
    run([cmake, "--build", build, "--target", "scarletnx", "--parallel", str(args.jobs)], env=env)
    install = build / "install"
    run([cmake, "--install", build, "--prefix", install, "--component", "Unspecified"], env=env)

    main_so = require(build / "libmain.so")
    native = build / "native-arm64"
    sdl_candidates = sorted(p for p in build.rglob("libSDL3.so")
                            if p.is_file() and not p.is_relative_to(native))
    sdl_real = {p.resolve() for p in sdl_candidates}
    if len(sdl_real) != 1:
        fail(f"Expected one built libSDL3.so; found {sdl_candidates}")
    native.mkdir(exist_ok=True)
    files = [main_so, sdl_candidates[0], sdk_runtime / "libc++_shared.so"]
    records = []
    for src in files:
        dst = native / src.name
        shutil.copy2(src, dst)
        records.append({"file": dst.name, "source": str(src), "sha256": sha256(dst)})
    manifest["runtime_built"] = True
    manifest["native_libraries"] = records
    marker.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    print(f"Native build completed: {native}")
    print("Next: prepare-prebuilt.py validates these ELF libraries and stages the HAP project.")
    print(shlex.join([sys.executable, str(source / "dist/harmony/tools/prepare-prebuilt.py"),
                      "--native-dir", str(native), "--sdk-native", str(sdk),
                      "--licenses-dir", str(install / "share/licenses/scarletnx"),
                      "--out", str(build.parent / "ScarletNX-Harmony-prebuilt")]))


if __name__ == "__main__":
    try:
        main()
    except (RuntimeError, OSError, subprocess.CalledProcessError) as exc:
        print(f"HarmonyOS native build failed: {exc}", file=sys.stderr)
        sys.exit(1)
