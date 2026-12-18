#!/usr/bin/env python3
"""Verify this release against its actual native build without executing phone code."""
import argparse
import hashlib
import json
from pathlib import Path
import zipfile
from check_final_elf import Elf

p = argparse.ArgumentParser()
p.add_argument('--hap', type=Path, required=True)
p.add_argument('--native', type=Path, required=True)
p.add_argument('--licenses', type=Path, required=True)
p.add_argument('--extracted', type=Path, required=True)
p.add_argument('--output', type=Path, required=True)
p.add_argument('--native-commit', required=True)
args = p.parse_args()
sha = lambda data: hashlib.sha256(data).hexdigest()
args.extracted.mkdir(parents=True, exist_ok=True)
result = {'release': '0.1.5', 'phone_execution': False, 'signed': False, 'libraries': [], 'licenses': []}
with zipfile.ZipFile(args.hap) as z:
    assert z.testzip() is None, 'HAP member CRC failure'
    names = z.namelist()
    assert len(names) == len(set(names)), 'Duplicate HAP members'
    manifest = json.loads(z.read('module.json'))
    app = manifest['app']
    assert app['bundleName'] == 'org.scarletnx.harmony'
    assert app['versionName'] == '0.1.5' and app['versionCode'] == 10005 and app['buildVersion'] == '6'
    assert manifest['module']['type'] == 'entry'
    result['app'] = app
    abc = z.read('ets/modules.abc')
    assert len(abc) > 30000
    for marker in [b'exportLogs', b'libmain.so', b'Last file import']:
        assert marker in abc, f'Missing ArkTS marker: {marker!r}'
    result['arkts'] = {'bytes': len(abc), 'sha256': sha(abc), 'diagnostic_markers': True}
    assert len(z.read('resources.index')) > 0
    expected = {'libmain.so', 'libSDL3.so', 'libc++_shared.so'}
    libraries = [n for n in names if n.endswith('.so')]
    assert set(libraries) == {'libs/arm64-v8a/' + n for n in expected}
    for name in sorted(expected):
        data = z.read('libs/arm64-v8a/' + name)
        path = args.extracted / name
        path.write_bytes(data)
        packed, original = Elf(path), Elf(args.native / name)
        assert packed.h[1] == 3 and packed.h[2] == 183
        loaded = {n: s for n, s in original.sections.items() if s[2] & 2}
        loaded_packed = {n: s for n, s in packed.sections.items() if s[2] & 2}
        assert set(loaded) == set(loaded_packed), name + ': allocated sections changed'
        for n, s in loaded.items():
            other = loaded_packed[n]
            for i in (1, 2, 3, 5, 8, 9):
                assert s[i] == other[i], f'{name}:{n}: section metadata changed'
            if s[1] != 8:
                assert packed.section(n) == original.section(n), f'{name}:{n}: loaded bytes changed'
        if name == 'libmain.so':
            build_marker = ('ScarletNX port/harmonyos-arm64-20261129 ' + args.native_commit[:7]).encode()
            assert build_marker in data, 'Native build commit marker mismatch'
            assert build_marker + b'-dirty' not in data, 'Native build contains a dirty marker'
            result['compiled_code_commit'] = args.native_commit
            for marker in [b'renameat2/RENAME_NOREPLACE', b'HarmonyOS storage:',
                           b'Native file-operation diagnostics', b'HarmonyOS game folders:',
                           b'File I/O: operation=', b'Runtime log I/O failed:',
                           b'file copy failed at', b'cannot restore %s',
                           b'HarmonyOS launch: stage=', b'loading native object pack',
                           b'memory startup:', b'_code.snxobj', b'signal-rendezvous', b'OHOS code publish %s failed:',
                           b'HarmonyOS launch: stage=preflight.begin', b'HarmonyOS launch: stage=preflight.failed',
                           b'probe.execute-view', b'signal.kernel-inspect',
                           b'task_open_flags=', b'path=%s, open_flags=']:
                assert marker in data, f'Missing fixed native implementation: {marker!r}'
        result['libraries'].append({'name': name, 'bytes': len(data), 'sha256': sha(data),
                                    'matching_allocated_sections': len(loaded)})
    prefix = 'resources/rawfile/licenses/'
    license_members = [n for n in names if n.startswith(prefix) and not n.endswith('/')]
    local_licenses = {str(n.relative_to(args.licenses)) for n in args.licenses.rglob('*') if n.is_file()}
    assert {n[len(prefix):] for n in license_members} == local_licenses
    assert len(license_members) == 35
    for n in sorted(license_members):
        data = z.read(n)
        assert data == (args.licenses / n[len(prefix):]).read_bytes(), n
        result['licenses'].append({'path': n, 'sha256': sha(data)})
result.update({'status': 'PASS', 'hap': args.hap.name, 'bytes': args.hap.stat().st_size,
               'sha256': sha(args.hap.read_bytes()), 'zip_crc': 'PASS'})
args.output.write_text(json.dumps(result, indent=2, ensure_ascii=False) + '\n')
print(json.dumps({k: result[k] for k in ('status', 'hap', 'bytes', 'sha256')}, indent=2))
