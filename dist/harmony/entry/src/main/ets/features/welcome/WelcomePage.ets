// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
import { common } from '@kit.AbilityKit';
import { queryStorageStatus, StorageStatusResult } from '../../native/NativeBridge';
import {
  APP_ICON_STORAGE_KEY,
  appIconPreviewResource,
  DEFAULT_APP_ICON_VARIANT
} from '../../services/AppIconService';
import { showToastMessage } from '../../services/DialogService';
import { FileActionOutcome, pickAndImportProdKeys } from '../../services/FilePickerService';
import { OfflinePrivacyPolicyContent } from '../info/PrivacyPage';

@Component
export struct WelcomePage {
  @Prop @Watch('onPrivacyConsentChanged') privacyAccepted: boolean = false;
  onAcceptPrivacy: () => void = (): void => {};
  onDeclinePrivacy: () => void = (): void => {};
  onStart: () => void = (): void => {};
  onOpenPrivacy: () => void = (): void => {};

  @State private keysInstalled: boolean = true;
  @State private importBusy: boolean = false;
  @State private viewingFullPolicy: boolean = false;
  @StorageProp(APP_ICON_STORAGE_KEY) private appIconVariant: string = DEFAULT_APP_ICON_VARIANT;
  private alive: boolean = false;

  aboutToAppear(): void {
    this.alive = true;
    if (this.privacyAccepted) {
      this.refreshStorageIfConsented();
    }
  }

  aboutToDisappear(): void {
    this.alive = false;
  }

  private onPrivacyConsentChanged(): void {
    if (this.privacyAccepted) {
      this.viewingFullPolicy = false;
      this.refreshStorageIfConsented();
    }
  }

  private refreshStorageIfConsented(): void {
    if (!this.privacyAccepted) {
      return;
    }
    const status: StorageStatusResult = queryStorageStatus();
    if (status.ok) {
      this.keysInstalled = status.keysInstalled;
    }
  }

  private async handleQuickImportKeys(): Promise<void> {
    if (this.importBusy || !this.privacyAccepted) {
      return;
    }
    this.importBusy = true;
    try {
      const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
      const outcome: FileActionOutcome = await pickAndImportProdKeys(context);
      if (!this.alive) {
        return;
      }
      if (!outcome.cancelled) {
        showToastMessage(this.getUIContext(), outcome.message);
        if (outcome.ok) {
          this.keysInstalled = true;
        }
      }
    } finally {
      if (this.alive) {
        this.importBusy = false;
      }
    }
  }

  @Builder
  private FullPolicyModal() {
    Column({ space: 14 }) {
      Row({ space: 10 }) {
        Button('‹ 返回')
          .height(36)
          .padding({ left: 14, right: 14 })
          .fontSize(14)
          .fontWeight(FontWeight.Medium)
          .fontColor($r('app.color.text_primary'))
          .backgroundColor($r('app.color.surface'))
          .border({ width: '1px', color: $r('app.color.border') })
          .borderRadius(999)
          .onClick((): void => {
            this.viewingFullPolicy = false;
          })
        Text('隐私声明全文')
          .fontSize(18)
          .fontWeight(FontWeight.Bold)
          .fontColor($r('app.color.text_primary'))
          .layoutWeight(1)
      }
      .width('100%')
      .constraintSize({ maxWidth: 640 })

      Scroll() {
        Column() {
          OfflinePrivacyPolicyContent()
        }
        .width('100%')
        .constraintSize({ maxWidth: 640 })
        .padding({ bottom: 24 })
      }
      .width('100%')
      .layoutWeight(1)
      .scrollBar(BarState.Auto)
      .edgeEffect(EdgeEffect.Spring)
    }
    .width('100%')
    .height('100%')
    .padding({ left: 20, right: 20, top: 24, bottom: 16 })
    .alignItems(HorizontalAlign.Center)
  }

  @Builder
  private PrivacyConsentGateView() {
    Scroll() {
      Column({ space: 16 }) {
        Image(appIconPreviewResource(this.appIconVariant))
          .width(84)
          .height(84)
          .borderRadius(22)
          .objectFit(ImageFit.Cover)
          .shadow({ radius: 18, color: $r('app.color.artwork_red_glow'), offsetY: 6 })

        Text('欢迎使用 ZheNS')
          .fontSize(24)
          .fontWeight(FontWeight.Bold)
          .fontColor($r('app.color.text_primary'))
          .textAlign(TextAlign.Center)

        Column({ space: 10 }) {
          Text('隐私与本地数据处理提示')
            .fontSize(16)
            .fontWeight(FontWeight.Bold)
            .fontColor($r('app.color.text_primary'))
            .width('100%')

          Text('在开始初始化本地运行环境前，请阅读并确认以下说明：\n• 纯离线运行：本应用无账号系统、不申请网络权限、不含任何第三方统计或广告 SDK，不会向云端上传任何数据。\n• 私有沙箱存储：你通过系统文件选择器导入的游戏、密钥、固件与存档仅保存在本机应用私有沙箱中。\n• 体感传感器说明：仅在游戏运行且开启体感功能时按需使用本机加速度计与陀螺仪输入，可随时在设置中关闭。')
            .fontSize(13)
            .lineHeight(21)
            .fontColor($r('app.color.text_secondary'))
            .width('100%')

          Button('查看完整《ZheNS 隐私声明与本地数据处理说明》')
            .width('100%')
            .height(38)
            .fontSize(13)
            .fontWeight(FontWeight.Medium)
            .fontColor($r('app.color.accent_text'))
            .backgroundColor($r('app.color.accent_surface'))
            .borderRadius(12)
            .onClick((): void => {
              this.viewingFullPolicy = true;
            })
        }
        .width('100%')
        .constraintSize({ maxWidth: 440 })
        .padding(16)
        .backgroundColor($r('app.color.surface'))
        .border({ width: '1px', color: $r('app.color.border') })
        .borderRadius(18)

        Column({ space: 10 }) {
          Button('同意并继续')
            .width('100%')
            .height(46)
            .fontSize(16)
            .fontWeight(FontWeight.Medium)
            .fontColor($r('app.color.on_accent'))
            .backgroundColor($r('app.color.accent'))
            .borderRadius(999)
            .linearGradient({ angle: 180, colors: [[$r('app.color.accent'), 0.0], [$r('app.color.accent_text'), 1.0]] })
            .border({ width: 1, color: $r('app.color.hairline_highlight') })
            .shadow({ radius: 12, color: $r('app.color.artwork_red_glow'), offsetY: 4 })
            .onClick((): void => {
              this.onAcceptPrivacy();
            })

          Button('不同意并退出')
            .width('100%')
            .height(44)
            .fontSize(15)
            .fontWeight(FontWeight.Medium)
            .fontColor($r('app.color.text_secondary'))
            .backgroundColor($r('app.color.surface'))
            .border({ width: '1px', color: $r('app.color.border') })
            .borderRadius(999)
            .onClick((): void => {
              this.onDeclinePrivacy();
            })
        }
        .width('100%')
        .constraintSize({ maxWidth: 360 })
      }
      .width('100%')
      .constraintSize({ minHeight: '100%' })
      .padding(24)
      .justifyContent(FlexAlign.Center)
      .alignItems(HorizontalAlign.Center)
    }
    .width('100%')
    .height('100%')
    .scrollBar(BarState.Auto)
  }

  @Builder
  private PostConsentSetupView() {
    Column({ space: 18 }) {
      Image(appIconPreviewResource(this.appIconVariant))
        .width(96)
        .height(96)
        .borderRadius(24)
        .objectFit(ImageFit.Cover)
        .shadow({ radius: 18, color: $r('app.color.artwork_red_glow'), offsetY: 6 })

      Text('欢迎使用 ZheNS')
        .fontSize(26)
        .fontWeight(FontWeight.Bold)
        .fontColor($r('app.color.text_primary'))
        .textAlign(TextAlign.Center)

      Text('本地沙箱运行环境已就绪。所有游戏文件、密钥、系统固件、存档与诊断日志均仅保存在本机。')
        .fontSize(14)
        .lineHeight(22)
        .fontColor($r('app.color.text_secondary'))
        .textAlign(TextAlign.Center)
        .constraintSize({ maxWidth: 420 })

      Column({ space: 12 }) {
        Button('开始使用')
          .width('100%')
          .height(46)
          .fontSize(16)
          .fontWeight(FontWeight.Medium)
          .fontColor($r('app.color.on_accent'))
          .backgroundColor($r('app.color.accent'))
          .borderRadius(999)
          .linearGradient({ angle: 180, colors: [[$r('app.color.accent'), 0.0], [$r('app.color.accent_text'), 1.0]] })
          .border({ width: 1, color: $r('app.color.hairline_highlight') })
          .shadow({ radius: 12, color: $r('app.color.artwork_red_glow'), offsetY: 4 })
          .onClick((): void => {
            this.onStart();
          })

        if (!this.keysInstalled) {
          Button(this.importBusy ? '正在导入 prod.keys…' : '先导入 prod.keys（可选）')
            .width('100%')
            .height(44)
            .fontSize(15)
            .fontWeight(FontWeight.Medium)
            .fontColor($r('app.color.accent_text'))
            .backgroundColor($r('app.color.accent_surface'))
            .borderRadius(999)
            .enabled(!this.importBusy)
            .onClick((): void => {
              void this.handleQuickImportKeys();
            })
        }

        Button('隐私说明与诊断日志')
          .width('100%')
          .height(44)
          .fontSize(15)
          .fontWeight(FontWeight.Medium)
          .fontColor($r('app.color.text_secondary'))
          .backgroundColor($r('app.color.surface'))
          .border({ width: '1px', color: $r('app.color.border') })
          .borderRadius(999)
          .shadow({ radius: 12, color: $r('app.color.elevation_1_shadow'), offsetY: 4 })
          .onClick((): void => {
            this.onOpenPrivacy();
          })
      }
      .width('100%')
      .constraintSize({ maxWidth: 360 })
      .margin({ top: 6 })
    }
    .width('100%')
    .height('100%')
    .padding(24)
    .justifyContent(FlexAlign.Center)
    .alignItems(HorizontalAlign.Center)
  }

  build() {
    Stack({ alignContent: Alignment.Center }) {
      Column()
        .width(360)
        .height(360)
        .borderRadius(999)
        .radialGradient({
          center: ['50%', '50%'],
          radius: 180,
          colors: [
            [$r('app.color.page_glow_red'), 0.0],
            [$r('app.color.page_glow_red_end'), 1.0]
          ]
        })
        .position({ x: -120, y: -140 })
        .hitTestBehavior(HitTestMode.None)

      Column()
        .width(340)
        .height(340)
        .borderRadius(999)
        .radialGradient({
          center: ['50%', '50%'],
          radius: 170,
          colors: [
            [$r('app.color.page_glow_white'), 0.0],
            [$r('app.color.page_glow_white_end'), 1.0]
          ]
        })
        .position({ x: '58%', y: '68%' })
        .hitTestBehavior(HitTestMode.None)

      if (!this.privacyAccepted) {
        if (this.viewingFullPolicy) {
          this.FullPolicyModal()
        } else {
          this.PrivacyConsentGateView()
        }
      } else {
        this.PostConsentSetupView()
      }
    }
    .width('100%')
    .height('100%')
    .backgroundColor($r('app.color.page_background'))
    .clip(true)
  }
}
