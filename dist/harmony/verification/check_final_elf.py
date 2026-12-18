#!/usr/bin/env python3
"""Inspect the final OHOS shared libraries without executing them."""
import argparse
import datetime
import hashlib
import json
from pathlib import Path
import re
import struct
import subprocess


class Elf:
    def __init__(self, path):
        self.path = Path(path)
        self.data = self.path.read_bytes()
        self.h = struct.unpack_from('<16sHHIQQQIHHHHHH', self.data)
        assert self.h[0][:6] == b'\x7fELF\x02\x01', str(path)
        self.segments = [struct.unpack_from('<IIQQQQQQ', self.data, self.h[5] + i * self.h[9])
                         for i in range(self.h[10])]
        sections = [struct.unpack_from('<IIQQQQIIQQ', self.data, self.h[6] + i * self.h[11])
                    for i in range(self.h[12])]
        names = sections[self.h[13]]
        self.sections = {}
        for section in sections:
            start = names[4] + section[0]
            end = self.data.index(b'\0', start, names[4] + names[5])
            self.sections[self.data[start:end].decode()] = section

    def section(self, name):
        s = self.sections[name]
        return self.data[s[4]:s[4] + s[5]]

    def virtual_bytes(self, address, size):
        for p in self.segments:
            if p[0] == 1 and p[3] <= address and address + size <= p[3] + p[5]:
                offset = p[2] + address - p[3]
                return self.data[offset:offset + size]
        raise AssertionError('No file-backed LOAD for virtual range')


def main():
    p = argparse.ArgumentParser()
    p.add_argument('--directory', type=Path, required=True)
    p.add_argument('--sdk', type=Path, required=True)
    p.add_argument('--build', type=Path, required=True)
    p.add_argument('--output', type=Path, required=True)
    args = p.parse_args()
    readelf = args.sdk / 'llvm/bin/llvm-readelf'
    objdump = args.sdk / 'llvm/bin/llvm-objdump'

    def read(*options):
        return subprocess.check_output([str(readelf), *map(str, options)], text=True)

    def symbols(path, dynamic=True):
        found = []
        for line in read('--dyn-syms' if dynamic else '--symbols', '--wide', path).splitlines():
            m = re.match(r'\s*(\d+):\s+([0-9a-fA-F]+)\s+(\d+)\s+(\S+)\s+(\S+)\s+(\S+)\s+(\S+)\s+(\S+)', line)
            if m:
                found.append(dict(zip(('index', 'value', 'size', 'type', 'bind', 'visibility', 'section', 'name'), m.groups())))
        return found

    def split_version(name):
        return name.replace('@@', '@').split('@', 1)

    def find_symbol(path, name, dynamic=True):
        return next(s for s in symbols(path, dynamic) if split_version(s['name'])[0] == name and s['section'] != 'UND')

    paths = [args.directory / name for name in ('libmain.so', 'libSDL3.so', 'libc++_shared.so')]
    roots = [args.directory, args.sdk / 'sysroot/usr/lib/aarch64-linux-ohos',
             args.sdk / 'llvm/lib/aarch64-linux-ohos']
    closure, needed = {}, {}
    queue = list(paths)
    while queue:
        path = queue.pop(0)
        if path.name in closure:
            continue
        closure[path.name] = path
        needed[path.name] = re.findall(r'\(NEEDED\).*?\[([^]]+)\]', read('--dynamic', path))
        for name in needed[path.name]:
            dependency = next((root / name for root in roots if (root / name).exists()), None)
            assert dependency is not None, 'Dependency missing from final package/SDK: ' + name
            if name not in closure:
                queue.append(dependency)
    exports = {}
    for name, path in closure.items():
        for s in symbols(path):
            if s['section'] != 'UND' and s['bind'] in ('GLOBAL', 'WEAK'):
                parts = split_version(s['name'])
                exports.setdefault(parts[0], []).append((name, parts[1] if len(parts) == 2 else None))

    artifacts = []
    for path in paths:
        e = Elf(path)
        assert e.h[1] == 3 and e.h[2] == 183, 'Not AArch64 ET_DYN: ' + str(path)
        imports = [s for s in symbols(path) if s['section'] == 'UND' and s['bind'] == 'GLOBAL']
        missing = []
        for s in imports:
            parts = split_version(s['name'])
            candidates = exports.get(parts[0], [])
            if not candidates or (len(parts) == 2 and not any(v == parts[1] for _, v in candidates)):
                missing.append(s['name'])
        assert not missing, (path.name, 'Unresolved strong symbols/versions', missing)
        dynamic = read('--dynamic', path)
        assert not any(t in dynamic for t in ('(TEXTREL)', '(RPATH)', '(RUNPATH)'))
        loads = [s for s in e.segments if s[0] == 1]
        assert all(s[1] & 3 != 3 for s in loads), 'RWX LOAD'
        assert all(s[7] >= 4096 and s[7] & (s[7] - 1) == 0 for s in loads), 'Invalid LOAD alignment'
        assert all((s[2] - s[3]) % s[7] == 0 for s in loads), 'Incongruent LOAD address/offset'
        stack = next(s for s in e.segments if s[0] == 0x6474e551)
        assert stack[1] & 1 == 0, 'Executable stack'
        relocations = read('--relocations', '--wide', path)
        relocation_names = sorted(set(re.findall(r'R_AARCH64_[A-Z0-9_]+', relocations)))
        if path.name != 'libc++_shared.so':
            assert not any(s[0] == 7 for s in e.segments), 'Unexpected static TLS segment'
            assert not any('TLS' in r for r in relocation_names), 'Unexpected direct TLS relocation'
        artifacts.append({
            'file': str(path), 'bytes': len(e.data), 'sha256': hashlib.sha256(e.data).hexdigest(),
            'format': 'ELF64 little-endian ET_DYN AArch64',
            'soname': re.findall(r'\(SONAME\).*?\[([^]]+)\]', dynamic),
            'needed': needed[path.name], 'strong_imports': len(imports),
            'unresolved_strong_imports_in_sdk_closure': missing,
            'load_alignments': sorted(set(s[7] for s in loads)), 'rwx_load': False,
            'executable_stack': False, 'textrel': False, 'rpath': False,
            'static_tls_segment': any(s[0] == 7 for s in e.segments),
            'relocation_types': relocation_names,
        })

    app, sdl = Elf(paths[0]), Elf(paths[1])
    required = ('SDL_main', 'snx_switch_main', 'snx_main', 'snx_driver', 'gui_harmony_played',
                'gui_harmony_game_log', 'gui_harmony_logs_export', 'snx_jit_service_new',
                'snx_code_load', 'snx_code_publish', 'snx_build_module_a64')
    for name in required:
        s = find_symbol(paths[0], name)
        assert (s['type'], s['bind'], s['visibility']) == ('FUNC', 'GLOBAL', 'DEFAULT'), name

    abi = find_symbol(paths[0], 'snx_module_abi')
    assert app.virtual_bytes(int(abi['value'], 16), 8) == struct.pack('<II', 0x52800260, 0xd65f03c0)
    rt = find_symbol(paths[0], 'snx_rtlib_object')
    embedded = app.virtual_bytes(int(rt['value'], 16), int(rt['size']))
    reference = args.build / 'host-tools/recompiler/rtlib.o'
    assert embedded == reference.read_bytes(), 'Embedded rtlib differs from this build'
    eh = struct.unpack_from('<16sHHI', embedded)
    assert eh[0][:6] == b'\x7fELF\x02\x01' and eh[1] == 1 and eh[2] == 183
    rt_undefined = [s for s in symbols(reference, False) if s['section'] == 'UND' and s['name']]
    assert not rt_undefined, ('rtlib has undefined symbols', rt_undefined)

    strings = ('exportLogs', 'configure', 'setFilePicker', 'importFd', 'cancelPicker',
               'ScarletNX HarmonyOS diagnostic export')
    for string in strings:
        assert string.encode() in app.data, 'Missing NAPI/log string: ' + string
    for name in ('napi_module_register', 'napi_define_properties', 'napi_create_async_work',
                 'napi_create_promise', 'napi_resolve_deferred', 'napi_reject_deferred'):
        assert any(s['name'] == name and s['section'] == 'UND' for s in symbols(paths[0])), name

    unstripped_sdl = args.build / '_deps/sdl3-build/libSDL3.so'
    original = Elf(unstripped_sdl)
    assert sdl.section('.text') == original.section('.text'), 'Final SDL code differs from build evidence'
    helper = find_symbol(unstripped_sdl, 'OPENHARMONY_BeginWindowDestroy', False)
    helper_bytes = original.virtual_bytes(int(helper['value'], 16), int(helper['size']))
    assert sdl.virtual_bytes(int(helper['value'], 16), int(helper['size'])) == helper_bytes
    disassembly = subprocess.check_output([str(objdump), '-d', '--disassemble-symbols=SDL_DestroyWindow', str(unstripped_sdl)], text=True)
    early = disassembly.index('<OPENHARMONY_BeginWindowDestroy>')
    assert early < disassembly.index('<SDL_DestroyWindowSurface')
    assert early < disassembly.index('<SDL_DestroyProperties')
    assert any(re.search(r'\bstrb\b', line) for line in disassembly[early:].splitlines()[:8]), 'Expected is_destroying store after early call'
    for a, path in zip(artifacts, paths):
        assert hashlib.sha256(path.read_bytes()).hexdigest() == a['sha256'], 'Artifact changed while checking'

    result = {
        'status': 'PASS', 'checked_at_utc': datetime.datetime.now(datetime.timezone.utc).isoformat(),
        'artifacts': artifacts, 'required_defined_functions': list(required),
        'dependency_closure': {n: str(p) for n, p in sorted(closure.items())},
        'emutls_provider': exports.get('__emutls_get_address'), 'module_abi': 19,
        'embedded_rtlib': {'bytes': len(embedded), 'format': 'ELF64 LE AArch64 ET_REL',
                          'sha256': hashlib.sha256(embedded).hexdigest(), 'matches_build': True,
                          'undefined_symbols': rt_undefined},
        'log_napi_strings_found': list(strings),
        'sdl_early_unpublish': {'symbol': 'OPENHARMONY_BeginWindowDestroy', 'address': helper['value'],
                                'final_code_matches_unstripped_build': True,
                                'called_before_is_destroying_store_and_teardown': True,
                                'helper_sha256': hashlib.sha256(helper_bytes).hexdigest()},
        'scope': 'Static ELF, SDK dependency export/version, code identity and disassembly checks only. No phone loader, JIT, game or HAP-signing execution is claimed.',
    }
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.with_suffix('.json').write_text(json.dumps(result, indent=2) + '\n')
    args.output.write_text('Final native-library independent ELF verification\n' + json.dumps(result, indent=2) +
                           '\n\nSDL_DestroyWindow disassembly from matching unstripped code:\n' + disassembly)
    print(json.dumps({'status': result['status'], 'artifacts': [{k: a[k] for k in ('file', 'bytes', 'sha256', 'strong_imports')} for a in artifacts],
                      'report': str(args.output), 'json': str(args.output.with_suffix('.json'))}, indent=2))


if __name__ == '__main__':
    main()
