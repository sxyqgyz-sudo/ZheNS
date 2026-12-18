#!/usr/bin/env python3
"""Run the actual native diagnostic formatter with narrow public SDK mocks on the host."""
import argparse
import hashlib
import json
from pathlib import Path
import subprocess

root = Path(__file__).resolve().parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--cc', default='cc')
parser.add_argument('--output', type=Path, default=root.parent / 'verification012/execution-environment')
args = parser.parse_args()
out = args.output.resolve()
out.mkdir(parents=True, exist_ok=True)
mocks = out / 'mock-headers'
for name in ('accesstoken', 'bundle'):
    (mocks / name).mkdir(parents=True, exist_ok=True)
(mocks / 'accesstoken/ability_access_control.h').write_text(
    '#include <stdbool.h>\nbool OH_AT_CheckSelfPermission(const char* permission);\n')
(mocks / 'bundle/native_interface_bundle.h').write_text(
    '#include <stdbool.h>\n'
    'typedef struct { char* bundleName; char* fingerprint; } OH_NativeBundle_ApplicationInfo;\n'
    'OH_NativeBundle_ApplicationInfo OH_NativeBundle_GetCurrentApplicationInfo(void);\n'
    'bool OH_NativeBundle_IsDebugMode(bool* value);\n')
command = [args.cc, '-std=gnu11', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
           '-I'+str(mocks), '-I'+str(root/'src'), str(root/'src/gui/harmony_execution.c'),
           str(root/'tests/harmony_execution.c'), '-Wl,--wrap=dlsym,--wrap=free',
           '-pthread', '-ldl', '-o', str(out/'harmony-execution-test')]
build = subprocess.run(command, text=True, capture_output=True)
(out/'host-build.log').write_text(build.stdout + build.stderr)
result = {'compile_command': command, 'compile_exit': build.returncode,
          'source_sha256': {p: hashlib.sha256((root/p).read_bytes()).hexdigest() for p in
                           ('src/gui/harmony_execution.c', 'src/gui/harmony_execution.h',
                            'tests/harmony_execution.c', 'tests/harmony_execution.py')},
          'limitations': 'Public permission, bundle, optional symbol APIs mocked. Not a phone or grant verification.'}
if not build.returncode:
    run = subprocess.run([str(out/'harmony-execution-test')], text=True, capture_output=True, timeout=15)
    (out/'host-test.log').write_text(run.stdout + run.stderr)
    result.update(run_exit=run.returncode, output=run.stdout + run.stderr)
(out/'host-results.json').write_text(json.dumps(result, indent=2)+'\n')
print(json.dumps(result, indent=2))
raise SystemExit(result.get('run_exit', build.returncode))
