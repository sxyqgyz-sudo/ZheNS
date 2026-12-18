// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
import { common } from '@kit.AbilityKit';
import { window } from '@kit.ArkUI';

function delayMs(ms: number): Promise<void> {
  return new Promise<void>((resolve: () => void): void => {
    setTimeout(resolve, ms);
  });
}

async function waitForLandscapeStable(target: window.Window): Promise<void> {
  let prevWidth: number = -1;
  let prevHeight: number = -1;
  let stableSamples: number = 0;
  for (let attempt: number = 0; attempt < 15; attempt++) {
    await delayMs(60);
    try {
      const rect = target.getWindowProperties().windowRect;
      if (rect.width > 0 && rect.height > 0 && rect.width >= rect.height &&
        rect.width === prevWidth && rect.height === prevHeight) {
        stableSamples++;
        if (stableSamples >= 2) {
          return;
        }
      } else {
        stableSamples = 0;
      }
      prevWidth = rect.width;
      prevHeight = rect.height;
    } catch (_error) {
      return;
    }
  }
}

export async function enterImmersiveLandscape(context: common.UIAbilityContext): Promise<void> {
  const target: window.Window = await window.getLastWindow(context);
  await target.setPreferredOrientation(window.Orientation.AUTO_ROTATION_LANDSCAPE);
  await target.setWindowLayoutFullScreen(true);
  await target.setWindowSystemBarEnable([]);
  try {
    await target.setSpecificSystemBarEnabled('navigationIndicator', false);
  } catch (_indicatorError) {
    // 部分设备不支持单独控制底部导航条时仍保持全屏与隐藏状态栏
  }
  try {
    await target.setWindowKeepScreenOn(true);
  } catch (_keepOnError) {
    // 忽略常亮设置失败
  }
  await waitForLandscapeStable(target);
}
