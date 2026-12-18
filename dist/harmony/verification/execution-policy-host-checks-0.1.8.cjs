// Host-only behavior checks for the standard TypeScript subset of ExecutionPolicy.ets.
// No Harmony SDK type checking, ArkTS compilation, device API or permission grant is exercised.
'use strict';
const fs = require('node:fs');
const path = require('node:path');
const vm = require('node:vm');
const assert = require('node:assert/strict');
const { stripTypeScriptTypes } = require('node:module');
const { createHash } = require('node:crypto');
const sourcePath = path.resolve(process.argv[2] || path.join(__dirname,
  '../ScarletNX/dist/harmony/entry/src/main/ets/diagnostics/ExecutionPolicy.ets'));
const outputPath = process.argv[3] ? path.resolve(process.argv[3]) : undefined;
const source = fs.readFileSync(sourcePath, 'utf8');
const executable = stripTypeScriptTypes(source.replace(/^import .*;\r?$/gm, '')
  .replace(/^export function collectExecutionPolicy/m, 'function collectExecutionPolicy'),
  { mode: 'strip', sourceUrl: sourcePath });
const names = [
  'ohos.permission.kernel.ALLOW_WRITABLE_CODE_MEMORY',
  'ohos.permission.kernel.ALLOW_EXECUTABLE_FORT_MEMORY',
  'ohos.permission.kernel.ALLOW_USE_JITFORT_INTERFACE'
];
const flags = { GET_BUNDLE_INFO_WITH_APPLICATION: 1,
  GET_BUNDLE_INFO_WITH_REQUESTED_PERMISSION: 16, GET_BUNDLE_INFO_WITH_SIGNATURE_INFO: 128 };
const marker = 'DO_NOT_EXPORT_TOKEN_UDID_APPID_PATH_SECRET';
let assertions = 0;
let maxTextLength = 0;
const cases = [];
function check(value, message) { assertions++; assert.ok(value, message); }
function equal(a, b, message) { assertions++; assert.deepEqual(a, b, message); }
function model(overrides = {}) {
  return Object.assign({
    app: { targetVersion: 60000020, appInfo: { accessTokenId: 987654321,
      debug: true, appProvisionType: 'debug', appId: marker, uid: marker, codePath: marker } },
    declarations: { reqPermissionDetails: names.map(name => ({ name })),
      permissionGrantStates: [1, 1, 1] },
    signature: { signatureInfo: { fingerprint: 'AB'.repeat(32), appId: marker,
      certificate: marker, appIdentifier: marker } },
    states: [0, -1, 0]
  }, overrides);
}
function run(state) {
  const calls = { flags: [], permissions: [], request: 0 };
  const bundleManager = {
    BundleFlag: flags,
    PermissionGrantState: { PERMISSION_GRANTED: 1, PERMISSION_DENIED: 0 },
    getBundleInfoForSelfSync(flag) {
      calls.flags.push(flag);
      if (flag === flags.GET_BUNDLE_INFO_WITH_APPLICATION) { if ('appError' in state) throw state.appError; return state.app; }
      if (flag === flags.GET_BUNDLE_INFO_WITH_REQUESTED_PERMISSION) { if ('declarationError' in state) throw state.declarationError; return state.declarations; }
      if (flag === flags.GET_BUNDLE_INFO_WITH_SIGNATURE_INFO) { if ('signatureError' in state) throw state.signatureError; return state.signature; }
      throw new Error('Unexpected flag');
    }
  };
  if (state.missingBundleApi) bundleManager.getBundleInfoForSelfSync = undefined;
  const abilityAccessCtrl = {
    GrantStatus: { PERMISSION_GRANTED: 0, PERMISSION_DENIED: -1 },
    createAtManager() {
      if ('managerError' in state) throw state.managerError;
      return {
        checkAccessTokenSync(token, name) {
          check(token === 987654321, 'Only the current self token may be queried');
          calls.permissions.push(name);
          const index = names.indexOf(name);
          check(index >= 0, 'Only the exact three public kernel permission names may be queried');
          if (state.permissionErrors && Object.hasOwn(state.permissionErrors, index)) throw state.permissionErrors[index];
          return state.states[index];
        },
        requestPermissionsFromUser() { calls.request++; throw new Error('Permission requests forbidden'); }
      };
    }
  };
  const context = vm.createContext({ bundleManager, abilityAccessCtrl });
  const collect = vm.runInContext(`${executable}\ncollectExecutionPolicy;`, context);
  const text = collect();
  check(typeof text === 'string', 'Result must be text');
  check(text.length <= 600, 'Module must preserve its 600-character contract');
  check(/^[\x20-\x7e]*$/.test(text), 'Output must be ASCII and single-line');
  equal(Buffer.byteLength(text, 'utf8'), text.length, 'ASCII character and byte counts must match');
  check(!text.includes(marker), 'Unrequested identifiers and free-form errors must not escape');
  check(!text.includes('987654321'), 'The raw access token must not be exported');
  equal(calls.request, 0, 'Read-only sampling must not request grants');
  check(text.includes('profile=not-inspected'), 'Public snapshots must not claim Profile inspection');
  check(text.includes('security-mode=not-collected'), 'No device security-mode API is called in this module');
  maxTextLength = Math.max(maxTextLength, text.length);
  return { text, calls, collect };
}
function test(name, task) { task(); cases.push({ name, status: 'PASS' }); }

test('Public AtManager encoding is independent of BundleInfo grant states', () => {
  const r = run(model());
  check(r.text.includes('WC{declared=yes,at=granted(0)}'), 'WC should use AtManager 0');
  check(r.text.includes('FORT{declared=yes,at=denied(-1)}'), 'FORT should use AtManager -1');
  equal(r.calls.permissions, names, 'Query each exact permission once');
});
test('A missing declaration does not overwrite a granted token observation', () => {
  const r = run(model({ declarations: { reqPermissionDetails: [], permissionGrantStates: [] } }));
  check(r.text.includes('WC{declared=no,at=granted(0)}'), 'Declarations and token results are distinct');
});
test('One permission API failure does not suppress the other permission checks', () => {
  const r = run(model({ permissionErrors: { 1: { code: 12100001, message: marker } } }));
  check(r.text.includes('FORT{declared=yes,at=unknown(code=12100001)}'), 'Exception is unknown, not denied');
  check(r.text.includes('JITFORT{declared=yes,at=granted(0)}'), 'Continue after FORT fails');
  equal(r.calls.permissions.length, 3, 'All three checks are attempted');
});
test('Self application lookup failure preserves declaration and signature observations', () => {
  const r = run(model({ appError: { code: 401, message: marker } }));
  check(r.text.includes('WC{declared=yes,at=unknown}'), 'Declarations remain visible without a token');
  check(r.text.includes(`certSha256=${'ab'.repeat(32)}`), 'Signature query remains independent');
  equal(r.calls.permissions.length, 0, 'Do not query an invented token');
});
test('Declaration lookup failure preserves token observations', () => {
  const r = run(model({ declarationError: { code: 401, message: marker } }));
  check(r.text.includes('WC{declared=unknown,at=granted(0)}'), 'Declaration failure is not declared=no');
  equal(r.calls.permissions.length, 3, 'Token API remains independent');
});
test('Signature lookup failure does not invalidate permission observations', () => {
  const r = run(model({ signatureError: { code: 401, message: marker } }));
  check(r.text.includes('FORT{declared=yes,at=denied(-1)}'), 'Permission result survives');
  check(r.text.includes('certSha256=unknown'), 'No substitute identity is logged');
});
test('Access manager creation failure leaves declarations and signature available', () => {
  const r = run(model({ managerError: { code: 401, message: marker } }));
  check(r.text.includes('JITFORT{declared=yes,at=unknown(code=401)}'), 'Factory failure is unknown');
  check(r.text.includes('sig=ok'), 'Signature lookup still occurs');
});
test('Thrown null, strings and errors without numeric codes are unknown', () => {
  const r = run(model({ permissionErrors: { 0: null, 1: marker, 2: { code: marker, message: marker } } }));
  check(!r.text.includes('at=denied'), 'No exception may become denied');
  equal((r.text.match(/at=unknown\(code=unknown\)/g) || []).length, 3, 'No free-form thrown data leaks');
});
test('Unexpected raw permission result is not interpreted using another enum', () => {
  const r = run(model({ states: [1, -1, 0] }));
  check(r.text.includes('WC{declared=yes,at=unknown(raw=1)}'), 'BundleInfo granted=1 must not affect AtManager handling');
});
test('Invalid self token does not authorize a query for a different identity', () => {
  const r = run(model({ app: { targetVersion: 26, appInfo: { accessTokenId: 0, debug: false,
    appProvisionType: 'release' } } }));
  equal(r.calls.permissions.length, 0, 'Zero is not an application token');
  check(r.text.includes('at=unknown'), 'Unqueried is not denied');
});
test('Only complete hexadecimal fingerprints and enum provision values are exported', () => {
  const r = run(model({ app: { targetVersion: Number.NaN, appInfo: { accessTokenId: 987654321,
    debug: marker, appProvisionType: marker + '中文\n' } },
    signature: { signatureInfo: { fingerprint: marker.repeat(1000) } } }));
  check(r.text.includes('target=unknown debug=unknown provision=unknown'), 'Unrecognized metadata stays unknown');
  check(r.text.includes('certSha256=unknown'), 'Certificate bodies and arbitrary identifiers must be rejected');
});
test('Colon-separated SHA-256 normalizes to exactly 64 hexadecimal digits', () => {
  const r = run(model({ signature: { signatureInfo: { fingerprint: Array(32).fill('AB').join(':') } } }));
  check(r.text.includes(`certSha256=${'ab'.repeat(32)}`), 'Normalize a complete fingerprint safely');
});
test('Malformed declaration records cannot establish missing names', () => {
  const r = run(model({ declarations: { reqPermissionDetails: [{ name: names[0] }, null] } }));
  check(r.text.includes('WC{declared=yes'), 'A valid matched name is still observed');
  check(r.text.includes('FORT{declared=unknown'), 'A malformed list is not evidence of absence');
});
test('Bounded declaration scan does not convert an unscanned permission to absent', () => {
  const details = Array.from({ length: 513 }, (_, i) => ({ name: i === 512 ? names[2] : 'other.permission' }));
  const r = run(model({ declarations: { reqPermissionDetails: details } }));
  check(r.text.includes('JITFORT{declared=unknown'), 'Truncation must remain unknown');
  check(r.text.includes('decl=incomplete'), 'State includes the observation limit');
});
test('Unavailable public API methods do not throw out of the diagnostic collector', () => {
  const r = run(model({ missingBundleApi: true }));
  check(r.text.includes('at=unknown'), 'No fabricated permission outcome');
  equal(r.calls.permissions.length, 0, 'No token was available');
});
test('Largest accepted numeric values preserve the complete ASCII output budget', () => {
  const number = -Number.MAX_SAFE_INTEGER;
  const r = run(model({ declarationError: { code: number }, signatureError: { code: number },
    permissionErrors: { 0: { code: number }, 1: { code: number }, 2: { code: number } },
    app: { targetVersion: Number.MAX_SAFE_INTEGER,
      appInfo: { accessTokenId: 987654321, debug: true, appProvisionType: 'release' } } }));
  check(!r.text.includes('format-limit'), 'Expected maximum values must fit without losing useful observations');
  check(r.text.includes('JITFORT{declared=unknown,at=unknown(code=-9007199254740991)}'), 'Last permission is not truncated');
});
test('Repeated calls re-query current state instead of caching the startup observation', () => {
  const m = model();
  const r = run(m);
  m.states[0] = -1;
  const second = r.collect();
  check(second.includes('WC{declared=yes,at=denied(-1)}'), 'Export-time state must be newly sampled');
  check(r.text.includes('WC{declared=yes,at=granted(0)}'), 'Previously returned snapshot remains unchanged');
});

const summary = {
  status: 'PASS', scope: 'Node host mocks of stripped standard TypeScript; not Harmony SDK or ArkTS compilation',
  source: sourcePath, source_sha256: createHash('sha256').update(source).digest('hex'),
  node: process.version, cases: cases.length, assertions, max_snapshot_ascii_bytes: maxTextLength,
  snapshot_budget_bytes: 600, sdk_compiled: false, phone_executed: false,
  sdk_mocks_use_real_public_enum_encodings: true, production_permission_requests: 0, results: cases
};
if (outputPath) fs.writeFileSync(outputPath, JSON.stringify(summary, null, 2) + '\n');
console.log(JSON.stringify({ status: summary.status, cases: summary.cases, assertions,
  max_snapshot_ascii_bytes: maxTextLength, sdk_compiled: false, phone_executed: false }, null, 2));
