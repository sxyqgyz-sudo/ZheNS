// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors

export type BannerTone = 'info' | 'warning' | 'error';

@Component
export struct StatusBanner {
  @Prop tone: BannerTone = 'info';
  @Prop title: string = '';
  @Prop message: string = '';

  private backgroundColorRes(): Resource {
    if (this.tone === 'error') {
      return $r('app.color.error_surface');
    }
    if (this.tone === 'warning') {
      return $r('app.color.warning_surface');
    }
    return $r('app.color.accent_surface');
  }

  private textColorRes(): Resource {
    if (this.tone === 'error') {
      return $r('app.color.error_text');
    }
    if (this.tone === 'warning') {
      return $r('app.color.warning_text');
    }
    return $r('app.color.accent_text');
  }

  build() {
    Row({ space: 10 }) {
      Column()
        .width(3)
        .borderRadius(2)
        .backgroundColor(this.textColorRes())
        .alignSelf(ItemAlign.Stretch)
      Column({ space: 4 }) {
        if (this.title.length > 0) {
          Text(this.title)
            .fontSize(13)
            .fontWeight(FontWeight.Bold)
            .fontColor(this.textColorRes())
            .width('100%')
        }
        if (this.message.length > 0) {
          Text(this.message)
            .fontSize(13)
            .lineHeight(19)
            .fontColor(this.textColorRes())
            .copyOption(CopyOptions.InApp)
            .width('100%')
        }
      }
      .layoutWeight(1)
      .alignItems(HorizontalAlign.Start)
    }
    .width('100%')
    .padding({ left: 14, right: 14, top: 11, bottom: 11 })
    .backgroundColor(this.backgroundColorRes())
    .borderRadius(16)
    .alignItems(VerticalAlign.Center)
  }
}
