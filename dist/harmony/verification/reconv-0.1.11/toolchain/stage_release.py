#!/usr/bin/env python3
"""Stage the 0.1.11 DevEco/source archives after a verified clean-commit HAP build."""
import argparse
import gzip
import hashlib
import json
from pathlib import Path
import shutil
import subprocess
import zipfile


def sha(path):
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--workspace', type=Path, required=True)
    parser.add_argument('--commit', required=True)
    args = parser.parse_args()
    root = args.workspace.resolve()
    repo = root / 'ScarletNX'
    release = root / 'release011'
    evidence = root / 'verification011/native-build'
    native = repo / 'build-harmony/native-arm64'
    project = release / 'ScarletNX-Harmony-0.1.11-DevEco'
    devzip = release / 'ScarletNX-Harmony-0.1.11-DevEco.zip'
    source = release / 'ScarletNX-Harmony-0.1.11-source.tar.gz'
    hap = release / 'ScarletNX-Harmony-0.1.11-reconv-arm64-unsigned.hap'

    def git(*argv):
        return subprocess.check_output(['git', '-C', str(repo), *argv], text=True).strip()

    assert git('rev-parse', 'HEAD') == args.commit and not git('status', '--porcelain=v1')
    assert len(args.commit) == 40
    for output in [project, devzip, source]:
        assert not output.exists(), 'Choose fresh staging outputs'
    packing = json.loads((root / 'packaging-0.1.11/final-comparison.json').read_text())
    assert packing['native_commit'] == args.commit and packing['sha256'] == sha(hap)
    assert packing['version_name'] == '0.1.11-reconv'
    assert packing['crc_ok'] and packing['every_packaged_payload_matches_staged_input']
    assert (evidence / 'final-package-verification.json').is_file()
    verified = json.loads((evidence / 'final-package-verification.json').read_text())
    assert verified['source_commit'] == args.commit and verified['hap_sha256'] == sha(hap)

    command = ['python3', str(repo / 'dist/harmony/tools/prepare-prebuilt.py'),
               '--project', str(repo / 'dist/harmony'), '--native-dir', str(native),
               '--out', str(project), '--sdk-native', str(root / 'tooling/sdk/native'),
               '--licenses-dir', str(repo / 'build-harmony/install/share/licenses/scarletnx')]
    result = subprocess.run(command, capture_output=True, text=True)
    (root / 'packaging-0.1.11/dev-project-stage.log').write_text(result.stdout + result.stderr)
    assert result.returncode == 0
    shutil.copy2(repo / 'scripts/extract-harmony-gpu-captures.py',
                 project / 'tools/extract-harmony-gpu-captures.py')
    # The staging helper excludes .log files, including this release's host regression logs.
    # Restore only the reviewed current-release evidence, then add post-commit native build verification.
    shutil.copytree(repo / 'dist/harmony/verification/reconv-0.1.11',
                    project / 'verification/reconv-0.1.11', dirs_exist_ok=True)
    target_evidence = project / 'verification/reconv-0.1.11/native-build'
    assert not target_evidence.exists()
    shutil.copytree(evidence, target_evidence)
    for name in ['libmain.so', 'libSDL3.so', 'libc++_shared.so']:
        assert sha(native / name) == sha(project / 'entry/libs/arm64-v8a' / name)
    app = json.loads((project / 'AppScope/app.json5').read_text())
    assert app['app']['versionName'] == '0.1.11-reconv' and app['app']['versionCode'] == 10012

    with zipfile.ZipFile(devzip, 'w', zipfile.ZIP_DEFLATED, compresslevel=6) as archive:
        for path in sorted(project.rglob('*')):
            assert not path.is_symlink(), 'Unexpected symlink in staged project'
            if path.is_file():
                archive.write(path, path.relative_to(release).as_posix())
    with zipfile.ZipFile(devzip) as archive:
        assert archive.testzip() is None
        assert len(archive.namelist()) == len(set(archive.namelist()))
        for path in project.rglob('*'):
            if path.is_file():
                assert archive.read(path.relative_to(release).as_posix()) == path.read_bytes()

    tar = subprocess.check_output(['git', '-C', str(repo), 'archive', '--format=tar',
                                   '--prefix=ScarletNX/', args.commit])
    with source.open('xb') as stream:
        with gzip.GzipFile(filename='', fileobj=stream, mode='wb', mtime=0, compresslevel=9) as archive:
            archive.write(tar)
    assert git('rev-parse', 'HEAD') == args.commit and not git('status', '--porcelain=v1')
    manifest = {'source_commit': args.commit, 'source_clean': True, 'signed': False, 'phone_tested': False,
                'version_name': '0.1.11-reconv', 'version_code': 10012, 'build_version': '13',
                'artifacts': [{'path': str(path), 'bytes': path.stat().st_size, 'sha256': sha(path)}
                              for path in [hap, devzip, source]]}
    (release / 'release-manifest.json').write_text(json.dumps(manifest, ensure_ascii=False, indent=2) + '\n')
    print(json.dumps(manifest, ensure_ascii=False, indent=2))


if __name__ == '__main__':
    main()
