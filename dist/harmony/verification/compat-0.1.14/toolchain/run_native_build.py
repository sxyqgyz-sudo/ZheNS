#!/usr/bin/env python3
"""Build the actual OHOS ARM64 target from a clean, explicit source commit."""
import argparse
from datetime import datetime, timezone
import json
from pathlib import Path
import shutil
import subprocess
import time

parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument('--workspace', type=Path, required=True)
parser.add_argument('--commit', required=True)
args = parser.parse_args()
root = args.workspace.resolve()
repo = root / 'ScarletNX'
evidence = root / 'verification014/native-build'
evidence.mkdir(parents=True, exist_ok=True)

def git(*argv):
    return subprocess.check_output(['git', '-C', str(repo), *argv], text=True).strip()

def now():
    return datetime.now(timezone.utc).isoformat()

assert len(args.commit) == 40 and all(c in '0123456789abcdef' for c in args.commit)
assert git('rev-parse', 'HEAD') == args.commit and not git('status', '--porcelain=v1')
log = evidence / 'native-build-final-0.1.14.log'
report = evidence / 'native-build-final-0.1.14.json'
assert not log.exists() and not report.exists(), 'Do not overwrite previous build evidence'
command = ['python3', str(repo / 'scripts/build-harmony-native.py'),
           '--sdk-native', str(root / 'tooling/sdk/native'),
           '--cmake', str(root / 'tooling/pylibs/cmake/data/bin/cmake'),
           '--build-dir', str(repo / 'build-harmony'), '--jobs', '6']
record = {'native_code_commit': args.commit, 'branch': git('branch', '--show-current'),
          'command': command, 'started_utc': now(), 'native_target': 'aarch64-linux-ohos',
          'tree_status_before': '', 'phone_execution': False}
started = time.monotonic()
with log.open('xb') as stream:
    result = subprocess.run(command, cwd=repo, stdout=stream, stderr=subprocess.STDOUT)
record.update(exit=result.returncode, elapsed_seconds=round(time.monotonic()-started, 3),
              finished_utc=now(), tree_status_after=git('status', '--porcelain=v1'),
              head_after=git('rev-parse', 'HEAD'))
report.write_text(json.dumps(record, indent=2)+'\n')
print(json.dumps(record, indent=2))
assert result.returncode == 0, 'Native build failed; inspect recorded log'
assert not record['tree_status_after'] and record['head_after'] == args.commit
for source in [repo / 'build-harmony/harmony-toolchain/scarletnx-generated.json',
               repo / 'build-harmony/generated/snx_commit.h']:
    assert source.is_file(), source
    shutil.copy2(source, evidence / source.name)
