#!/usr/bin/env python3
"""Package verified native outputs with the delivered, unchanged ArkTS bytecode.

Uses the official SDK packager, then checks every HAP payload. This does not
sign, install, execute, or claim phone compatibility.
"""
import argparse
import hashlib
import importlib.util
import json
from pathlib import Path
import shutil
import struct
import subprocess
import zipfile


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def alloc_sections(path):
    data = path.read_bytes()
    assert data[:7] == b'\x7fELF\x02\x01\x01'
    header = struct.unpack_from('<HHIQQQIHHHHHH', data, 16)
    _, machine, _, _, phoff, shoff, _, _, phsize, phnum, shsize, shnum, shstr = header
    assert machine == 183 and phsize == 56 and shsize == 64
    sections = [struct.unpack_from('<IIQQQQIIQQ', data, shoff + i * shsize) for i in range(shnum)]
    names = data[sections[shstr][4]:sections[shstr][4] + sections[shstr][5]]
    result = {}
    for section in sections:
        noff, kind, flags, address, offset, size, _, _, alignment, _ = section
        if not flags & 2:
            continue
        name = names[noff:names.index(0, noff)].decode()
        payload = None if kind == 8 else hashlib.sha256(data[offset:offset + size]).hexdigest()
        result[name] = [kind, flags, address, size, alignment, payload]
    return {'program_headers': data[phoff:phoff + phsize * phnum].hex(), 'allocated_sections': result}


def json_delta(old, new, prefix=''):
    if isinstance(old, dict) and isinstance(new, dict):
        result = []
        for key in sorted(set(old) | set(new)):
            here = prefix + '/' + key
            if key not in old or key not in new:
                result.append({'path': here, 'old': old.get(key), 'new': new.get(key)})
            else:
                result.extend(json_delta(old[key], new[key], here))
        return result
    return [] if old == new else [{'path': prefix, 'old': old, 'new': new}]


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument('--workspace', type=Path, required=True)
    ap.add_argument('--native-dir', type=Path, required=True)
    ap.add_argument('--licenses-dir', type=Path, required=True)
    ap.add_argument('--out', type=Path, required=True)
    ap.add_argument('--commit', required=True, help='Actual full local source commit for this native build')
    a = ap.parse_args()
    root = a.workspace.resolve()
    work = root / 'packaging-0.1.14'
    base = root / 'release013/ScarletNX-Harmony-0.1.13-diag-arm64-unsigned.hap'
    assert sha(base) == '72111d5dc2312a799f8a1e67b808ad3ab463787e4fd934ba4a20b3c58f2e9f62'
    inputs = work / 'final-inputs'
    assert not inputs.exists() and not a.out.exists(), 'Choose fresh output paths'
    sdk = root / 'tooling/sdk/native'
    jar = root / 'tooling/sdk/toolchains/lib/app_packing_tool.jar'
    assert sha(a.native_dir / 'libc++_shared.so') == sha(sdk / 'llvm/lib/aarch64-linux-ohos/libc++_shared.so'), \
        'C++ runtime must match the SDK whose NOTICE is packaged'
    with zipfile.ZipFile(base) as z:
        assert z.testzip() is None
        assert len(z.namelist()) == len(set(z.namelist()))
        assert all(not Path(n).is_absolute() and '..' not in Path(n).parts for n in z.namelist())
        z.extractall(inputs)

    spec = importlib.util.spec_from_file_location('prebuilt', root / 'ScarletNX/dist/harmony/tools/prepare-prebuilt.py')
    helper = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(helper)
    native_reports = []
    for name in ['libmain.so', 'libSDL3.so', 'libc++_shared.so']:
        source = a.native_dir / name
        target = inputs / 'libs/arm64-v8a' / name
        before = helper.inspect_elf(source, name)
        if name == 'libmain.so':
            blob = source.read_bytes()
            assert len(a.commit) == 40 and all(c in '0123456789abcdef' for c in a.commit)
            short_commit = a.commit[:7].encode()
            assert short_commit in blob and short_commit + b'-dirty' not in blob
            assert b'handler_zero_sender_seen=' in blob and b'HarmonyOS code publish ABI:' in blob
        shutil.copyfile(source, target)
        command = [str(sdk / 'llvm/bin/llvm-strip'), '--strip-all', str(target)]
        subprocess.run(command, check=True, capture_output=True, text=True)
        after = helper.inspect_elf(target, name)
        assert alloc_sections(source) == alloc_sections(target), name + ': strip altered loaded bytes'
        for key in ['machine', 'type', 'soname', 'needed', 'gnu_build_id', 'checked_exports']:
            assert before[key] == after[key], (name, key)
        native_reports.append({'unstripped': before, 'packaged': after, 'strip_command': command,
                               'loaded_sections_and_program_headers_identical': True})

    license_root = inputs / 'resources/rawfile/licenses'
    actual_licenses = {p.relative_to(a.licenses_dir).as_posix(): p for p in a.licenses_dir.rglob('*') if p.is_file()}
    original_licenses = {p.relative_to(license_root).as_posix() for p in license_root.rglob('*') if p.is_file()}
    assert set(actual_licenses) == original_licenses, 'Review any change in license paths before packaging'
    for rel, source in actual_licenses.items():
        assert not source.is_symlink()
        shutil.copyfile(source, license_root / rel)
    assert sha(license_root / 'OHOS-libcxx/NOTICE') == sha(sdk / 'llvm/NOTICE')

    module_path = inputs / 'module.json'
    module = json.loads(module_path.read_text())
    module['app'].update(versionName='0.1.14-diag', versionCode=10015, buildVersion='16')
    assert module['module']['requestPermissions'] == [{'name': 'ohos.permission.kernel.ALLOW_WRITABLE_CODE_MEMORY'}]
    module_path.write_text(json.dumps(module, ensure_ascii=False, separators=(',', ':')))
    info_path = inputs / 'pack.info'
    info = json.loads(info_path.read_text())
    info['summary']['app']['version'].update(name='0.1.14-diag', code=10015, build='16')
    info_path.write_text(json.dumps(info, ensure_ascii=False, separators=(',', ':')))
    a.out.parent.mkdir(parents=True, exist_ok=True)
    command = ['java', '-jar', str(jar), '--mode', 'hap', '--json-path', str(module_path),
               '--resources-path', str(inputs / 'resources'), '--ets-path', str(inputs / 'ets'),
               '--index-path', str(inputs / 'resources.index'), '--pack-info-path', str(info_path),
               '--lib-path', str(inputs / 'libs'), '--pkg-context-path', str(inputs / 'pkgContextInfo.json'),
               '--out-path', str(a.out)]
    (work / 'final-command.json').write_text(json.dumps({'argv': command, 'packager_sha256': sha(jar)}, indent=2))
    with (work / 'final-build.log').open('wb') as log:
        result = subprocess.run(command, stdout=log, stderr=subprocess.STDOUT)
    assert result.returncode == 0, 'Official packager failed; see final-build.log'

    with zipfile.ZipFile(base) as old, zipfile.ZipFile(a.out) as new:
        assert new.testzip() is None
        assert set(old.namelist()) == set(new.namelist())
        assert len(new.namelist()) == len(set(new.namelist()))
        # Verify the produced package, not only the staged libraries inspected above.
        for name in new.namelist():
            assert new.read(name) == (inputs / name).read_bytes(), 'Packager altered/omitted staged input: ' + name
        changed = [n for n in old.namelist() if old.read(n) != new.read(n)]
        allowed = {'module.json', 'pack.info', *['libs/arm64-v8a/' + n for n in helper.REQUIRED],
                   *['resources/rawfile/licenses/' + rel for rel in actual_licenses]}
        assert set(changed) <= allowed
        assert new.read('ets/modules.abc') == old.read('ets/modules.abc')
        for entry, paths in [('module.json', {'/app/versionName', '/app/versionCode', '/app/buildVersion'}),
                             ('pack.info', {'/summary/app/version/name', '/summary/app/version/code', '/summary/app/version/build'})]:
            assert {d['path'] for d in json_delta(json.loads(old.read(entry)), json.loads(new.read(entry)))} == paths
        payloads = [{'name': n, 'bytes': len(new.read(n)), 'sha256': hashlib.sha256(new.read(n)).hexdigest(),
                     'unchanged': n not in changed} for n in new.namelist()]
    report = {'name': a.out.name, 'bytes': a.out.stat().st_size, 'sha256': sha(a.out),
              'base_sha256': sha(base), 'native_commit': a.commit,
              'version_name': '0.1.14-diag', 'version_code': 10015, 'build_version': '16',
              'entry_count': len(payloads), 'changed_entries': changed,
              'identical_payload_count': len(payloads) - len(changed), 'crc_ok': True,
              'every_packaged_payload_matches_staged_input': True,
              'native_libraries': native_reports, 'payloads': payloads,
              'arkts_recompiled': False, 'native_recompiled': True, 'phone_tested': False, 'signed': False,
              'arkts_scope': 'Unchanged bytecode from the hash-verified 0.1.13 HAP; 0.1.14 compatibility and diagnostic changes are native.'}
    (work / 'final-comparison.json').write_text(json.dumps(report, ensure_ascii=False, indent=2))
    print(json.dumps({k: report[k] for k in ['name', 'bytes', 'sha256', 'entry_count', 'changed_entries', 'identical_payload_count']}, ensure_ascii=False))


if __name__ == '__main__':
    main()
