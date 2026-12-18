// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
import { bundleManager } from '@kit.AbilityKit';
import { deviceInfo, pasteboard } from '@kit.BasicServicesKit';
import { NavRow } from '../../components/NavRow';
import { SectionCard } from '../../components/SectionCard';
import {
  APP_ICON_STORAGE_KEY,
  appIconPreviewResource,
  DEFAULT_APP_ICON_VARIANT
} from '../../services/AppIconService';
import { showConfirmDialog, showToastMessage } from '../../services/DialogService';

const SUPPORT_EMAIL: string = 'ZheHarmony@163.com';
const SUPPORT_QQ: string = '755542533';
const LEGACY_UNLOCK_TAPS: number = 7;
const LEGACY_TAP_WINDOW_MS: number = 600;

@Component
export struct AboutPage {
  @State private appVersion: string = '';
  @State private deviceModelText: string = '';
  @State private osVersionText: string = '';
  @State private sdkApiText: string = '';
  @State private executionPolicySummary: string = '仅本机读取';
  @State private contactStatus: string = '';
  @StorageProp(APP_ICON_STORAGE_KEY) private appIconVariant: string = DEFAULT_APP_ICON_VARIANT;
  onOpenLicenses: () => void = (): void => {};
  onRequestLegacyUi: () => void = (): void => {};

  private legacyTapCount: number = 0;
  private lastLegacyTapMs: number = 0;

  aboutToAppear(): void {
    this.legacyTapCount = 0;
    this.lastLegacyTapMs = 0;
    try {
      const info = bundleManager.getBundleInfoForSelfSync(bundleManager.BundleFlag.GET_BUNDLE_INFO_DEFAULT);
      this.appVersion = info.versionName;
    } catch (_error) {
      const cached: string | undefined = AppStorage.get<string>('scarletVersion');
      this.appVersion = cached !== undefined ? cached : '';
    }
    this.loadDeviceSummary();
  }

  private handleVersionTap(): void {
    const now: number = Date.now();
    if (this.lastLegacyTapMs > 0 && now - this.lastLegacyTapMs <= LEGACY_TAP_WINDOW_MS) {
      this.legacyTapCount += 1;
    } else {
      this.legacyTapCount = 1;
    }
    this.lastLegacyTapMs = now;

    if (this.legacyTapCount < 5) {
      return;
    }
    if (this.legacyTapCount < LEGACY_UNLOCK_TAPS) {
      const remain: number = LEGACY_UNLOCK_TAPS - this.legacyTapCount;
      showToastMessage(this.getUIContext(), `再连续点击 ${remain} 次进入传统兼容调试器`, 950);
      return;
    }

    this.legacyTapCount = 0;
    this.lastLegacyTapMs = 0;
    showConfirmDialog(
      this.getUIContext(),
      '开发者兼容调试模式',
      '即将进入传统调试启动器（仅供底层回归排查使用，单次会话有效，重启应用自动恢复现代鸿蒙界面）。是否继续？',
      '进入调试启动器',
      (): void => {
        this.onRequestLegacyUi();
      }
    );
  }

  private loadDeviceSummary(): void {
    try {
      const market: string = typeof deviceInfo.marketName === 'string' ? deviceInfo.marketName.trim() : '';
      const model: string = typeof deviceInfo.productModel === 'string' ? deviceInfo.productModel.trim() : '';
      if (market.length > 0 && model.length > 0 && market !== model) {
        this.deviceModelText = `${market} (${model})`;
      } else if (market.length > 0) {
        this.deviceModelText = market;
      } else if (model.length > 0) {
        this.deviceModelText = model;
      } else {
        this.deviceModelText = '未知设备';
      }

      const osFull: string = typeof deviceInfo.osFullName === 'string' ? deviceInfo.osFullName.trim() : '';
      this.osVersionText = osFull.length > 0 ? osFull : '未知系统版本';

      const sdkApi: number = deviceInfo.sdkApiVersion;
      this.sdkApiText = Number.isSafeInteger(sdkApi) && sdkApi > 0 ? `API ${sdkApi}` : '未知';
    } catch (_error) {
      this.deviceModelText = '仅本机读取';
      this.osVersionText = '仅本机读取';
      this.sdkApiText = '仅本机读取';
    }

    const rawPolicy: string = AppStorage.get<string>('scarletExecutionPolicyAtStart') ?? '';
    this.executionPolicySummary = this.summarizeExecutionPolicy(rawPolicy);
  }

  private summarizeExecutionPolicy(raw: string): string {
    if (raw.length === 0) {
      return '仅本机读取';
    }
    const parts: string[] = [];
    if (raw.indexOf('provision=debug') >= 0) {
      parts.push('调试签名');
    } else if (raw.indexOf('provision=release') >= 0) {
      parts.push('正式签名');
    }
    if (raw.indexOf('WC{declared=yes,at=granted(0)}') >= 0) {
      parts.push('代码内存权限已授予');
    } else if (raw.indexOf('WC{declared=yes,at=denied(-1)}') >= 0) {
      parts.push('代码内存权限未授予');
    } else if (raw.indexOf('WC{declared=no') >= 0) {
      parts.push('未声明代码内存权限');
    }
    if (parts.length === 0) {
      return '仅本机读取';
    }
    return parts.join(' · ');
  }

  @Builder
  private infoRow(label: string, value: string) {
    Row({ space: 10 }) {
      Text(label)
        .fontSize(13)
        .fontColor($r('app.color.text_secondary'))
        .width(88)
      Text(value)
        .fontSize(13)
        .fontColor($r('app.color.text_primary'))
        .layoutWeight(1)
        .textAlign(TextAlign.End)
        .maxLines(2)
        .textOverflow({ overflow: TextOverflow.Ellipsis })
    }
    .width('100%')
    .padding({ top: 3, bottom: 3 })
    .alignItems(VerticalAlign.Center)
  }

  private async copyText(value: string): Promise<void> {
    try {
      await pasteboard.getSystemPasteboard().setData(
        pasteboard.createData(pasteboard.MIMETYPE_TEXT_PLAIN, value)
      );
      this.contactStatus = `已复制到剪贴板：${value}`;
    } catch (_error) {
      this.contactStatus = '复制失败，系统剪贴板当前不可用。';
    }
  }

  build() {
    Column({ space: 14 }) {
      SectionCard({ cardPadding: 20 }) {
        Column({ space: 10 }) {
          Image(appIconPreviewResource(this.appIconVariant))
            .width(76)
            .height(76)
            .borderRadius(20)
            .objectFit(ImageFit.Cover)
            .shadow({ radius: 14, color: $r('app.color.artwork_red_glow'), offsetY: 4 })
          Text('ZheNS')
            .fontSize(22)
            .fontWeight(FontWeight.Bold)
            .fontColor($r('app.color.text_primary'))
          Text(this.appVersion.length > 0 ? `版本 ${this.appVersion}` : '版本信息读取中')
            .fontSize(13)
            .fontColor($r('app.color.text_tertiary'))
            .padding({ left: 10, right: 10, top: 4, bottom: 4 })
            .onClick((): void => {
              this.handleVersionTap();
            })
        }
        .width('100%')
        .alignItems(HorizontalAlign.Center)
      }

      SectionCard({ cardPadding: 14 }) {
        Column({ space: 8 }) {
          Text('本机信息')
            .fontSize(14)
            .fontWeight(FontWeight.Bold)
            .fontColor($r('app.color.text_tertiary'))
            .width('100%')

          this.infoRow('设备型号', this.deviceModelText)
          Divider().color($r('app.color.border'))
          this.infoRow('系统版本', this.osVersionText)
          Divider().color($r('app.color.border'))
          this.infoRow('SDK 版本', this.sdkApiText)
          Divider().color($r('app.color.border'))
          this.infoRow('执行策略', this.executionPolicySummary)
        }
        .width('100%')
      }

      SectionCard({ cardPadding: 14 }) {
        Column({ space: 10 }) {
          Text('反馈与交流')
            .fontSize(14)
            .fontWeight(FontWeight.Bold)
            .fontColor($r('app.color.text_tertiary'))
            .width('100%')

          Row({ space: 8 }) {
            Column({ space: 2 }) {
              Text('邮箱')
                .fontSize(12)
                .fontColor($r('app.color.text_tertiary'))
              Text(SUPPORT_EMAIL)
                .fontSize(14)
                .fontColor($r('app.color.text_primary'))
            }
            .layoutWeight(1)
            .alignItems(HorizontalAlign.Start)

            Button('复制')
              .height(38)
              .padding({ left: 14, right: 14 })
              .fontSize(13)
              .backgroundColor($r('app.color.surface_subtle'))
              .fontColor($r('app.color.text_secondary'))
              .borderRadius(10)
              .onClick((): void => {
                void this.copyText(SUPPORT_EMAIL);
              })
          }
          .width('100%')

          Divider().color($r('app.color.border'))

          Row({ space: 8 }) {
            Column({ space: 2 }) {
              Text('QQ 群')
                .fontSize(12)
                .fontColor($r('app.color.text_tertiary'))
              Text(SUPPORT_QQ)
                .fontSize(14)
                .fontColor($r('app.color.text_primary'))
            }
            .layoutWeight(1)
            .alignItems(HorizontalAlign.Start)

            Button('复制')
              .height(38)
              .padding({ left: 14, right: 14 })
              .fontSize(13)
              .backgroundColor($r('app.color.surface_subtle'))
              .fontColor($r('app.color.text_secondary'))
              .borderRadius(10)
              .onClick((): void => {
                void this.copyText(SUPPORT_QQ);
              })
          }
          .width('100%')

          if (this.contactStatus.length > 0) {
            Text(this.contactStatus)
              .fontSize(12)
              .fontColor($r('app.color.accent_text'))
              .width('100%')
          }
        }
        .width('100%')
      }

      SectionCard() {
        NavRow({
          icon: $r('app.media.ic_about'),
          title: '开发者与开源许可',
          onRowClick: (): void => {
            this.onOpenLicenses();
          }
        })
      }
    }
    .width('100%')
  }
}
