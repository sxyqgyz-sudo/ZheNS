// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
import { common } from '@kit.AbilityKit';
import { fileIo } from '@kit.CoreFileKit';
import { photoAccessHelper } from '@kit.MediaLibraryKit';
import { SectionCard } from '../../components/SectionCard';
import { StatusBanner } from '../../components/StatusBanner';

@Component
export struct SupportPage {
  @State private saveStatus: string = '';
  @State private saveError: boolean = false;
  private alive: boolean = false;

  aboutToAppear(): void {
    this.alive = true;
  }

  aboutToDisappear(): void {
    this.alive = false;
  }

  private async saveQrToGallery(target: 'wechat' | 'alipay'): Promise<void> {
    const mediaName: string = target === 'wechat' ? 'support_wechat_qr' : 'support_alipay_qr';
    const label: string = target === 'wechat' ? '微信赞赏码' : '支付宝赞赏码';
    try {
      const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
      const bytes: Uint8Array = await context.resourceManager.getMediaByName(mediaName);
      const helper: photoAccessHelper.PhotoAccessHelper = photoAccessHelper.getPhotoAccessHelper(context);
      const uri: string = await helper.createAsset(photoAccessHelper.PhotoType.IMAGE, 'png');
      const file: fileIo.File = fileIo.openSync(uri, fileIo.OpenMode.READ_WRITE | fileIo.OpenMode.CREATE);
      try {
        const buffer: ArrayBuffer = bytes.buffer.slice(bytes.byteOffset, bytes.byteOffset + bytes.byteLength) as ArrayBuffer;
        fileIo.writeSync(file.fd, buffer);
      } finally {
        fileIo.closeSync(file);
      }
      if (!this.alive) {
        return;
      }
      this.saveError = false;
      this.saveStatus = `${label}已保存到系统图库，可在扫一扫中选择相册识别。`;
    } catch (_error) {
      if (!this.alive) {
        return;
      }
      this.saveError = true;
      this.saveStatus = `保存${label}失败，请重试或截屏扫描。`;
    }
  }

  build() {
    Column({ space: 14 }) {
      SectionCard({ cardPadding: 16 }) {
        Column({ space: 10 }) {
          Text('感谢使用 ZheNS')
            .fontSize(18)
            .fontWeight(FontWeight.Bold)
            .fontColor($r('app.color.text_primary'))
            .width('100%')
          Text('ZheNS 是一款由个人利用业余时间持续维护的免费开源移植项目。从底层渲染性能优化到界面交互打磨，每一步都离不开大家的反馈与鼓励。如果它为你带来了愉快的游玩时光，欢迎自愿请开发者喝杯咖啡；无论是否赞赏，应用内所有功能均保持完整免费开放。')
            .fontSize(14)
            .lineHeight(22)
            .fontColor($r('app.color.text_secondary'))
            .width('100%')
        }
        .width('100%')
      }

      if (this.saveStatus.length > 0) {
        StatusBanner({
          tone: this.saveError ? 'error' : 'info',
          message: this.saveStatus
        })
      }

      SectionCard({ cardPadding: 16 }) {
        Column({ space: 12 }) {
          Text('微信赞赏')
            .fontSize(15)
            .fontWeight(FontWeight.Bold)
            .fontColor($r('app.color.text_primary'))
          Column() {
            Image($r('app.media.support_wechat_qr'))
              .width(216)
              .height(216)
              .objectFit(ImageFit.Contain)
          }
          .padding(12)
          .backgroundColor('#FFFFFF')
          .borderRadius(16)
          SaveButton({
            icon: SaveIconStyle.FULL_FILLED,
            text: SaveDescription.SAVE_TO_GALLERY,
            buttonType: ButtonType.Capsule
          })
            .height(40)
            .onClick((_event: ClickEvent, result: SaveButtonOnClickResult): void => {
              if (result === SaveButtonOnClickResult.SUCCESS) {
                void this.saveQrToGallery('wechat');
              }
            })
        }
        .width('100%')
        .alignItems(HorizontalAlign.Center)
      }

      SectionCard({ cardPadding: 16 }) {
        Column({ space: 12 }) {
          Text('支付宝赞赏')
            .fontSize(15)
            .fontWeight(FontWeight.Bold)
            .fontColor($r('app.color.text_primary'))
          Column() {
            Image($r('app.media.support_alipay_qr'))
              .width(216)
              .height(216)
              .objectFit(ImageFit.Contain)
          }
          .padding(12)
          .backgroundColor('#FFFFFF')
          .borderRadius(16)
          SaveButton({
            icon: SaveIconStyle.FULL_FILLED,
            text: SaveDescription.SAVE_TO_GALLERY,
            buttonType: ButtonType.Capsule
          })
            .height(40)
            .onClick((_event: ClickEvent, result: SaveButtonOnClickResult): void => {
              if (result === SaveButtonOnClickResult.SUCCESS) {
                void this.saveQrToGallery('alipay');
              }
            })
        }
        .width('100%')
        .alignItems(HorizontalAlign.Center)
      }

      Text('点击按钮保存到图库，在微信 / 支付宝扫一扫中从相册识别。')
        .fontSize(12)
        .fontColor($r('app.color.text_tertiary'))
        .textAlign(TextAlign.Center)
        .width('100%')
    }
    .width('100%')
  }
}
