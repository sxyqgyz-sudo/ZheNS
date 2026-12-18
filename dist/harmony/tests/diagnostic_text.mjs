// SPDX-License-Identifier: GPL-3.0-or-later
// Host checks for the actual ArkTS text functions and header method.
// Node's TypeScript stripper is not a HarmonyOS SDK/ArkTS compiler.
import assert from 'node:assert/strict';
import { readFileSync } from 'node:fs';
import { stripTypeScriptTypes } from 'node:module';
import { fileURLToPath } from 'node:url';
import vm from 'node:vm';

const root = new URL('../entry/src/main/ets/', import.meta.url);
const textSource = readFileSync(new URL('diagnostics/DiagnosticText.ets', root), 'utf8');
const js = stripTypeScriptTypes(textSource.replace(/^export /gm, ''));
const context = vm.createContext({});
vm.runInContext(js + '\nglobalThis.api = { limitDiagnosticUtf8, diagnosticLine };', context);
const { limitDiagnosticUtf8: limit, diagnosticLine: line } = context.api;

const samples = [
  '', 'plain ASCII', '鸿蒙日志', 'A\u0000B', 'é€汉😀Z',
  '\uD800', '\uDC00', '\uD800x', 'A😀B',
  '设备\n导入失败\r\n'.repeat(400), '😀'.repeat(2100),
  '\u0000'.repeat(100) + 'end'
];
let cases = 0;
for (const input of samples) {
  for (const budget of [0, 1, 2, 3, 4, 5, 11, 600, 3900, 4095]) {
    const result = limit(input, budget);
    assert(Buffer.byteLength(result, 'utf8') <= budget);
    assert(!result.includes('\u0000'));
    const clean = input.replace(/\u0000/g, '');
    assert(clean.startsWith(result));
    // A valid pair in the source must not become a dangling high surrogate.
    if (result.length < clean.length && result.length > 0) {
      const last = clean.charCodeAt(result.length - 1);
      const next = clean.charCodeAt(result.length);
      assert(!(last >= 0xD800 && last <= 0xDBFF && next >= 0xDC00 && next <= 0xDFFF));
    }
    ++cases;
  }
}
assert.equal(limit('A😀B', 4), 'A');
assert.equal(limit('A😀B', 5), 'A😀');
assert.equal(limit('汉a', 3), '汉');
assert.equal(limit('a', Number.NaN), '');
assert.equal(limit('a', Number.POSITIVE_INFINITY), '');
assert.equal(line('a\r\nb\u0000', 10), 'a  b');

// Exercise the actual Index.diagnosticHeader body, without the ArkUI DSL.
const index = readFileSync(new URL('pages/Index.ets', root), 'utf8');
const start = index.indexOf('  private diagnosticHeader(): string {');
const end = index.indexOf('  private async exportLogs()', start);
assert(start >= 0 && end > start);
const headerClass = stripTypeScriptTypes('class HeaderHarness {\n' + index.slice(start, end) + '\n}');
const snapshot = 'WC declared=yes at=granted\n' + 'p'.repeat(570);
const data = {
  deviceType: 'phone', productModel: '型'.repeat(1000),
  marketName: '😀'.repeat(1000), osFullName: '鸿蒙'.repeat(1000), sdkApiVersion: 26
};
const headerContext = vm.createContext({
  diagnosticLine: line, limitDiagnosticUtf8: limit,
  collectExecutionPolicy: () => snapshot, deviceInfo: data
});
vm.runInContext(headerClass + '\nglobalThis.header = new HeaderHarness();', headerContext);
Object.assign(headerContext.header, {
  versionName: '0.1.8', executionPolicyAtStart: snapshot,
  startupError: '错\u0000误😀'.repeat(1000), importDiagnostic: '导入\n错误'.repeat(1000)
});
const header = headerContext.header.diagnosticHeader();
assert(Buffer.byteLength(header, 'utf8') <= 3900);
assert.equal(header.split('WC declared=yes at=granted').length - 1, 2);
assert(header.includes('SDK API: 26'));
assert(header.includes('Device security mode: unknown (not collected by this build)'));
assert(header.includes('ArkTS startup error:'));
assert(header.includes('Last file import (current process only):'));
assert(!header.includes('\u0000'));
// Device metadata failure must preserve snapshots and other export information.
Object.defineProperty(data, 'deviceType', { get() { throw new Error('unavailable'); } });
const unavailable = headerContext.header.diagnosticHeader();
assert(unavailable.includes('Public device information unavailable.'));
assert(unavailable.includes('WC declared=yes at=granted'));
assert(unavailable.includes('Last file import (current process only):'));

console.log(JSON.stringify({
  status: 'passed', unicode_samples: samples.length, budgets_per_sample: 10,
  range_cases: cases, worst_header_utf8_bytes: Buffer.byteLength(header, 'utf8'),
  source: fileURLToPath(new URL('diagnostics/DiagnosticText.ets', root)),
  boundary: 'Host execution of stripped TypeScript only; no SDK build or device result.'
}, null, 2));
