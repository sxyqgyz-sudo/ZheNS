// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors

@Component
export struct NavRow {
  @Prop icon: Resource = $r('app.media.ic_settings_gear');
  @Prop title: string = '';
  @Prop subtitle: string = '';
  @Prop trailingText: string = '›';
  @Prop rowEnabled: boolean = true;
  onRowClick: () => void = (): void => {};

  build() {
    Button({ type: ButtonType.Normal }) {
      Row({ space: 14 }) {
        Image(this.icon)
          .width(40)
          .height(40)
          .padding(7)
          .fillColor($r('app.color.accent_text'))
          .backgroundColor($r('app.color.accent_surface'))
          .borderRadius(14)
          .border({ width: 1, color: $r('app.color.hairline_highlight') })
        Column({ space: 2 }) {
          Text(this.title)
            .fontSize(16)
            .fontWeight(FontWeight.Medium)
            .fontColor($r('app.color.text_primary'))
            .maxLines(1)
            .textOverflow({ overflow: TextOverflow.Ellipsis })
          if (this.subtitle.length > 0) {
            Text(this.subtitle)
              .fontSize(12)
              .fontColor($r('app.color.text_tertiary'))
              .maxLines(2)
              .textOverflow({ overflow: TextOverflow.Ellipsis })
          }
        }
        .layoutWeight(1)
        .alignItems(HorizontalAlign.Start)
        if (this.trailingText.length > 0) {
          Text(this.trailingText)
            .fontSize(22)
            .fontColor($r('app.color.text_tertiary'))
        }
      }
      .width('100%')
      .padding({ left: 16, right: 16, top: 12, bottom: 12 })
      .alignItems(VerticalAlign.Center)
    }
    .width('100%')
    .padding(0)
    .enabled(this.rowEnabled)
    .backgroundColor(Color.Transparent)
    .focusable(true)
    .focusOnTouch(false)
    .stateStyles({
      normal: {
        .backgroundColor(Color.Transparent)
        .scale({ x: 1, y: 1 })
        .border({ width: 0, color: Color.Transparent })
      },
      pressed: {
        .backgroundColor($r('app.color.press_scrim'))
        .scale({ x: 0.985, y: 0.985 })
      },
      focused: {
        .backgroundColor($r('app.color.accent_surface'))
        .border({ width: 2, color: $r('app.color.focus_ring') })
      },
      disabled: {
        .opacity(0.45)
      }
    })
    .animation({ duration: 160, curve: Curve.FastOutSlowIn })
    .accessibilityText(this.title)
    .onClick((): void => {
      this.onRowClick();
    })
  }
}
