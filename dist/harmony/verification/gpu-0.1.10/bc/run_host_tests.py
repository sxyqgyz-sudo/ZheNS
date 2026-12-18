#!/usr/bin/env python3
"""Host-only BC verification: mocked Vulkan capabilities, shader CPU simulations, SPIR-V validation.
No Vulkan driver or physical HarmonyOS phone is used by this script.
Run: python3 verification010/bc/run_host_tests.py
Outputs exact argv/exit status to results.json and each command's text to a .log.
"""
from pathlib import Path
import json
import os
import subprocess

here = Path(__file__).resolve().parent
workspace = here.parents[1]
repo = workspace / 'ScarletNX'
out = here / 'rerun'
out.mkdir(parents=True, exist_ok=True)
cc = workspace / 'tooling/clang19/usr/bin/clang-19'
env = dict(os.environ)
env['LD_LIBRARY_PATH'] = str(workspace / 'tooling/clang19/usr/lib/x86_64-linux-gnu')
volk = repo / '.cache/cpm/volk/vulkan-sdk-1.4.363.0'
headers = repo / '.cache/cpm/vulkan-headers/v1.4.367/include'
glsldir = repo / '.cache/cpm/glslang-tools-linux-x86_64/16.6.0/bin'
glslang = glsldir / 'glslangValidator'
if not glslang.exists(): glslang = glsldir / 'glslang'
spirvval = repo / 'build-harmony/spirv-tools/bin/spirv-val'
records = []
def run(name, cmd, expected=0):
    cmd = [str(x) for x in cmd]
    p = subprocess.run(cmd, cwd=repo, env=env, capture_output=True, text=True)
    (out / (name + '.log')).write_text(p.stdout + p.stderr)
    records.append({'name': name, 'argv': cmd, 'cwd': str(repo), 'exit_code': p.returncode,
                    'expected_exit_code': expected, 'passed': p.returncode == expected})
    (out / 'results.json').write_text(json.dumps(records, indent=2) + '\n')
    print(name + ': ' + str(p.returncode) + (' PASS' if p.returncode == expected else ' FAIL'), flush=True)
    if p.returncode != expected:
        print((p.stdout + p.stderr)[-4000:], flush=True)
        raise SystemExit(1)

run('compiler-version', [cc, '--version'])
run('build-settingsgen', [cc, '-std=c23', '-O1', 'tools/settingsgen/settingsgen.c', '-o', out/'settingsgen-tool'])
(out/'settingsgen').mkdir(exist_ok=True)
run('settingsgen', [out/'settingsgen-tool', '--out', out/'settingsgen', '--bans', 'src/common/gpu/vk/extension_bans.txt',
                    '--hooks', 'src/nx/nn/hooks.hook', 'src/nx/runtime/settings.txt'])
incs = ['-Isrc', '-I'+str(out/'settingsgen'), '-I'+str(volk), '-I'+str(headers)]
base = [cc, '-std=gnu23', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-Wno-missing-field-initializers'] + incs
for name, defs in [('vk-block-formats', []), ('vk-block-formats-ohos', ['-D__OHOS__=1'])]:
    run('build-'+name, base+defs+['tests/vk_block_formats.c', 'src/nx/gpu/vk/format.c', volk/'volk.c', '-ldl', '-o', out/name])
    run(name, [out/name])
run('build-bc-progress', [cc, '-std=gnu23', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-Isrc',
                         'tests/bc_progress.c', '-o', out/'bc-progress'])
run('bc-progress', [out/'bc-progress'])
# Compile the production reporting functions verbatim with a fake clock/log sink.
fixture = (here/'bc-report-throttle-production.c').read_text()
source = (repo/'src/nx/gpu/vk/texconv.c').read_text()
beg = source.index('static SnxBcProgress g_tc_bc_progress;')
end = source.index("/* mode's build", beg)
fixture = fixture[:fixture.index('static SnxBcProgress g_tc_bc_progress;')] + source[beg:end] + fixture[fixture.index('static unsigned checks, failures;'):]
(out/'bc-report-throttle-production.c').write_text(fixture)
run('build-bc-report-throttle', [cc, '-std=gnu23', '-O1', '-g', '-Wall', '-Wextra', '-Werror', '-Isrc',
                                out/'bc-report-throttle-production.c', '-o', out/'bc-report-throttle'])
run('bc-report-throttle', [out/'bc-report-throttle'])
for lib in ['etc2', 'bcn', 'half']:
    run('build-ref-'+lib, [cc, '-std=gnu23', '-O2', '-g', '-Isrc', '-Itests', '-c',
                           'tests/support/'+lib+'.c', '-o', out/(lib+'.o')])
cpp = [cc, '--driver-mode=g++', '-std=c++23', '-O2', '-g', '-Isrc', '-Itests/glsl']
run('build-texconv-glsl', cpp+['tests/glsl/texconv_glsl.cpp', out/'etc2.o', out/'bcn.o', out/'half.o', '-o', out/'texconv-glsl'])
run('texconv-glsl', [out/'texconv-glsl'])
run('build-bcn-decode', [cc, '-std=gnu23', '-O2', '-g', '-Isrc', '-Itests', 'tests/bcn_decode.c', out/'bcn.o', '-o', out/'bcn-decode'])
run('bcn-decode', [out/'bcn-decode'])
run('build-bcn-etc2-glsl', cpp+['tests/glsl/bcn_etc2_glsl.cpp', 'tests/glsl/bcn_etc2_cpu.cpp',
                               'tests/glsl/bc7_cpu.cpp', out/'etc2.o', out/'bcn.o', '-o', out/'bcn-etc2-glsl'])
run('bcn-etc2-glsl', [out/'bcn-etc2-glsl'])
run('build-tex-upload-rows', base+['-ffunction-sections', '-fdata-sections', '-Wl,--gc-sections',
    'tests/tex_upload_rows.c', 'tests/tracy_stubs.c', 'src/nx/gpu/texture/blocklinear.c',
    'src/common/platform/time.c', 'src/common/utilities/base.c', out/'settingsgen/settings.c', '-o', out/'tex-upload-rows'])
run('tex-upload-rows', [out/'tex-upload-rows'])
run('spirv-val-version', [spirvval, '--version'])
for name, defs in [('texconv-plain', []), ('texconv-etc2', ['-DSNX_TC_ETC2=1']),
                   ('texconv-etc2-dot', ['-DSNX_TC_ETC2=1', '-DSNX_BC7_DOT=1'])]:
    run('glsl-'+name, [glslang, '-V', '--target-env', 'vulkan1.3', '-S', 'comp', '-Isrc/nx/gpu/texture'] +
                      defs + ['src/nx/gpu/texture/texconv.comp', '-o', out/(name+'.spv')])
    run('validate-'+name, [spirvval, '--target-env', 'vulkan1.3', out/(name+'.spv')])
print('All host-only checks passed; no device execution was performed.', flush=True)
