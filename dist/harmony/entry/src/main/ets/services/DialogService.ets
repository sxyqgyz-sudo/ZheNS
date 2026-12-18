// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
import { UIContext } from '@kit.ArkUI';

export interface DialogButtonSpec {
  value: string;
  accent?: boolean;
  destructive?: boolean;
  action: () => void;
}

export function showInfoDialog(
  uiContext: UIContext,
  title: string,
  message: string,
  confirmLabel: string = '确定',
  onConfirm?: () => void
): void {
  uiContext.showAlertDialog({
    title: title,
    message: message,
    autoCancel: true,
    alignment: DialogAlignment.Center,
    confirm: {
      value: confirmLabel,
      fontColor: $r('app.color.accent_text'),
      action: (): void => {
        if (onConfirm !== undefined) {
          onConfirm();
        }
      }
    }
  });
}

export function showConfirmDialog(
  uiContext: UIContext,
  title: string,
  message: string,
  confirmLabel: string,
  onConfirm: () => void,
  destructive: boolean = false,
  cancelLabel: string = '取消',
  onCancel?: () => void
): void {
  let settled: boolean = false;
  const fireCancel = (): void => {
    if (settled) {
      return;
    }
    settled = true;
    if (onCancel !== undefined) {
      onCancel();
    }
  };
  const fireConfirm = (): void => {
    if (settled) {
      return;
    }
    settled = true;
    onConfirm();
  };
  uiContext.showAlertDialog({
    title: title,
    message: message,
    autoCancel: true,
    alignment: DialogAlignment.Center,
    cancel: fireCancel,
    primaryButton: {
      value: cancelLabel,
      fontColor: $r('app.color.text_secondary'),
      action: fireCancel
    },
    secondaryButton: {
      value: confirmLabel,
      fontColor: destructive ? $r('app.color.destructive') : $r('app.color.accent_text'),
      action: fireConfirm
    }
  });
}

export function showActionDialog(
  uiContext: UIContext,
  title: string,
  message: string,
  buttons: DialogButtonSpec[]
): void {
  const mapped: AlertDialogButtonOptions[] = [];
  for (let i: number = 0; i < buttons.length; i++) {
    const spec: DialogButtonSpec = buttons[i];
    let color: ResourceColor = $r('app.color.text_secondary');
    if (spec.destructive === true) {
      color = $r('app.color.destructive');
    } else if (spec.accent === true) {
      color = $r('app.color.accent_text');
    }
    mapped.push({
      value: spec.value,
      fontColor: color,
      action: spec.action
    });
  }
  uiContext.showAlertDialog({
    title: title,
    message: message,
    autoCancel: true,
    alignment: DialogAlignment.Center,
    buttonDirection: DialogButtonDirection.VERTICAL,
    buttons: mapped
  });
}

export function showToastMessage(uiContext: UIContext, message: string, duration: number = 2200): void {
  if (message.length === 0) {
    return;
  }
  try {
    uiContext.getPromptAction().openToast({
      message: message,
      duration: duration
    });
  } catch (_error) {
    // 忽略 toast 调度失败，避免打断主流程
  }
}
