// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
import { uiMaterial } from '@kit.ArkUI';
import { deviceInfo } from '@kit.BasicServicesKit';

let liquidGlassChecked: boolean = false;
let liquidGlassSupported: boolean = false;

let cachedDockMaterial: uiMaterial.ImmersiveMaterial | undefined;
let cachedButtonMaterial: uiMaterial.ImmersiveMaterial | undefined;

function supportsImmersiveMaterial(): boolean {
  if (!liquidGlassChecked) {
    liquidGlassChecked = true;
    try {
      if (deviceInfo.apiAvailable('26.0.0')) {
        liquidGlassSupported = uiMaterial.isImmersiveMaterialSupported();
      }
    } catch (_error) {
      liquidGlassSupported = false;
    }
  }
  return liquidGlassSupported;
}

export function isLiquidGlassSupported(): boolean {
  return supportsImmersiveMaterial();
}

export function fallbackGlassBlurStyle(): BlurStyle {
  const candidate: BlurStyle | undefined = BlurStyle.COMPONENT_THICK;
  return candidate !== undefined ? candidate : BlurStyle.Thick;
}

export function liquidGlassDockMaterial(): uiMaterial.ImmersiveMaterial | undefined {
  if (deviceInfo.apiAvailable('26.0.0')) {
    if (supportsImmersiveMaterial() && cachedDockMaterial === undefined) {
      try {
        cachedDockMaterial = new uiMaterial.ImmersiveMaterial({
          style: uiMaterial.ImmersiveStyle.REGULAR,
          materialColor: $r('app.color.glass_dock_tint'),
          applyShadow: true,
          interactive: true
        });
      } catch (_error) {
        return undefined;
      }
    }
  }
  return cachedDockMaterial;
}

export function liquidGlassButtonMaterial(): uiMaterial.ImmersiveMaterial | undefined {
  if (deviceInfo.apiAvailable('26.0.0')) {
    if (supportsImmersiveMaterial() && cachedButtonMaterial === undefined) {
      try {
        cachedButtonMaterial = new uiMaterial.ImmersiveMaterial({
          style: uiMaterial.ImmersiveStyle.THIN,
          materialColor: $r('app.color.glass_button_tint'),
          applyShadow: false,
          interactive: true
        });
      } catch (_error) {
        return undefined;
      }
    }
  }
  return cachedButtonMaterial;
}

class LiquidGlassButtonModifier implements AttributeModifier<ButtonAttribute> {
  applyNormalAttribute(instance: ButtonAttribute): void {
    if (deviceInfo.apiAvailable('26.0.0')) {
      const material = liquidGlassButtonMaterial();
      if (material !== undefined) {
        instance.systemMaterial(material);
      }
    }
  }
}

export class LiquidGlassFloatingTabsModifier implements AttributeModifier<TabsAttribute> {
  private barVisible: boolean = true;

  constructor(barVisible: boolean = true) {
    this.barVisible = barVisible;
  }

  applyNormalAttribute(instance: TabsAttribute): void {
    if (!this.barVisible) {
      if (deviceInfo.apiAvailable('26.0.0')) {
        instance.barFloatingStyle(undefined);
      }
      instance.barBackgroundBlurStyle(BlurStyle.NONE);
      instance.barBackgroundColor(Color.Transparent);
      return;
    }
    if (deviceInfo.apiAvailable('26.0.0')) {
      const material = liquidGlassDockMaterial();
      if (material !== undefined) {
        instance.barFloatingStyle({
          barWidth: {
            smallBarWidth: 224,
            mediumBarWidth: 256,
            largeBarWidth: 280
          },
          barBottomMargin: 12,
          maskColor: Color.Transparent,
          maskHeight: 0,
          systemMaterial: material
        });
        instance.barBackgroundColor(Color.Transparent);
        return;
      }
    }
    instance.barBackgroundBlurStyle(fallbackGlassBlurStyle());
    instance.barBackgroundColor($r('app.color.glass_dock_tint'));
  }
}

export const LIQUID_GLASS_BUTTON: LiquidGlassButtonModifier = new LiquidGlassButtonModifier();
export const LIQUID_GLASS_FLOATING_TABS: LiquidGlassFloatingTabsModifier = new LiquidGlassFloatingTabsModifier();
export const LIQUID_GLASS_HIDDEN_TABS: LiquidGlassFloatingTabsModifier = new LiquidGlassFloatingTabsModifier(false);
