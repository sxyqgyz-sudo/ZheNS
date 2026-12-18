// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors

export type ArtworkMode = 'cover' | 'empty';

@Component
export struct SwitchArtwork {
  @Prop mode: ArtworkMode = 'cover';
  @Prop title: string = '';
  @Prop coverFontSize: number = 24;

  private initialChar(): string {
    const trimmed: string = this.title.trim();
    if (trimmed.length === 0) {
      return 'Z';
    }
    return trimmed.slice(0, 1).toUpperCase();
  }

  build() {
    if (this.mode === 'cover') {
      Stack({ alignContent: Alignment.Center }) {
        // 冷绯红与珍珠白柔和渐变底
        Column()
          .width('100%')
          .height('100%')
          .linearGradient({
            angle: 135,
            colors: [
              [$r('app.color.artwork_cover_start'), 0.0],
              [$r('app.color.artwork_cover_mid'), 0.45],
              [$r('app.color.artwork_cover_end'), 1.0]
            ]
          })

        // 极简掌机轮廓剪影（左绯红手柄 + 中间深炭屏幕 + 右亮白手柄）
        Row({ space: 3 }) {
          Column()
            .width('18%')
            .height('62%')
            .backgroundColor('#45D81B4C')
            .border({ width: '1px', color: '#59FFFFFF' })
            .borderRadius({ topLeft: 8, bottomLeft: 8, topRight: 2, bottomRight: 2 })
          Column()
            .width('52%')
            .height('62%')
            .backgroundColor('#2E181C26')
            .borderRadius(3)
          Column()
            .width('18%')
            .height('62%')
            .backgroundColor('#E6FFFFFF')
            .border({ width: '1px', color: '#2E181C26' })
            .borderRadius({ topLeft: 2, bottomLeft: 2, topRight: 8, bottomRight: 8 })
        }
        .width('82%')
        .height('82%')
        .justifyContent(FlexAlign.Center)
        .alignItems(VerticalAlign.Center)

        Text(this.initialChar())
          .fontSize(this.coverFontSize)
          .fontWeight(FontWeight.Bold)
          .fontColor(Color.White)
          .padding({ left: 8, right: 8, top: 2, bottom: 2 })
          .backgroundColor('#99181C26')
          .borderRadius(10)
      }
      .width('100%')
      .height('100%')
      .clip(true)
    } else {
      // 4:3 空库插画：极简左红右白掌机几何图形 + 柔和光晕（深浅双态资源绑定）
      Stack({ alignContent: Alignment.Center }) {
        Column()
          .width('100%')
          .height('100%')
          .linearGradient({
            angle: 135,
            colors: [
              [$r('app.color.artwork_empty_start'), 0.0],
              [$r('app.color.artwork_empty_mid'), 0.52],
              [$r('app.color.artwork_empty_end'), 1.0]
            ]
          })

        // 柔和装饰圆点（左上绯红光晕 + 右下纯净白光晕）
        Column()
          .width(112)
          .height(112)
          .borderRadius(999)
          .backgroundColor($r('app.color.artwork_red_glow'))
          .position({ x: -24, y: -24 })
        Column()
          .width(96)
          .height(96)
          .borderRadius(999)
          .backgroundColor($r('app.color.artwork_white_glow'))
          .position({ x: '72%', y: '62%' })

        // 居中极简掌机造型（左红右白）
        Row({ space: 6 }) {
          // 左侧手柄块（冷绯红）
          Column({ space: 8 }) {
            Column()
              .width(12)
              .height(12)
              .borderRadius(999)
              .backgroundColor('#FFFFFF')
            Column({ space: 4 }) {
              Column().width(5).height(5).borderRadius(999).backgroundColor('#D9FFFFFF')
              Column().width(5).height(5).borderRadius(999).backgroundColor('#D9FFFFFF')
            }
          }
          .width(34)
          .height(92)
          .justifyContent(FlexAlign.Center)
          .alignItems(HorizontalAlign.Center)
          .backgroundColor($r('app.color.accent'))
          .borderRadius({ topLeft: 18, bottomLeft: 18, topRight: 4, bottomRight: 4 })
          .shadow({ radius: 10, color: $r('app.color.artwork_red_glow'), offsetY: 4 })

          // 中间屏幕
          Column({ space: 8 }) {
            Column()
              .width(88)
              .height(52)
              .borderRadius(6)
              .backgroundColor('#1E2633')
            Row({ space: 6 }) {
              Column().width(28).height(4).borderRadius(2).backgroundColor('#465366')
              Column().width(14).height(4).borderRadius(2).backgroundColor($r('app.color.accent'))
            }
          }
          .width(108)
          .height(92)
          .justifyContent(FlexAlign.Center)
          .alignItems(HorizontalAlign.Center)
          .backgroundColor('#2B3340')
          .borderRadius(8)
          .shadow({ radius: 12, color: $r('app.color.elevation_2_shadow'), offsetY: 4 })

          // 右侧手柄块（Switch OLED 白色）
          Column({ space: 8 }) {
            Column({ space: 4 }) {
              Column().width(5).height(5).borderRadius(999).backgroundColor('#7A8499')
              Column().width(5).height(5).borderRadius(999).backgroundColor('#7A8499')
            }
            Column()
              .width(12)
              .height(12)
              .borderRadius(999)
              .backgroundColor('#3B4354')
          }
          .width(34)
          .height(92)
          .justifyContent(FlexAlign.Center)
          .alignItems(HorizontalAlign.Center)
          .backgroundColor($r('app.color.artwork_white_joycon'))
          .border({ width: '1px', color: $r('app.color.border') })
          .borderRadius({ topLeft: 4, bottomLeft: 4, topRight: 18, bottomRight: 18 })
          .shadow({ radius: 10, color: $r('app.color.artwork_white_glow'), offsetY: 4 })
        }
        .justifyContent(FlexAlign.Center)
        .alignItems(VerticalAlign.Center)
      }
      .width('100%')
      .aspectRatio(4 / 3)
      .borderRadius(20)
      .clip(true)
      .border({ width: '1px', color: $r('app.color.border') })
    }
  }
}
