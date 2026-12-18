#!/usr/bin/env python3
"""Check real OS-event persistence/export code with explicit synthetic public SDK callbacks."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess
import tempfile

ROOT = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--cc', default='cc')
parser.add_argument('--output', type=Path, default=ROOT.parent / 'verification014/events/tests')
args = parser.parse_args()
out = args.output.resolve()
out.mkdir(parents=True, exist_ok=True)
headers = out / 'mock-headers/hiappevent'
headers.mkdir(parents=True, exist_ok=True)
(headers / 'hiappevent.h').write_text('''#pragma once
#include <stdint.h>
typedef struct HiAppEvent_Watcher HiAppEvent_Watcher;
typedef struct HiAppEvent_AppEventInfo {
    const char* domain; const char* name; int type; const char* params;
} HiAppEvent_AppEventInfo;
typedef struct HiAppEvent_AppEventGroup {
    const char* name; const HiAppEvent_AppEventInfo* appEventInfos; uint32_t infoLen;
} HiAppEvent_AppEventGroup;
typedef void (*OH_HiAppEvent_OnReceive)(const char*, const HiAppEvent_AppEventGroup*, uint32_t);
HiAppEvent_Watcher* OH_HiAppEvent_CreateWatcher(const char*);
void OH_HiAppEvent_DestroyWatcher(HiAppEvent_Watcher*);
int OH_HiAppEvent_SetAppEventFilter(HiAppEvent_Watcher*, const char*, uint8_t, const char* const*, int);
int OH_HiAppEvent_SetWatcherOnReceive(HiAppEvent_Watcher*, OH_HiAppEvent_OnReceive);
int OH_HiAppEvent_AddWatcher(HiAppEvent_Watcher*);
''')
(headers / 'hiappevent_event.h').write_text('''#pragma once
#define DOMAIN_OS "OS"
#define EVENT_APP_CRASH "APP_CRASH"
#define EVENT_APP_FREEZE "APP_FREEZE"
#define EVENT_RESOURCE_OVERLIMIT "RESOURCE_OVERLIMIT"
''')
bundle = headers.parent/'bundle'
bundle.mkdir(exist_ok=True)
(bundle/'native_interface_bundle.h').write_text('''#pragma once
typedef struct { char* bundleName; char* fingerprint; } OH_NativeBundle_ApplicationInfo;
OH_NativeBundle_ApplicationInfo OH_NativeBundle_GetCurrentApplicationInfo(void);
''')
sources = ['src/gui/harmony_system_events.c', 'src/gui/harmony_log.c', 'tests/harmony_system_events.c']
command = [args.cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-Wno-format-truncation', '-O1', '-g',
           '-I'+str(headers.parent), '-I'+str(ROOT/'src'), *[str(ROOT/p) for p in sources],
           '-pthread', '-Wl,--wrap=write,--wrap=fsync,--wrap=pthread_create,--wrap=open', '-o', str(out/'harmony-system-events-test')]
build = subprocess.run(command, capture_output=True, text=True)
(out/'host-build.log').write_text(build.stdout + build.stderr)
result = {'compile_command': command, 'compile_exit': build.returncode,
          'source_sha256': {p: hashlib.sha256((ROOT/p).read_bytes()).hexdigest() for p in
                           sources + ['src/gui/harmony_system_events.h', 'tests/harmony_system_events.py']},
          'limitations': 'SDK event delivery mocked on host. No real OS kill, crash, device installation or callback timing verified.',
          'scenarios': []}
if build.returncode:
    (out/'host-results.json').write_text(json.dumps(result, indent=2)+'\n')
    raise SystemExit(build.returncode)

def run(name, root):
    execution = subprocess.run([str(out/'harmony-system-events-test'), name, str(root)],
                               capture_output=True, text=True, timeout=20)
    (out/(name+'.log')).write_text(execution.stdout + execution.stderr)
    assert execution.returncode == 0, (name, execution.returncode, execution.stderr)
    status = (root/'status.txt').read_text()
    records = []
    for leaf in ('system-events-previous.ndjson', 'system-events-current.ndjson'):
        source = root/'logs'/leaf
        if source.is_file() and not source.is_symlink() and name not in ('hardlink',):
            assert source.stat().st_size <= 512*1024, (name, 'retention overflow')
            records += [json.loads(line) for line in source.read_text().splitlines()]
    result['scenarios'].append({'name': name, 'records': len(records), 'status': status})
    return records, status

try:
    with tempfile.TemporaryDirectory(prefix='snx-hiappevent-test-') as temp:
        temp = Path(temp)
        normal = temp/'restart-retention'; normal.mkdir()
        records, status = run('normal', normal)
        events = [r for r in records if r['kind'] == 'os_event']
        assert len(events) == 19 and 'callbacks=21' in status and 'omitted=2' in status
        assert json.loads(events[0]['params_json'])['last_exit_detail_info']['pid'] == '7'
        assert events[0]['receiver_pid'] != 7 and all(not r['params_truncated'] for r in events)
        assert all(r['external_report_content'] in ('not_reported', 'not_app_crash') for r in events)
        assert all(r['core_parse_complete'] for r in events)
        for event in events: json.loads(event['params_json'])
        assert 'PRIVATE_OTHER_EVENT' not in (normal/'export.txt').read_text()
        assert 'SYNTHETIC_BACKLOG' in (normal/'export.txt').read_text()
        original = (normal/'logs/system-events-current.ndjson').read_bytes()
        records, status = run('restart', normal)
        assert (normal/'logs/system-events-current.ndjson').read_bytes().startswith(original)
        assert len([r for r in records if r['kind'] == 'os_event']) == 38
        assert len({r['receiver_pid'] for r in records if r['kind'] == 'watcher_start'}) == 2
        for name in ('rotate', 'partial-write', 'batch', 'create-failure', 'filter-failure', 'add-failure',
                     'worker-pending', 'callback-busy', 'thread-failure', 'symlink', 'hardlink'):
            root = temp/name; root.mkdir()
            records, status = run(name, root)
            if name == 'rotate':
                assert (root/'logs/system-events-previous.ndjson').is_file()
                assert any(r.get('params_truncated') for r in records)
                assert 'SYNTHETIC_LAST_AFTER_ROTATION' in records[-1]['params_json']
                assert 'system-events-previous.ndjson' in (root/'export.txt').read_text()
            elif name == 'partial-write':
                data = (root/'logs/system-events-current.ndjson').read_text()
                assert 'SYNTHETIC_PARTIAL_MUST_BE_REMOVED' not in data
                assert 'SYNTHETIC_RECOVERED_WRITE' in data and 'last_errno=28' in status and 'io_errors=1' in status
            elif name == 'batch':
                assert len([r for r in records if r['kind'] == 'os_event']) == 65
                assert records[-1]['kind'] == 'callback_gap' and records[-1]['omitted_events'] == 1
            elif name == 'create-failure':
                assert 'create=-1' in status and 'add=-999' in status and 'received=0' in status
            elif name == 'filter-failure':
                assert 'filters[crash,freeze,overlimit,killed]=0,0,0,-1' in status and 'add=0' in status
            elif name == 'add-failure':
                assert 'add=-5' in status and 'received=0' in status
            elif name == 'worker-pending':
                assert 'registration=complete' in status and 'add=0' in status
            elif name == 'callback-busy':
                assert 'received=9' in status and 'saved=9' in status
            elif name == 'thread-failure':
                assert 'registration=worker_failed' in status and 'worker_error=11' in status and 'add=-999' in status
            else:
                assert (root/'untouched.txt').read_text() == 'KEEP_ME_UNCHANGED\n'
                assert 'saved=0' in status and 'io_errors=0' not in status
        for name in ('core-large', 'core-scan-limit', 'core-malformed', 'report-ok', 'report-other-bundle',
                     'report-bad-path', 'report-leaf-symlink', 'report-parent-symlink', 'report-hardlink',
                     'report-missing', 'report-header-mismatch', 'report-bounded'):
            root = temp/name; root.mkdir()
            logdir = root/'os-sandbox/data/storage/el2/log/hiappevent'
            logdir.mkdir(parents=True)
            leaf = 'APP_CRASH_1796262622627_1234.log'
            report_path = '/data/storage/el2/log/hiappevent/'+leaf
            crash = {'bundle_name': 'org.scarletnx.harmony', 'crash_type': 'NativeCrash',
                     'exception': {'signal': {'signo': 11, 'code': 2, 'address': '0x1234'}, 'tid': 5678},
                     'external_log': [report_path], 'threads': [{'ignored': 'x'*90000}],
                     'pid': 1234, 'time': 1796262620742, 'uuid': 'SYNTHETIC_LATE_UUID'}
            report = ('Generated by HiviewDFX@HarmonyOS\nPid:1234\nProcess name:org.scarletnx.harmony\n'
                      'Reason:Signal:SIGSEGV(SEGV_ACCERR)@0x1234\nFault thread info:\nTid:5678, Name:guest\n'
                      '#00 pc 0000000000123456 /synthetic/lib.so\nRegisters:\nx0:0000000000001234\n'
                      'pc:0000000000123456 pstate:0000000000000000 esr:000000009200004f\n'
                      'Other thread info:\nDO_NOT_COPY_OTHER_THREADS\nMemory near registers:\nDO_NOT_COPY_RAW_MEMORY\n'
                      'FaultStack:\nDO_NOT_COPY_STACK_MEMORY\nMaps:\n'
                      '1000-2000 r--p 00000000 [synthetic-guest]\nOpenFiles:\nDO_NOT_COPY_FILE_LIST\n'
                      'HiLog:\nDO_NOT_COPY_HILOG\n')
            (logdir/leaf).write_text(report)
            if name == 'core-large':
                crash.pop('external_log')
            elif name == 'core-scan-limit':
                crash['threads'][0]['ignored'] = 'x'*(2*1024*1024)
                crash.pop('external_log')
            elif name == 'report-other-bundle':
                crash['bundle_name'] = 'org.other.application'
            elif name == 'report-bad-path':
                crash['external_log'] = ['/data/storage/el2/log/hiappevent/../'+leaf]
            elif name == 'report-leaf-symlink':
                (logdir/leaf).rename(logdir/'unlisted.log')
                (logdir/leaf).symlink_to('unlisted.log')
            elif name == 'report-parent-symlink':
                realdir = logdir.with_name('unlisted')
                logdir.rename(realdir); logdir.symlink_to(realdir.name, target_is_directory=True)
            elif name == 'report-hardlink':
                (logdir/'unlisted.log').hardlink_to(logdir/leaf)
            elif name == 'report-missing':
                (logdir/leaf).unlink()
            elif name == 'report-header-mismatch':
                (logdir/leaf).write_text(report.replace('Pid:1234', 'Pid:9999'))
            elif name == 'report-bounded':
                maps = '1000-2000 r--p 00000000 [synthetic-guest]\n'*20000
                (logdir/leaf).write_text(report.replace('1000-2000 r--p 00000000 [synthetic-guest]\n', maps))
            payload = json.dumps(crash, separators=(',', ':'))
            if name == 'core-malformed': payload = payload[:-1] + ',BROKEN]'
            (root/'event-input.json').write_text(payload)
            records, status = run(name, root)
            if name == 'report-other-bundle':
                assert any(r['kind'] == 'event_scope_rejected' for r in records)
                assert not any(r.get('name') == 'APP_CRASH' for r in records)
                assert 'org.other.application' not in (root/'export.txt').read_text()
                continue
            event = [r for r in records if r.get('name') == 'APP_CRASH'][-1]
            report_result = next((r for r in reversed(records) if r['kind'] == 'os_report_result'), {})
            assert event['params_truncated'] and event['core']['exception']['signal']['code'] == 2
            if name != 'core-scan-limit':
                assert event['core']['pid'] == 1234 and event['core']['time'] == 1796262620742
                assert event['core']['uuid'] == 'SYNTHETIC_LATE_UUID' and 'threads' not in event['core']
            if name == 'core-scan-limit':
                assert event['core_scan_limited'] and not event['core_parse_complete']
            elif name == 'core-malformed':
                assert not event['core_parse_complete'] and report_result['external_report_content'] == 'rejected_identity_or_path'
            elif name in ('report-ok', 'report-bounded'):
                selected = (root/'logs/system-crash-current.txt').read_text()
                assert 'esr:000000009200004f' in selected and '1000-2000 r--p' in selected
                assert 'DO_NOT_COPY' not in selected and 'registers=1; maps=1' in selected
                assert len(selected.encode()) <= 512*1024
                assert 'system-crash-current.txt' in (root/'export.txt').read_text()
                if name == 'report-bounded':
                    assert report_result['external_report_content'] == 'selected_sections_saved_incomplete'
                else:
                    assert report_result['external_report_content'] == 'selected_sections_saved'
                    assert event['external_report_content'] == 'pending'
                    assert event['received_unix_ms'] == report_result['event_received_unix_ms']
                    assert records.index(event) < records.index(report_result)
                    # Report rotation survives process restart and ordinary session-log rotation.
                    first = selected
                    (logdir/leaf).write_text(report.replace('0x1234', '0x5678'))
                    run(name, root)
                    assert (root/'logs/system-crash-previous.txt').read_text() == first
                    assert '0x5678' in (root/'logs/system-crash-current.txt').read_text()
            elif name.startswith('report-'):
                assert not (root/'logs/system-crash-current.txt').exists()
                assert report_result['external_report_content'] in ('rejected_identity_or_path', 'unavailable', 'rejected_report_header_identity')
    result['passed'] = True
except Exception as error:
    result['passed'] = False
    result['error'] = repr(error)
    raise
finally:
    (out/'host-results.json').write_text(json.dumps(result, indent=2)+'\n')
print(json.dumps(result, indent=2))
