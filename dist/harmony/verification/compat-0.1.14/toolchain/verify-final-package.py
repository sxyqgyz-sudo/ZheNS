#!/usr/bin/env python3
"""Validate the actual 0.1.14 HAP and native inputs; no device execution."""
from pathlib import Path
import argparse, hashlib, importlib.util, json, shutil, struct, subprocess, zipfile
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--workspace', type=Path, required=True)
parser.add_argument('--commit', required=True)
args = parser.parse_args()
root = args.workspace.resolve()
repo = root / 'ScarletNX'
out = root / 'verification014/native-build'
hap = root / 'release014/ScarletNX-Harmony-0.1.14-diag-arm64-unsigned.hap'
base = root / 'release013/ScarletNX-Harmony-0.1.13-diag-arm64-unsigned.hap'
commit = args.commit
assert len(commit) == 40 and all(c in '0123456789abcdef' for c in commit)
short_commit = commit[:7]
sdk = root / 'tooling/sdk/native'
native = repo / 'build-harmony/native-arm64'
def digest(data): return hashlib.sha256(data).hexdigest()
def git(*args): return subprocess.check_output(['git', '-C', str(repo), *args], text=True).strip()
def elf_symbols(b, defined=True):
    assert b[:7] == b'\x7fELF\x02\x01\x01'
    h = struct.unpack_from('<HHIQQQIHHHHHH', b, 16)
    assert h[1] == 183 and h[0] == 3 and h[10] == 64
    secs = [struct.unpack_from('<IIQQQQIIQQ', b, h[5] + i*h[10]) for i in range(h[11])]
    symbols = {}
    for s in secs:
        if s[1] != 11: continue
        strings = secs[s[6]]
        names = b[strings[4]:strings[4]+strings[5]]
        assert s[9] == 24
        for off in range(s[4], s[4]+s[5], s[9]):
            name, info, other, index, value, size = struct.unpack_from('<IBBHQQ', b, off)
            if bool(index) == defined and info >> 4 in (1, 2) and other & 3 in (0, 3):
                symbols[names[name:names.index(0, name)].decode()] = info >> 4
    return symbols
assert digest(base.read_bytes()) == '72111d5dc2312a799f8a1e67b808ad3ab463787e4fd934ba4a20b3c58f2e9f62'
assert git('rev-parse', 'HEAD') == commit and git('status', '--porcelain=v1') == ''
manifest = json.loads((repo/'build-harmony/harmony-toolchain/scarletnx-generated.json').read_text())
assert manifest['runtime_built'] and manifest['sdk_modified'] is False
assert 'real OHOS ARM64' in manifest['toolchain_probe']
pack = json.loads((root/'packaging-0.1.14/final-comparison.json').read_text())
assert pack['sha256'] == digest(hap.read_bytes())
markers = [short_commit,
           'HarmonyOS execution environment: stage=', 'OH_AT_CheckSelfPermission(bool-only)',
           'WC_check_raw=%s FORT_check_raw=%s JITFORT_check_raw=%s',
           'profile=not-inspected', 'kernel_policy=not-queried',
           'checks_do_not_establish_RX_or_publication=1', 'OH_NativeBundle_IsDebugMode',
           'HarmonyOS code memory map: operation=', 'source=%s, rc=%d, page=%ld',
           'HarmonyOS code probe: stage=reserved', 'HarmonyOS code probe: stage=writable',
           'HarmonyOS code probe: stage=sealed', 'HarmonyOS code probe: stage=published',
           'HarmonyOS code probe: stage=executed', 'handler_zero_sender_seen=', 'HarmonyOS code publish ABI:',
           'vulkan: BC format capability ', 'vulkan: BC conversion progress ',
           'vulkan: BC conversion recorded ', 'gpu_completed_dispatches=',
           'SCARLETNX-GPU-CAPTURE 1', 'SPIRV-BYTES-HEX', 'DRIVER-CALL-BEGIN',
           'DRIVER-CALL-COMPLETE', 'referenced_library_object_state_not_captured',
           'ScarletNX HarmonyOS diagnostic export v2', 'GPU capture policy:',
           'takes a candidate fallback for repeated Maleoon 955 B312 pipeline-compiler crashes with maximal reconvergence',
           'robust2=%d%d%d reconvergence=%u', 'HarmonyOS lifecycle: event=', 'HarmonyOS surface: stage=create.begin',
           'HarmonyOS surface: stage=recreate.begin', 'HarmonyOS swapchain: stage=create.begin',
           'HarmonyOS swapchain: stage=create.return', 'HarmonyOS Vulkan queried:', 'HarmonyOS Vulkan limits:',
           'HarmonyOS Vulkan device.create.begin:', 'HarmonyOS Vulkan device.create.return:',
           'HiAppEvent: receiver_pid=', 'system-events-current.ndjson', 'system-events-previous.ndjson',
           'watcher_register_begin', 'watcher_start', 'params_json', 'system-crash-current.txt', 'system-crash-previous.txt', 'core_parse_complete', 'os_report_result',
           'no_event_does_not_establish_no_fault', 'snapshot=busy', 'APP_KILLED', 'APP_FREEZE', 'RESOURCE_OVERLIMIT',
           'SHADER-TRANSLATE-FAILED', 'MAXWELL-CODE-BYTES-HEX', 'SM86-CODE-BYTES-HEX',
           'shader-translate-failed', 'SHADER-CBUF-READS-ABI-HEX',
           'gpu-progress: graphics requested=', 'timeline_observed=', 'counter_plausible=',
           'completion_trusted=', 'graphics_waiters=', 'gpu-progress: recorder', 'logging-call-begin',
           'inside-driver', 'last_return_id=',
           'HarmonyOS write tracking off: caches compare contents',
           'HarmonyOS ownership traps off: GPU results return to guest memory',
           'HarmonyOS system crash handlers retained', 'thread-snapshot: pid=']
r = {'hap_path':str(hap), 'hap_bytes':hap.stat().st_size, 'hap_sha256':pack['sha256'],
     'source_commit':commit, 'source_branch':git('branch','--show-current'),
     'source_clean':True, 'target':'aarch64-linux-ohos', 'phone_execution':False,
     'signed':False, 'native_input_hashes':[], 'abi_exports':[], 'markers':[]}
for item in manifest['native_libraries']:
    original=Path(item['source']); copied=native/item['file']
    assert digest(original.read_bytes()) == digest(copied.read_bytes()) == item['sha256']
    r['native_input_hashes'].append(item)
main=(native/'libmain.so').read_bytes()
new_main_report = next(p['packaged'] for p in pack['native_libraries'] if p['packaged']['name'] == 'libmain.so')
assert {'libability_access_control.so','libbundle_ndk.z.so','libhiappevent_ndk.z.so'} <= set(new_main_report['needed'])
assert (short_commit + '-dirty').encode() not in main
sdk_names={p.name for p in (sdk/'sysroot/usr/lib/aarch64-linux-ohos').rglob('*.so')}
packaged_names={p['unstripped']['name'] for p in pack['native_libraries']}
r['dependency_closure']=[]
for p in pack['native_libraries']:
    lib=p['packaged']; unknown=set(lib['needed'])-packaged_names-sdk_names
    assert not unknown, (lib['name'], sorted(unknown))
    assert p['loaded_sections_and_program_headers_identical'] is True
    r['dependency_closure'].append({'library':lib['name'], 'needed':lib['needed'], 'unresolved':[]})
with zipfile.ZipFile(base) as old, zipfile.ZipFile(hap) as new:
    assert new.testzip() is None
    assert set(old.namelist()) == set(new.namelist()) and len(set(new.namelist())) == len(new.namelist())
    packaged_main=new.read('libs/arm64-v8a/libmain.so')
    native_imports = elf_symbols(packaged_main, defined=False)
    assert native_imports.get('OH_AT_CheckSelfPermission') == 1
    assert native_imports.get('OH_NativeBundle_GetCurrentApplicationInfo') == 1
    assert 'OH_NativeBundle_IsDebugMode' not in native_imports, 'Optional API20 must be resolved dynamically, with no ELF import for minAPI16'
    assert native_imports.get('dlsym') == 1
    watcher_symbols = ['OH_HiAppEvent_CreateWatcher', 'OH_HiAppEvent_SetAppEventFilter',
                       'OH_HiAppEvent_SetWatcherOnReceive', 'OH_HiAppEvent_AddWatcher', 'OH_HiAppEvent_DestroyWatcher']
    sdk_watcher_exports = elf_symbols((sdk/'sysroot/usr/lib/aarch64-linux-ohos/libhiappevent_ndk.z.so').read_bytes())
    for name in watcher_symbols:
        assert native_imports.get(name) == 1 and name in sdk_watcher_exports, name
    r['hiappevent_imports'] = {name: native_imports[name] for name in watcher_symbols}
    r['hiappevent_api_scope'] = 'Public watcher functions since API12; APP_KILLED is an API20 event name, not a new function dependency. OS callback delivery not device-tested.'
    r['native_diagnostic_imports'] = {n: native_imports.get(n) for n in ['OH_AT_CheckSelfPermission', 'OH_NativeBundle_GetCurrentApplicationInfo', 'OH_NativeBundle_IsDebugMode']}
    r['native_diagnostic_imports_legend'] = '1=GLOBAL undefined; 2=WEAK undefined; null=not imported. Public APIs12/9 direct; API20 cannot be required.'
    assert (short_commit + '-dirty').encode() not in packaged_main
    for marker in markers:
        b=marker.encode(); a=main.find(b); c=packaged_main.find(b)
        assert a >= 0 and c >= 0, marker
        r['markers'].append({'marker':marker, 'unstripped_offset':a, 'hap_library_offset':c})
    for name in ('libmain.so','libSDL3.so','libc++_shared.so'):
        entry='libs/arm64-v8a/'+name
        before=set(elf_symbols(old.read(entry))); after=set(elf_symbols(new.read(entry)))
        missing=sorted(before-after); added=sorted(after-before)
        # OHOS now retains the system crash handler. The unreferenced legacy
        # crash.c archive member is no longer linked, removing this internal
        # symbol only. It is not a N-API, SDL, or recompiled-module interface.
        expected_removed = {'crash_report'} if name == 'libmain.so' else set()
        assert set(missing) == expected_removed, (name, missing)
        assert 'crash_report' not in elf_symbols(new.read(entry), defined=False)
        assert b'crash_report' not in new.read('ets/modules.abc')
        r['abi_exports'].append({'library':name,'old_export_count':len(before),'new_export_count':len(after),
                                 'removed_exports':missing,'added_exports':added,
                                 'intentional_removal_reason': 'Unreferenced legacy native crash reporter; OHOS uses the system handler.' if expected_removed else None})
    oldmodule=json.loads(old.read('module.json')); module=json.loads(new.read('module.json'))
    assert module['app']['bundleName'] == oldmodule['app']['bundleName'] == 'org.scarletnx.harmony'
    assert module['app']['versionName'] == '0.1.14-diag' and module['app']['versionCode'] == 10015
    assert module['app']['buildVersion'] == '16'
    assert module['module']['requestPermissions'] == oldmodule['module']['requestPermissions'] == [
        {'name':'ohos.permission.kernel.ALLOW_WRITABLE_CODE_MEMORY'}]
    resources=[n for n in new.namelist() if n.startswith(('resources/','ets/')) or n=='resources.index']
    assert all(new.read(n)==old.read(n) for n in resources)
    r.update(version_name=module['app']['versionName'],version_code=10015,build_version='16',
             bundle_name=module['app']['bundleName'],permissions=module['module']['requestPermissions'],
             unchanged_ets_and_resources_count=len(resources),
             abc_sha256=digest(new.read('ets/modules.abc')),abc_bytes=len(new.read('ets/modules.abc')),
             resource_index_sha256=digest(new.read('resources.index')),
             changed_entries=pack['changed_entries'],entry_count=len(new.namelist()),crc_ok=True)
sources=['src/common/cpu/recompiler/loader/code_memory_ohos.c',
         'src/common/cpu/recompiler/loader/code_memory_ohos.h',
         'src/common/cpu/recompiler/loader/code_publish_ohos.c',
         'src/gui/harmony.c','src/gui/harmony_launch.c','src/gui/CMakeLists.txt','src/gui/harmony_execution.c','src/gui/harmony_execution.h','src/gui/harmony_log.c','src/gui/harmony_log.h','src/nx/gpu/vk/format.c',
         'src/nx/gpu/vk/texconv.c','src/nx/gpu/vk/bc_progress.h','src/nx/gpu/vk/pipeline.c',
         'src/nx/gpu/vk/pipeline_diagnostics.h','src/nx/gpu/vk/record.c','src/nx/gpu/vk/cmd.c',
         'src/nx/gpu/vk/texture.c','src/nx/gpu/shader/emit_texture.c','src/nx/gpu/shader/forms.c',
         'src/nx/gpu/shader/spirv_translate.c', 'src/nx/runtime/platform/backend/sdl3.c',
         'src/nx/runtime/platform/backend.h', 'src/nx/gpu/vk/device.c', 'src/common/gpu/vk/device.c',
         'src/common/gpu/vk/extension_bans.c', 'src/common/gpu/vk/extension_bans.h',
         'src/common/gpu/vk/extension_bans.txt']
sources += ['src/gui/harmony_system_events.c', 'src/gui/harmony_system_events.h',
            'src/nx/gpu/vk/progress_diagnostics.h', 'src/nx/gpu/renderer.h', 'src/nx/gpu/vk/renderer.c',
            'src/nx/runtime/main.c', 'scripts/extract-harmony-gpu-captures.py']
sources += ['src/nx/runtime/platform/plat_posix.c', 'src/nx/gpu/vk/buffer.c', 'src/nx/gpu/vk/surface.c']
r['source_file_hashes']={n:digest((repo/n).read_bytes()) for n in sources}
(out/'final-package-verification.json').write_text(json.dumps(r,ensure_ascii=False,indent=2)+'\n')
print(json.dumps({k:r[k] for k in ('hap_path','hap_bytes','hap_sha256','source_commit','source_clean','version_name','entry_count','changed_entries','abi_exports')},indent=2))
