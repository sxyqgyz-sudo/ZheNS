// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors

@Component
export struct SectionCard {
  @Prop cardPadding: number = 0;
  @Prop cardRadius: number = 24;
  @BuilderParam content: () => void = this.emptyContent;

  @Builder
  private emptyContent(): void {
  }

  build() {
    Stack({ alignContent: Alignment.Top }) {
      Column() {
        this.content()
      }
      .width('100%')
      .padding(this.cardPadding)
      .backgroundColor($r('app.color.surface'))
      .linearGradient({
        angle: 180,
        colors: [
          [$r('app.color.sheen_top'), 0.0],
          [$r('app.color.sheen_bottom'), 1.0]
        ]
      })
      .borderRadius(this.cardRadius)
      .clip(true)
      .border({ width: '1px', color: $r('app.color.border') })

      Column()
        .width('100%')
        .height(1)
        .backgroundColor($r('app.color.hairline_highlight'))
        .borderRadius({ topLeft: this.cardRadius, topRight: this.cardRadius })
        .hitTestBehavior(HitTestMode.None)
    }
    .width('100%')
    .borderRadius(this.cardRadius)
    .shadow({ radius: 24, color: $r('app.color.elevation_2_shadow'), offsetX: 0, offsetY: 10 })
  }
}
