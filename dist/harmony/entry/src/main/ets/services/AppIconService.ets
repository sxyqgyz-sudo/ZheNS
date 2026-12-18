// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
import { bundleManager, common } from '@kit.AbilityKit';
import { preferences } from '@kit.ArkData';
import { BusinessError, deviceInfo } from '@kit.BasicServicesKit';

export type AppIconVariant = 'light' | 'dark' | 'scarlet';

export const DEFAULT_APP_ICON_VARIANT: AppIconVariant = 'light';
export const APP_ICON_STORAGE_KEY: string = 'zhens.appIconVariant';

const ICON_PREFS_FILE: string = 'zhens_app_icon';
const ICON_PREFS_KEY: string = 'variant_v1';
const ALTERNATE_ICON_NAME_DARK: string = 'icon_dark';
const ALTERNATE_ICON_NAME_SCARLET: string = 'icon_scarlet';
const ERR_NO_ALTERNATE_ICON_ENABLED: number = 17700309;
const MIN_ALTERNATE_ICON_API_VERSION: number = 26;

export interface AppIconOption {
  readonly variant: AppIconVariant;
  readonly label: string;
}

export const APP_ICON_OPTIONS: Array<AppIconOption> = [
  { variant: 'light', label: '浅色陶瓷' },
  { variant: 'dark', label: '暗夜霓虹' },
  { variant: 'scarlet', label: '明快绯红' }
];

export interface AppIconSwitchResult {
  readonly variant: AppIconVariant;
  readonly desktopApplied: boolean;
  readonly unsupportedSystem: boolean;
  readonly errorMessage: string;
}

export function normalizeAppIconVariant(raw: string): AppIconVariant {
  if (raw === 'light' || raw === 'dark' || raw === 'scarlet') {
    return raw;
  }
  return DEFAULT_APP_ICON_VARIANT;
}

export function appIconLabel(variant: string): string {
  const normalized: AppIconVariant = normalizeAppIconVariant(variant);
  if (normalized === 'dark') {
    return '暗夜霓虹';
  }
  if (normalized === 'scarlet') {
    return '明快绯红';
  }
  return '浅色陶瓷';
}

export function appIconPreviewResource(variant: string): Resource {
  const normalized: AppIconVariant = normalizeAppIconVariant(variant);
  if (normalized === 'dark') {
    return $r('app.media.app_icon_preview_dark');
  }
  if (normalized === 'scarlet') {
    return $r('app.media.app_icon_preview_scarlet');
  }
  return $r('app.media.app_icon_preview_light');
}

function supportsAlternateIconApi(): boolean {
  try {
    return canIUse('SystemCapability.BundleManager.BundleFramework.Core') &&
      deviceInfo.sdkApiVersion >= MIN_ALTERNATE_ICON_API_VERSION;
  } catch (_error) {
    return false;
  }
}

function alternateIconNameFor(variant: AppIconVariant): string {
  if (variant === 'dark') {
    return ALTERNATE_ICON_NAME_DARK;
  }
  if (variant === 'scarlet') {
    return ALTERNATE_ICON_NAME_SCARLET;
  }
  return '';
}

function variantFromAlternateIcons(icons: Array<bundleManager.AlternateIconInfo>): AppIconVariant {
  for (let i: number = 0; i < icons.length; i++) {
    const item: bundleManager.AlternateIconInfo = icons[i];
    if (!item.enabled) {
      continue;
    }
    if (item.iconName === ALTERNATE_ICON_NAME_DARK) {
      return 'dark';
    }
    if (item.iconName === ALTERNATE_ICON_NAME_SCARLET) {
      return 'scarlet';
    }
  }
  return DEFAULT_APP_ICON_VARIANT;
}

function extractErrorCode(error: Object): number {
  const businessError: BusinessError = error as BusinessError;
  return typeof businessError.code === 'number' ? businessError.code : -1;
}

async function readSavedIconVariant(context: common.UIAbilityContext): Promise<AppIconVariant> {
  const prefs: preferences.Preferences = await preferences.getPreferences(context, { name: ICON_PREFS_FILE });
  const raw: preferences.ValueType = await prefs.get(ICON_PREFS_KEY, DEFAULT_APP_ICON_VARIANT);
  return typeof raw === 'string' ? normalizeAppIconVariant(raw) : DEFAULT_APP_ICON_VARIANT;
}

async function writeSavedIconVariant(context: common.UIAbilityContext, variant: AppIconVariant): Promise<void> {
  const prefs: preferences.Preferences = await preferences.getPreferences(context, { name: ICON_PREFS_FILE });
  await prefs.put(ICON_PREFS_KEY, variant);
  await prefs.flush();
}

export async function loadAppIconVariant(context: common.UIAbilityContext): Promise<AppIconVariant> {
  let resolved: AppIconVariant = DEFAULT_APP_ICON_VARIANT;
  if (supportsAlternateIconApi()) {
    try {
      const icons: Array<bundleManager.AlternateIconInfo> = await bundleManager.getAlternateIcons();
      resolved = variantFromAlternateIcons(icons);
      AppStorage.setOrCreate<string>(APP_ICON_STORAGE_KEY, resolved);
      try {
        await writeSavedIconVariant(context, resolved);
      } catch (_saveError) {
      }
      return resolved;
    } catch (_error) {
      // Fall back to locally saved preference if system query is unavailable.
    }
  }
  try {
    resolved = await readSavedIconVariant(context);
  } catch (_error) {
    resolved = DEFAULT_APP_ICON_VARIANT;
  }
  AppStorage.setOrCreate<string>(APP_ICON_STORAGE_KEY, resolved);
  return resolved;
}

export async function applyAppIconVariant(
  context: common.UIAbilityContext,
  variant: AppIconVariant
): Promise<AppIconSwitchResult> {
  const target: AppIconVariant = normalizeAppIconVariant(variant);
  if (!supportsAlternateIconApi()) {
    await writeSavedIconVariant(context, target);
    AppStorage.setOrCreate<string>(APP_ICON_STORAGE_KEY, target);
    return {
      variant: target,
      desktopApplied: false,
      unsupportedSystem: true,
      errorMessage: ''
    };
  }

  const alternateName: string = alternateIconNameFor(target);
  try {
    if (alternateName.length === 0) {
      let hasEnabledAlternate: boolean = true;
      try {
        const icons: Array<bundleManager.AlternateIconInfo> = await bundleManager.getAlternateIcons();
        hasEnabledAlternate = icons.some((item: bundleManager.AlternateIconInfo): boolean => item.enabled);
      } catch (_queryError) {
        hasEnabledAlternate = true;
      }
      if (hasEnabledAlternate) {
        try {
          await bundleManager.setAlternateIcon('');
        } catch (clearError) {
          if (extractErrorCode(clearError as Object) !== ERR_NO_ALTERNATE_ICON_ENABLED) {
            throw clearError instanceof Error ? clearError : new Error(String(clearError));
          }
        }
      }
    } else {
      await bundleManager.setAlternateIcon(alternateName);
    }
    await writeSavedIconVariant(context, target);
    AppStorage.setOrCreate<string>(APP_ICON_STORAGE_KEY, target);
    return {
      variant: target,
      desktopApplied: true,
      unsupportedSystem: false,
      errorMessage: ''
    };
  } catch (error) {
    const code: number = extractErrorCode(error as Object);
    const detail: string = error instanceof Error ? error.message : String(error);
    return {
      variant: target,
      desktopApplied: false,
      unsupportedSystem: false,
      errorMessage: code > 0 ? `${code}: ${detail}` : detail
    };
  }
}
