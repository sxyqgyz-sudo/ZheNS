// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// Read-only observations. Public permission results are not a Profile or RX guarantee.
import { abilityAccessCtrl, bundleManager, Permissions } from '@kit.AbilityKit';
import { BusinessError } from '@kit.BasicServicesKit';

class PermissionObservation {
  label: string;
  name: Permissions;
  declared: string = 'unknown';
  access: string = 'unknown';

  constructor(label: string, name: Permissions) {
    this.label = label;
    this.name = name;
  }

  text(): string {
    return `${this.label}{declared=${this.declared},at=${this.access}}`;
  }
}

function integerText(value: number): string {
  if (!Number.isSafeInteger(value)) {
    return 'unknown';
  }
  return value.toString();
}

function errorCode(error: BusinessError): string {
  if (error !== undefined && error !== null && typeof error.code === 'number') {
    return integerText(error.code);
  }
  return 'unknown';
}

function certificateFingerprint(value: string): string {
  // Accept only a complete SHA-256 value, never certificate text or another identifier.
  if (typeof value !== 'string') {
    return 'unknown';
  }
  if (value.length === 64 && /^[0-9a-fA-F]{64}$/.test(value)) {
    return value.toLowerCase();
  }
  if (value.length === 95 && /^([0-9a-fA-F]{2}:){31}[0-9a-fA-F]{2}$/.test(value)) {
    return value.replace(/:/g, '').toLowerCase();
  }
  return 'unknown';
}

/** ASCII only, at most 600 characters. Never requests permissions or controls startup. */
export function collectExecutionPolicy(): string {
  const observations: PermissionObservation[] = [
    new PermissionObservation('WC', 'ohos.permission.kernel.ALLOW_WRITABLE_CODE_MEMORY'),
    new PermissionObservation('FORT', 'ohos.permission.kernel.ALLOW_EXECUTABLE_FORT_MEMORY'),
    new PermissionObservation('JITFORT', 'ohos.permission.kernel.ALLOW_USE_JITFORT_INTERFACE')
  ];
  let tokenId: number = 0;
  let target: string = 'unknown';
  let debug: string = 'unknown';
  let provision: string = 'unknown';
  let fingerprint: string = 'unknown';
  let appQuery: string = 'unknown';
  let declarationQuery: string = 'unknown';
  let signatureQuery: string = 'unknown';

  // Keep optional signature and declaration queries independent of the self-token query.
  try {
    const own = bundleManager.getBundleInfoForSelfSync(bundleManager.BundleFlag.GET_BUNDLE_INFO_WITH_APPLICATION);
    if (Number.isSafeInteger(own.targetVersion) && own.targetVersion >= 0) {
      target = integerText(own.targetVersion);
    }
    const app = own.appInfo;
    if (Number.isSafeInteger(app.accessTokenId) && app.accessTokenId > 0) {
      tokenId = app.accessTokenId;
    }
    if (typeof app.debug === 'boolean') {
      debug = app.debug ? 'yes' : 'no';
    }
    if (app.appProvisionType === 'debug' || app.appProvisionType === 'release') {
      provision = app.appProvisionType;
    }
    appQuery = 'ok';
  } catch (error) {
    appQuery = `unknown(code=${errorCode(error as BusinessError)})`;
  }

  try {
    const own = bundleManager.getBundleInfoForSelfSync(
      bundleManager.BundleFlag.GET_BUNDLE_INFO_WITH_REQUESTED_PERMISSION);
    const declarations = own.reqPermissionDetails;
    if (Array.isArray(declarations)) {
      // A malformed or truncated list cannot establish that an unmatched name is absent.
      let complete: boolean = declarations.length <= 512;
      const count: number = Math.min(declarations.length, 512);
      for (let i: number = 0; i < count; ++i) {
        const item = declarations[i];
        if (item === undefined || item === null || typeof item.name !== 'string') {
          complete = false;
          continue;
        }
        for (const observation of observations) {
          if (item.name === observation.name) {
            observation.declared = 'yes';
          }
        }
      }
      for (const observation of observations) {
        if (complete && observation.declared !== 'yes') {
          observation.declared = 'no';
        }
      }
      declarationQuery = complete ? 'ok' : 'incomplete';
    }
  } catch (error) {
    declarationQuery = `unknown(code=${errorCode(error as BusinessError)})`;
  }

  if (tokenId > 0) {
    try {
      const manager = abilityAccessCtrl.createAtManager();
      for (const observation of observations) {
        try {
          const state: abilityAccessCtrl.GrantStatus = manager.checkAccessTokenSync(tokenId, observation.name);
          // These are AtManager GrantStatus values, not BundleInfo PermissionGrantState values.
          if (state === abilityAccessCtrl.GrantStatus.PERMISSION_GRANTED) {
            observation.access = 'granted(0)';
          } else if (state === abilityAccessCtrl.GrantStatus.PERMISSION_DENIED) {
            observation.access = 'denied(-1)';
          } else {
            observation.access = `unknown(raw=${integerText(state)})`;
          }
        } catch (error) {
          observation.access = `unknown(code=${errorCode(error as BusinessError)})`;
        }
      }
    } catch (error) {
      const access: string = `unknown(code=${errorCode(error as BusinessError)})`;
      for (const observation of observations) {
        observation.access = access;
      }
    }
  }

  try {
    const own = bundleManager.getBundleInfoForSelfSync(bundleManager.BundleFlag.GET_BUNDLE_INFO_WITH_SIGNATURE_INFO);
    fingerprint = certificateFingerprint(own.signatureInfo.fingerprint);
    signatureQuery = 'ok';
  } catch (error) {
    signatureQuery = `unknown(code=${errorCode(error as BusinessError)})`;
  }

  const text: string = `target=${target} debug=${debug} provision=${provision}; ` +
    `${observations[0].text()} ${observations[1].text()} ${observations[2].text()}; ` +
    `certSha256=${fingerprint}; query(app=${appQuery},decl=${declarationQuery},sig=${signatureQuery}); ` +
    'scope=public-only profile=not-inspected security-mode=not-collected';
  // Closed formatting protects the NAPI header budget even if this function is extended later.
  if (text.length > 600 || /[^\x20-\x7e]/.test(text)) {
    return 'executionPolicy=unknown(format-limit); profile=not-inspected security-mode=not-collected';
  }
  return text;
}
