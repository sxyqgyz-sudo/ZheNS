// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
import { common } from '@kit.AbilityKit';
import { SectionCard } from '../../components/SectionCard';
import { StatusBanner } from '../../components/StatusBanner';
import { FRONTEND_EVENTS, ImportProgressEvent } from '../../native/FrontendEvents';
import { formatByteSize, queryStorageStatus, StorageStatusResult } from '../../native/NativeBridge';
import { showToastMessage } from '../../services/DialogService';
import {
  FileActionOutcome,
  pickAndImportFirmware,
  pickAndImportProdKeys,
  pickAndImportTitleKeys
} from '../../services/FilePickerService';

@Component
export struct KeysPage {
  onKeysUpdated: () => void = (): void => {};

  @State private keysInstalled: boolean = false;
  @State private keysPath: string = '';
  @State private titleKeysInstalled: boolean = false;
  @State private titleKeysPath: string = '';
  @State private firmwareInstalled: boolean = false;
  @State private firmwareNcaCount: number = 0;
  @State private firmwareDir: string = '';
  @State private loadError: string = '';
  @State private busyKind: '' | 'prod_keys' | 'title_keys' | 'firmware' = '';
  @State private fwProgressPercent: number = -1;
  @State private fwProgressText: string = '';
  private alive: boolean = false;
  private unsubscribeEvents: (() => void) | undefined = undefined;

  aboutToAppear(): void {
    this.alive = true;
    this.unsubscribeEvents = FRONTEND_EVENTS.subscribe({
      onImportProgress: (evt: ImportProgressEvent): void => {
        if (!this.alive || evt.kind !== 'firmware') {
          return;
        }
        if (evt.done) {
          this.fwProgressPercent = -1;
          this.fwProgressText = '';
          return;
        }
        this.fwProgressPercent = evt.percent >= 0 ? Math.min(100, Math.max(0, evt.percent)) : 0;
        if (evt.totalBytes > 0) {
          this.fwProgressText = `${evt.stage}：${this.fwProgressPercent}%（${formatByteSize(evt.copiedBytes)} / ${formatByteSize(evt.totalBytes)}）`;
        } else {
          this.fwProgressText = evt.stage;
        }
      }
    });
    this.refreshStatus();
  }

  aboutToDisappear(): void {
    this.alive = false;
    if (this.unsubscribeEvents !== undefined) {
      this.unsubscribeEvents();
      this.unsubscribeEvents = undefined;
    }
  }

  private refreshStatus(): void {
    const status: StorageStatusResult = queryStorageStatus();
    if (status.ok) {
      this.keysInstalled = status.keysInstalled;
      this.keysPath = status.keysPath;
      this.titleKeysInstalled = status.titleKeysInstalled;
      this.titleKeysPath = status.titleKeysPath;
      this.firmwareInstalled = status.firmwareInstalled;
      this.firmwareNcaCount = status.firmwareNcaCount;
      this.firmwareDir = status.firmwareDir;
      this.loadError = '';
    } else {
      this.loadError = status.message.length > 0 ? status.message : '读取密钥与固件状态失败。';
    }
  }

  private async handleImportProdKeys(): Promise<void> {
    if (this.busyKind.length > 0) {
      return;
    }
    this.busyKind = 'prod_keys';
    try {
      const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
      const outcome: FileActionOutcome = await pickAndImportProdKeys(context);
      if (!this.alive) {
        return;
      }
      if (!outcome.cancelled) {
        showToastMessage(this.getUIContext(), outcome.message);
        if (outcome.ok) {
          this.refreshStatus();
          this.onKeysUpdated();
        }
      }
    } finally {
      if (this.alive) {
        this.busyKind = '';
      }
    }
  }

  private async handleImportTitleKeys(): Promise<void> {
    if (this.busyKind.length > 0) {
      return;
    }
    this.busyKind = 'title_keys';
    try {
      const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
      const outcome: FileActionOutcome = await pickAndImportTitleKeys(context);
      if (!this.alive) {
        return;
      }
      if (!outcome.cancelled) {
        showToastMessage(this.getUIContext(), outcome.message);
        if (outcome.ok) {
          this.refreshStatus();
          this.onKeysUpdated();
        }
      }
    } finally {
      if (this.alive) {
        this.busyKind = '';
      }
    }
  }

  private async handleImportFirmware(): Promise<void> {
    if (this.busyKind.length > 0) {
      return;
    }
    this.busyKind = 'firmware';
    this.fwProgressPercent = 0;
    this.fwProgressText = '等待选择固件压缩包…';
    try {
      const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
      const outcome: FileActionOutcome = await pickAndImportFirmware(context);
      if (!this.alive) {
        return;
      }
      if (!outcome.cancelled) {
        showToastMessage(this.getUIContext(), outcome.message);
        if (outcome.ok) {
          this.refreshStatus();
          this.onKeysUpdated();
        }
      }
    } finally {
      if (this.alive) {
        this.busyKind = '';
        this.fwProgressPercent = -1;
        this.fwProgressText = '';
      }
    }
  }

  @Builder
  private PathBox(pathText: string) {
    Column({ space: 4 }) {
      Text('本机保存位置')
        .fontSize(12)
        .fontColor($r('app.color.text_tertiary'))
      Text(pathText)
        .fontSize(12)
        .fontColor($r('app.color.text_secondary'))
        .wordBreak(WordBreak.BREAK_ALL)
    }
    .width('100%')
    .padding(12)
    .backgroundColor($r('app.color.surface_subtle'))
    .borderRadius(12)
    .alignItems(HorizontalAlign.Start)
  }

  build() {
    Column({ space: 14 }) {
      if (this.loadError.length > 0) {
        StatusBanner({ tone: 'error', title: '状态读取失败', message: this.loadError })
      } else if (!this.keysInstalled) {
        StatusBanner({
          tone: 'warning',
          title: '尚未安装 prod.keys',
          message: '请导入从自有主机提取的 prod.keys，以便解包、编译或免编译运行加密 Switch 游戏。'
        })
      }

      // 1. prod.keys 主机系统密钥
      SectionCard({ cardPadding: 16 }) {
        Column({ space: 12 }) {
          Row({ space: 10 }) {
            Column({ space: 2 }) {
              Text('主机系统密钥（prod.keys）')
                .fontSize(16)
                .fontWeight(FontWeight.Bold)
                .fontColor($r('app.color.text_primary'))
              Text('必选 · 包含 master_key_xx 与 header_key 等主机通用密钥')
                .fontSize(12)
                .fontColor($r('app.color.text_tertiary'))
            }
            .layoutWeight(1)
            .alignItems(HorizontalAlign.Start)

            Text(this.keysInstalled ? '已安装' : '未安装')
              .fontSize(12)
              .fontWeight(FontWeight.Bold)
              .fontColor(this.keysInstalled ? $r('app.color.accent_text') : $r('app.color.destructive'))
              .padding({ left: 10, right: 10, top: 4, bottom: 4 })
              .backgroundColor(this.keysInstalled ? $r('app.color.accent_surface') : $r('app.color.surface_subtle'))
              .borderRadius(999)
          }
          .width('100%')
          .alignItems(VerticalAlign.Center)

          if (this.keysInstalled && this.keysPath.length > 0) {
            this.PathBox(this.keysPath)
          }

          Button(this.busyKind === 'prod_keys'
            ? '正在校验并导入 prod.keys…'
            : (this.keysInstalled ? '更换 prod.keys' : '导入 prod.keys'))
            .width('100%')
            .height(44)
            .fontSize(15)
            .fontWeight(FontWeight.Medium)
            .fontColor($r('app.color.on_accent'))
            .backgroundColor($r('app.color.accent'))
            .borderRadius(999)
            .shadow({ radius: 10, color: $r('app.color.artwork_red_glow'), offsetY: 3 })
            .enabled(this.busyKind.length === 0)
            .onClick((): void => {
              void this.handleImportProdKeys();
            })

          Text('内置防误覆写保护：若误选 title.keys 将自动拦截并拒绝覆盖现有 prod.keys。')
            .fontSize(12)
            .lineHeight(18)
            .fontColor($r('app.color.text_tertiary'))
            .width('100%')
        }
        .width('100%')
      }

      // 2. title.keys 游戏产权密钥
      SectionCard({ cardPadding: 16 }) {
        Column({ space: 12 }) {
          Row({ space: 10 }) {
            Column({ space: 2 }) {
              Text('游戏产权密钥（title.keys）')
                .fontSize(16)
                .fontWeight(FontWeight.Bold)
                .fontColor($r('app.color.text_primary'))
              Text('可选 · 32 位十六进制 Rights ID 映射表，供无内置票据的数字版 NSP 使用')
                .fontSize(12)
                .fontColor($r('app.color.text_tertiary'))
            }
            .layoutWeight(1)
            .alignItems(HorizontalAlign.Start)

            Text(this.titleKeysInstalled ? '已安装' : '可选')
              .fontSize(12)
              .fontWeight(FontWeight.Bold)
              .fontColor(this.titleKeysInstalled ? $r('app.color.accent_text') : $r('app.color.text_tertiary'))
              .padding({ left: 10, right: 10, top: 4, bottom: 4 })
              .backgroundColor(this.titleKeysInstalled ? $r('app.color.accent_surface') : $r('app.color.surface_subtle'))
              .borderRadius(999)
          }
          .width('100%')
          .alignItems(VerticalAlign.Center)

          if (this.titleKeysInstalled && this.titleKeysPath.length > 0) {
            this.PathBox(this.titleKeysPath)
          }

          Button(this.busyKind === 'title_keys'
            ? '正在校验并导入 title.keys…'
            : (this.titleKeysInstalled ? '更换 title.keys' : '导入 title.keys'))
            .width('100%')
            .height(44)
            .fontSize(15)
            .fontWeight(FontWeight.Medium)
            .fontColor($r('app.color.accent_text'))
            .backgroundColor($r('app.color.accent_surface'))
            .borderRadius(999)
            .enabled(this.busyKind.length === 0)
            .onClick((): void => {
              void this.handleImportTitleKeys();
            })
        }
        .width('100%')
      }

      // 3. 系统固件 (.zip)
      SectionCard({ cardPadding: 16 }) {
        Column({ space: 12 }) {
          Row({ space: 10 }) {
            Column({ space: 2 }) {
              Text('系统固件（.zip）')
                .fontSize(16)
                .fontWeight(FontWeight.Bold)
                .fontColor($r('app.color.text_primary'))
              Text('可选 · 流式安全提取 .nca 系统归档至 system/archives/（字库、Mii 等系统资源）')
                .fontSize(12)
                .fontColor($r('app.color.text_tertiary'))
            }
            .layoutWeight(1)
            .alignItems(HorizontalAlign.Start)

            Text(this.firmwareInstalled ? `已就绪（${this.firmwareNcaCount} NCA）` : '未导入')
              .fontSize(12)
              .fontWeight(FontWeight.Bold)
              .fontColor(this.firmwareInstalled ? $r('app.color.accent_text') : $r('app.color.text_tertiary'))
              .padding({ left: 10, right: 10, top: 4, bottom: 4 })
              .backgroundColor(this.firmwareInstalled ? $r('app.color.accent_surface') : $r('app.color.surface_subtle'))
              .borderRadius(999)
          }
          .width('100%')
          .alignItems(VerticalAlign.Center)

          if (this.firmwareInstalled && this.firmwareDir.length > 0) {
            this.PathBox(this.firmwareDir)
          }

          if (this.busyKind === 'firmware' && this.fwProgressPercent >= 0) {
            Column({ space: 6 }) {
              Text(this.fwProgressText.length > 0 ? this.fwProgressText : '正在流式解压系统固件…')
                .fontSize(12)
                .fontColor($r('app.color.accent_text'))
                .width('100%')
              Progress({
                value: this.fwProgressPercent,
                total: 100,
                type: ProgressType.Linear
              })
                .width('100%')
                .height(6)
                .color($r('app.color.accent'))
                .backgroundColor($r('app.color.surface_subtle'))
            }
            .width('100%')
          }

          Button(this.busyKind === 'firmware'
            ? '正在导入系统固件…'
            : (this.firmwareInstalled ? '更新系统固件（.zip）' : '导入系统固件（.zip）'))
            .width('100%')
            .height(44)
            .fontSize(15)
            .fontWeight(FontWeight.Medium)
            .fontColor($r('app.color.text_primary'))
            .backgroundColor($r('app.color.surface_subtle'))
            .border({ width: '1px', color: $r('app.color.border') })
            .borderRadius(999)
            .enabled(this.busyKind.length === 0)
            .onClick((): void => {
              void this.handleImportFirmware();
            })

          Text('所有密钥与固件归档均仅保存在当前应用的本机私有沙箱中，不会联网或上传。')
            .fontSize(12)
            .lineHeight(18)
            .fontColor($r('app.color.text_tertiary'))
            .width('100%')
        }
        .width('100%')
      }
    }
    .width('100%')
  }
}
