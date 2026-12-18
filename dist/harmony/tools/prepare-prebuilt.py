#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright 2026 the ScarletNX contributors
"""Stage the real HarmonyOS project with existing ARM64 shared libraries.

This does not compile, invent, sign or run native code. It rejects missing or
incompatible inputs before creating the final staging directory. A successful
result is a source staging project, not a claim that an HAP or a game works.
"""

from __future__ import annotations

import argparse
from contextlib import contextmanager
from datetime import datetime, timezone
import hashlib
import importlib.util
import json
import mmap
import os
from pathlib import Path
import shutil
import struct
import sys
import tempfile


REQUIRED = {
    "libmain.so": {"SDL_main"},
    "libSDL3.so": {"SDL_Init", "SDL_GetVersion"},
    "libc++_shared.so": {"_Znwm"},
}
SKIP_DIRS = {".git", ".hvigor", ".cxx", "build", "oh_modules", "node_modules", "__pycache__", "libs"}
SKIP_FILES = {"local.properties", ".DS_Store"}


class InvalidInput(ValueError):
    pass


def digest(path: Path) -> str:
    result = hashlib.sha256()
    with path.open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            result.update(block)
    return result.hexdigest()


@contextmanager
def mapped(path: Path):
    with path.open("rb") as stream:
        if os.fstat(stream.fileno()).st_size < 64:
            raise InvalidInput(f"{path.name}: file is too small to be an ELF shared library")
        with mmap.mmap(stream.fileno(), 0, access=mmap.ACCESS_READ) as data:
            yield data


def inspect_elf(path: Path, name: str) -> dict:
    """Read ELF metadata without executing the binary or depending on readelf.

    SDK-produced shared libraries retain section headers even when stripped.
    Deliberately require those headers and dynamic symbols instead of accepting
    an arbitrary blob that merely starts with an ELF magic number.
    """
    if not path.is_file():
        raise InvalidInput(f"Missing real library: {path}")
    with mapped(path) as data:
        def region(offset: int, size: int) -> bytes:
            if offset < 0 or size < 0 or offset > len(data) or size > len(data) - offset:
                raise InvalidInput(f"{name}: ELF region is outside the file")
            return data[offset:offset + size]

        def unpack(fmt: str, offset: int):
            return struct.unpack(fmt, region(offset, struct.calcsize(fmt)))

        def string(table: bytes, offset: int) -> str:
            if offset < 0 or offset >= len(table):
                raise InvalidInput(f"{name}: invalid ELF string offset")
            end = table.find(b"\0", offset)
            if end < 0:
                raise InvalidInput(f"{name}: unterminated ELF string")
            try:
                return table[offset:end].decode("utf-8")
            except UnicodeDecodeError as error:
                raise InvalidInput(f"{name}: invalid UTF-8 in dynamic metadata") from error

        ident = region(0, 16)
        if ident[:7] != b"\x7fELF\x02\x01\x01":
            raise InvalidInput(f"{name}: requires ELF64 little-endian version 1")
        kind, machine, version, _, phoff, shoff, _, ehsize, phsize, phnum, shsize, shnum, _ = unpack(
            "<HHIQQQIHHHHHH", 16
        )
        if kind != 3 or machine != 183 or version != 1 or ehsize != 64:
            raise InvalidInput(f"{name}: requires AArch64 ET_DYN; got type={kind}, machine={machine}")
        if phsize != 56 or phnum == 0 or phnum == 65535:
            raise InvalidInput(f"{name}: invalid or unsupported ELF program-header table")
        region(phoff, phsize * phnum)
        executable_load = False
        dynamic_segment = False
        for i in range(phnum):
            ptype, flags, offset, _, _, filesz, memsz, _ = unpack("<IIQQQQQQ", phoff + i * phsize)
            if filesz:
                region(offset, filesz)
            if ptype == 1:
                if filesz > memsz:
                    raise InvalidInput(f"{name}: invalid ELF LOAD size")
                executable_load |= bool(flags & 1 and filesz)
            dynamic_segment |= ptype == 2
        if not executable_load or not dynamic_segment:
            raise InvalidInput(f"{name}: executable LOAD and DYNAMIC segments are required")
        if not shoff or shsize != 64 or not shnum:
            raise InvalidInput(f"{name}: section and dynamic-symbol tables are required")
        region(shoff, shnum * shsize)
        sections = [unpack("<IIQQQQIIQQ", shoff + i * shsize) for i in range(shnum)]
        exports = set()
        imports = set()
        needed = []
        sonames = []
        build_id = ""
        for section in sections:
            _, stype, _, _, offset, size, link, _, _, entsize = section
            if stype not in {6, 7, 11}:
                continue
            region(offset, size)
            if stype in {6, 11}:
                if link >= len(sections) or sections[link][1] != 3:
                    raise InvalidInput(f"{name}: invalid linked dynamic string table")
                strs = region(sections[link][4], sections[link][5])
            if stype == 11:
                if entsize != 24 or size % entsize:
                    raise InvalidInput(f"{name}: malformed dynamic symbols")
                for pos in range(offset, offset + size, entsize):
                    noff, info, other, index, _, _ = unpack("<IBBHQQ", pos)
                    symbol = string(strs, noff)
                    if index == 0:
                        imports.add(symbol)
                    elif info >> 4 in {1, 2} and other & 3 in {0, 3}:
                        exports.add(symbol)
            elif stype == 6:
                if entsize != 16 or size % entsize:
                    raise InvalidInput(f"{name}: malformed dynamic table")
                for pos in range(offset, offset + size, entsize):
                    tag, value = unpack("<qQ", pos)
                    if tag == 0:
                        break
                    if tag == 1:
                        needed.append(string(strs, value))
                    elif tag == 14:
                        sonames.append(string(strs, value))
            else:
                pos, end = offset, offset + size
                while pos + 12 <= end:
                    namesz, descsz, ntype = unpack("<III", pos)
                    pos += 12
                    nend = pos + ((namesz + 3) & ~3)
                    dend = nend + ((descsz + 3) & ~3)
                    if dend > end:
                        raise InvalidInput(f"{name}: malformed ELF note")
                    note_name = region(pos, namesz).rstrip(b"\0")
                    if note_name == b"GNU" and ntype == 3:
                        build_id = region(nend, descsz).hex()
                    pos = dend
        if sonames != [name]:
            raise InvalidInput(f"{name}: SONAME must be exactly {name}; got {sonames}")
        missing = REQUIRED.get(name, set()) - exports
        if missing:
            raise InvalidInput(f"{name}: missing required dynamic exports: {', '.join(sorted(missing))}")
        if name == "libmain.so" and "napi_module_register" not in imports:
            raise InvalidInput("libmain.so: native NAPI module registration is missing")
        for dependency in needed:
            if "/" in dependency or dependency.endswith((".so.6", ".so.0")) or dependency in {
                "libandroid.so", "liblog.so", "libaaudio.so", "libstdc++.so.6"
            }:
                raise InvalidInput(f"{name}: incompatible or path-based dependency {dependency}")
        if name == "libmain.so" and "libSDL3.so" not in needed:
            raise InvalidInput("libmain.so: must link the shared libSDL3.so, not a second static SDL copy")
        return {
            "name": name,
            "bytes": len(data),
            "sha256": digest(path),
            "elf_class": "ELF64",
            "machine": "AArch64 (183)",
            "type": "ET_DYN",
            "soname": sonames[0],
            "needed": sorted(set(needed)),
            "gnu_build_id": build_id or None,
            "checked_exports": sorted(REQUIRED.get(name, set())),
        }


def ignore_source(directory: str, names: list[str]) -> list[str]:
    return [name for name in names if name in SKIP_DIRS or name in SKIP_FILES or
            name.lower().endswith((".hap", ".app", ".p12", ".p7b", ".cer", ".csr", ".log"))]


def prepare(args: argparse.Namespace) -> Path:
    project = args.project.resolve(strict=True)
    native = args.native_dir.resolve(strict=True)
    output = args.out.absolute()
    if output.exists() or output.is_symlink():
        raise InvalidInput(f"Output already exists; choose a new staging directory: {output}")
    if not native.is_dir() or not (project / "entry/src/main/module.json5").is_file():
        raise InvalidInput("Provide the real native-library directory and this HarmonyOS source project")
    if output.resolve().is_relative_to(project) or project.is_relative_to(output.resolve()):
        raise InvalidInput("Staging output must be separate from the source project")
    names = list(REQUIRED)
    for name in args.extra_lib:
        if Path(name).name != name or not name.startswith("lib") or not name.endswith(".so"):
            raise InvalidInput(f"Extra library must be a plain libNAME.so filename: {name}")
        if name not in names:
            names.append(name)
    libraries = [inspect_elf(native / name, name) for name in names]

    licenses = args.licenses_dir.resolve(strict=True) if args.licenses_dir else None
    license_inputs = []
    if licenses is not None:
        if not licenses.is_dir():
            raise InvalidInput(f"Not a collected license directory: {licenses}")
        for item in sorted(licenses.rglob("*")):
            if item.is_symlink():
                raise InvalidInput(f"License inputs must be regular files/directories, not symlinks: {item}")
            if item.is_file():
                license_inputs.append(item.relative_to(licenses))
            elif not item.is_dir():
                raise InvalidInput(f"Unsupported license input: {item}")
        if not license_inputs:
            raise InvalidInput("The supplied license directory contains no files")

    system_names = None
    if args.sdk_native:
        sdk = args.sdk_native.resolve(strict=True)
        sdk_libs = sdk / "sysroot/usr/lib/aarch64-linux-ohos"
        if not sdk_libs.is_dir():
            raise InvalidInput(f"Not an OHOS native SDK: missing {sdk_libs}")
        system_names = {p.name for p in sdk_libs.rglob("*.so")}
        for library in libraries:
            unknown = set(library["needed"]) - set(names) - system_names
            if unknown:
                raise InvalidInput(f"{library['name']}: unpackaged/non-SDK dependencies: {', '.join(sorted(unknown))}")

    output.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(prefix=".scarletnx-prebuilt-", dir=output.parent) as temporary:
        staging = Path(temporary) / "project"
        shutil.copytree(project, staging, ignore=ignore_source)
        sources = []
        for target in sorted(staging.rglob("*")):
            if not target.is_file():
                continue
            relative = target.relative_to(staging)
            source_hash = digest(project / relative)
            if digest(target) != source_hash:
                raise InvalidInput(f"Source changed during copy: {relative}")
            sources.append({"path": relative.as_posix(), "source_sha256": source_hash,
                            "staging_sha256": source_hash})

        profile_path = staging / "entry/build-profile.json5"
        # This project's file deliberately uses JSON's subset of JSON5, so no
        # external parser/download is necessary to prepare the staging project.
        profile = json.loads(profile_path.read_text(encoding="utf-8"))
        options = profile.get("buildOption", {})
        if "externalNativeOptions" not in options:
            raise InvalidInput("Source project has no externalNativeOptions; do not stage an already staged project")
        del options["externalNativeOptions"]
        profile_path.write_text(json.dumps(profile, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        for entry in sources:
            if entry["path"] == "entry/build-profile.json5":
                entry["staging_sha256"] = digest(profile_path)
                entry["change"] = "Removed only buildOption.externalNativeOptions; formatting normalized"

        libdir = staging / "entry/libs/arm64-v8a"
        libdir.mkdir(parents=True)
        for library in libraries:
            name = library["name"]
            shutil.copyfile(native / name, libdir / name)
            os.chmod(libdir / name, 0o644)
            copied = inspect_elf(libdir / name, name)
            if copied != library:
                raise InvalidInput(f"Native library changed while copying: {name}")

        license_files = []
        notices_info = None
        if licenses is not None:
            license_root = staging / "entry/src/main/resources/rawfile/licenses"
            if license_root.exists():
                raise InvalidInput("Source project already contains rawfile/licenses; avoid two license sources")
            notices_path = staging / "entry/src/main/resources/rawfile/open-source-notices.txt"
            if notices_path.exists():
                raise InvalidInput("Source project already contains rawfile/open-source-notices.txt; avoid two notice sources")
            for relative in license_inputs:
                source = licenses / relative
                target = license_root / relative
                target.parent.mkdir(parents=True, exist_ok=True)
                source_hash = digest(source)
                shutil.copyfile(source, target)
                os.chmod(target, 0o644)
                if digest(target) != source_hash or digest(source) != source_hash:
                    raise InvalidInput(f"License changed during copy: {relative}")
                license_files.append({
                    "source_path": relative.as_posix(),
                    "path": target.relative_to(staging).as_posix(),
                    "sha256": source_hash,
                    "bytes": target.stat().st_size,
                })

            gen_notices_path = Path(__file__).resolve().with_name("gen-notices.py")
            spec = importlib.util.spec_from_file_location("gen_notices", gen_notices_path)
            if spec is None or spec.loader is None:
                raise InvalidInput(f"Unable to load {gen_notices_path}")
            gen_notices = importlib.util.module_from_spec(spec)
            spec.loader.exec_module(gen_notices)
            notice_count = gen_notices.generate_notices(license_root, notices_path)
            os.chmod(notices_path, 0o644)
            notices_info = {
                "path": notices_path.relative_to(staging).as_posix(),
                "sha256": digest(notices_path),
                "bytes": notices_path.stat().st_size,
                "component_count": notice_count,
            }

        manifest = {
            "format": 1,
            "mode": "real-prebuilt-native",
            "created_utc": datetime.now(timezone.utc).isoformat(),
            "source_project": str(project),
            "source_native_dir": str(native),
            "sdk_dependency_closure_checked": system_names is not None,
            "native_libraries": libraries,
            "source_licenses_dir": str(licenses) if licenses else None,
            "license_files": license_files,
            "notices_file": notices_info,
            "source_files": sources,
            "validation_scope": "ELF structure, ARM64 ABI, required symbols, SONAME, copy hashes; no execution",
            "not_performed_by_this_script": ["native compilation", "HAP packaging", "signing", "device installation", "game execution"],
        }
        (staging / "prebuilt-manifest.json").write_text(
            json.dumps(manifest, ensure_ascii=False, indent=2) + "\n", encoding="utf-8"
        )
        if output.exists():
            raise InvalidInput(f"Output appeared while staging; refusing to replace it: {output}")
        staging.rename(output)
    return output


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--native-dir", type=Path, required=True,
                        help="Directory containing real libmain.so, libSDL3.so and libc++_shared.so")
    parser.add_argument("--out", type=Path, required=True, help="New, separate staging directory (must not exist)")
    parser.add_argument("--project", type=Path, default=Path(__file__).resolve().parents[1])
    parser.add_argument("--extra-lib", action="append", default=[], metavar="libNAME.so",
                        help="Additional real shared library from --native-dir, repeatable")
    parser.add_argument("--sdk-native", type=Path,
                        help="Actual OHOS native SDK; also checks every DT_NEEDED against packaged or SDK libraries")
    parser.add_argument("--licenses-dir", type=Path,
                        help="Collected real license/NOTICE/patch files to package in rawfile/licenses and hash")
    args = parser.parse_args()
    try:
        output = prepare(args)
    except (InvalidInput, OSError, json.JSONDecodeError, struct.error) as error:
        print(f"prepare-prebuilt: {error}", file=sys.stderr)
        return 1
    print(f"Prepared {output}")
    print("Library/source/license hashes: prebuilt-manifest.json")
    print("This is a staging project. HAP packaging, signing and execution have not been performed.")
    if not args.sdk_native:
        print("SDK dependency closure not checked: pass --sdk-native for that validation.")
    return 0


if __name__ == "__main__":
    sys.exit(main())
