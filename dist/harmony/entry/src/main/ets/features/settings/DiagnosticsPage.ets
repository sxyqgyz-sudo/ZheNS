// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
import { pasteboard } from '@kit.BasicServicesKit';
import { SectionCard } from '../../components/SectionCard';
import {
  buildDiagnosticsPresentation,
  DiagPresentation,
  DiagRowItem,
  DiagSectionCard,
  DiagTone,
  formatDiagnosticsCopyText
} from '../../diagnostics/DeviceDiagnosticsModel';
import { DeviceDiagnosticsPayload, runDeviceDiagnostics } from '../../native/NativeBridge';
import { showToastMessage } from '../../services/DialogService';

@Component
export struct DiagnosticsPage {
  @State private running: boolean = false;
  @State private payload: DeviceDiagnosticsPayload | undefined = undefined;
  @State private presentation: DiagPresentation | undefined = undefined;
  @State private jsonExpanded: boolean = false;
  @State private errorText: string = '';

  aboutToAppear(): void {
    this.executeProbe();
  }

  private executeProbe(): void {
    if (this.running) {
      return;
    }
    this.running = true;
    this.errorText = '';
    try {
      const res: DeviceDiagnosticsPayload = runDeviceDiagnostics();
      this.payload = res;
      if (!res.ok) {
        this.errorText = res.errorMessage.length > 0 ? res.errorMessage : '诊断探针返回异常。';
        this.presentation = undefined;
      } else {
        this.presentation = buildDiagnosticsPresentation(res);
      }
    } finally {
      this.running = false;
    }
  }

  private async copyReport(): Promise<void> {
    if (this.presentation === undefined || this.payload === undefined) {
      return;
    }
    try {
      const text: string = formatDiagnosticsCopyText(this.presentation, this.payload);
      const data: pasteboard.PasteData = pasteboard.createData(pasteboard.MIMETYPE_TEXT_PLAIN, text);
      await pasteboard.getSystemPasteboard().setData(data);
      showToastMessage(this.getUIContext(), '已复制诊断报告到剪贴板');
    } catch (_err) {
      showToastMessage(this.getUIContext(), '复制失败，请稍后重试');
    }
  }

  private badgeBg(tone: DiagTone): Resource {
    if (tone === 'good') {
      return $r('app.color.success_surface');
    }
    if (tone === 'warn') {
      return $r('app.color.warning_surface');
    }
    if (tone === 'blocked') {
      return $r('app.color.error_surface');
    }
    return $r('app.color.surface_subtle');
  }

  private badgeFg(tone: DiagTone): Resource {
    if (tone === 'good') {
      return $r('app.color.success_text');
    }
    if (tone === 'warn') {
      return $r('app.color.warning_text');
    }
    if (tone === 'blocked') {
      return $r('app.color.error_text');
    }
    return $r('app.color.text_secondary');
  }

  @Builder
  private countTile(label: string, value: number, tone: DiagTone, highlight: boolean) {
    Column({ space: 4 }) {
      Text(`${value}`)
        .fontSize(22)
        .fontWeight(FontWeight.Bold)
        .fontColor(highlight ? this.badgeFg(tone) : $r('app.color.text_primary'))
      Text(label)
        .fontSize(12)
        .fontWeight(tone === 'blocked' && highlight ? FontWeight.Bold : FontWeight.Normal)
        .fontColor(tone === 'blocked' && highlight ? $r('app.color.error_text') : $r('app.color.text_tertiary'))
    }
    .layoutWeight(1)
    .padding({ top: 12, bottom: 12 })
    .backgroundColor(highlight ? this.badgeBg(tone) : $r('app.color.surface_subtle'))
    .border({
      width: tone === 'blocked' && highlight ? 1 : 0,
      color: tone === 'blocked' && highlight ? $r('app.color.error_text') : Color.Transparent
    })
    .borderRadius(14)
    .alignItems(HorizontalAlign.Center)
  }

  build() {
    Column({ space: 14 }) {
      // 操作栏
      Row({ space: 10 }) {
        Button(this.running ? '正在检测…' : '一键全面诊断')
          .layoutWeight(1)
          .height(44)
          .fontSize(15)
          .fontWeight(FontWeight.Medium)
          .fontColor('#FFFFFF')
          .backgroundColor($r('app.color.accent'))
          .borderRadius(14)
          .enabled(!this.running)
          .onClick((): void => {
            this.executeProbe();
          })

        Button('复制报告')
          .height(44)
          .padding({ left: 18, right: 18 })
          .fontSize(14)
          .fontWeight(FontWeight.Medium)
          .fontColor($r('app.color.text_primary'))
          .backgroundColor($r('app.color.surface'))
          .border({ width: '1px', color: $r('app.color.border') })
          .borderRadius(14)
          .enabled(!this.running && this.presentation !== undefined)
          .onClick((): void => {
            void this.copyReport();
          })
      }
      .width('100%')

      if (this.errorText.length > 0) {
        SectionCard() {
          Text(this.errorText)
            .fontSize(14)
            .fontColor($r('app.color.error_text'))
            .padding(16)
            .width('100%')
        }
      }

      if (this.presentation !== undefined) {
        // 总览卡片
        SectionCard() {
          Column({ space: 12 }) {
            Text(this.presentation.headline)
              .fontSize(16)
              .fontWeight(FontWeight.Bold)
              .fontColor(this.presentation.blockedCount > 0 ? $r('app.color.error_text') : $r('app.color.text_primary'))
              .width('100%')

            Row({ space: 8 }) {
              this.countTile('不可运行', this.presentation.blockedCount, 'blocked', this.presentation.blockedCount > 0)
              this.countTile('已支持', this.presentation.goodCount, 'good', this.presentation.goodCount > 0)
              this.countTile('自动兼容', this.presentation.compatCount, 'compat', false)
              this.countTile('需关注', this.presentation.warnCount, 'warn', this.presentation.warnCount > 0)
            }
            .width('100%')

            Text(this.presentation.routingSummary)
              .fontSize(13)
              .lineHeight(19)
              .fontColor(this.presentation.blockedCount > 0 ? $r('app.color.error_text') : $r('app.color.text_secondary'))
              .width('100%')
          }
          .padding(16)
          .width('100%')
        }

        // 分层能力分组卡片
        ForEach(
          this.presentation.sections,
          (section: DiagSectionCard) => {
            Column({ space: 8 }) {
              Text(section.title)
                .fontSize(13)
                .fontWeight(FontWeight.Bold)
                .fontColor($r('app.color.text_tertiary'))
                .width('100%')
                .padding({ left: 4 })

              SectionCard() {
                Column() {
                  ForEach(
                    section.rows,
                    (row: DiagRowItem, idx: number) => {
                      if (idx > 0) {
                        Divider().color($r('app.color.border')).margin({ left: 16, right: 16 })
                      }
                      Column({ space: 4 }) {
                        Row({ space: 8 }) {
                          Text(row.label)
                            .fontSize(15)
                            .fontWeight(FontWeight.Medium)
                            .fontColor($r('app.color.text_primary'))
                            .layoutWeight(1)

                          Text(row.badge)
                            .fontSize(12)
                            .fontWeight(FontWeight.Medium)
                            .fontColor(this.badgeFg(row.tone))
                            .backgroundColor(this.badgeBg(row.tone))
                            .padding({ left: 10, right: 10, top: 3, bottom: 3 })
                            .borderRadius(999)
                        }
                        .width('100%')
                        .alignItems(VerticalAlign.Center)

                        Text(row.detail)
                          .fontSize(12)
                          .lineHeight(18)
                          .fontColor(row.tone === 'blocked' ? $r('app.color.error_text') : $r('app.color.text_secondary'))
                          .width('100%')
                      }
                      .width('100%')
                      .padding({ left: 16, right: 16, top: 12, bottom: 12 })
                    },
                    (row: DiagRowItem) => `${section.title}:${row.label}`
                  )
                }
                .width('100%')
              }
            }
            .width('100%')
          },
          (section: DiagSectionCard) => section.title
        )

        // 代码级原始 JSON 折叠卡片
        SectionCard() {
          Column() {
            Row() {
              Text('代码级原始 JSON')
                .fontSize(15)
                .fontWeight(FontWeight.Medium)
                .fontColor($r('app.color.text_primary'))
                .layoutWeight(1)
              Text(this.jsonExpanded ? '收起 ⌄' : '展开 ›')
                .fontSize(13)
                .fontColor($r('app.color.text_tertiary'))
            }
            .width('100%')
            .padding({ left: 16, right: 16, top: 14, bottom: 14 })
            .onClick((): void => {
              this.jsonExpanded = !this.jsonExpanded;
            })

            if (this.jsonExpanded) {
              Divider().color($r('app.color.border')).margin({ left: 16, right: 16 })
              Text(this.presentation.formattedJson)
                .fontSize(11)
                .lineHeight(16)
                .fontFamily('monospace')
                .fontColor($r('app.color.text_secondary'))
                .copyOption(CopyOptions.LocalDevice)
                .padding(14)
                .width('100%')
            }
          }
          .width('100%')
        }
      }
    }
    .width('100%')
  }
}
