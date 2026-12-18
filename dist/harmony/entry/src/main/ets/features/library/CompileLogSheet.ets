// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
import { pasteboard } from '@kit.BasicServicesKit';
import { FRONTEND_EVENTS } from '../../native/FrontendEvents';
import { fetchJobLog, JobLogResult } from '../../native/NativeBridge';
import { showToastMessage } from '../../services/DialogService';

const MAX_LOG_CHARS: number = 65536;

@Component
export struct CompileLogSheet {
  @Prop jobId: number = 0;
  @Prop jobName: string = '';
  onClose: () => void = (): void => {};

  @State private logText: string = '';
  @State private truncated: boolean = false;
  @State private loadError: string = '';
  @State private autoFollow: boolean = true;

  private readonly scroller: Scroller = new Scroller();
  private unsubscribe: (() => void) | undefined = undefined;
  private alive: boolean = false;

  aboutToAppear(): void {
    this.alive = true;
    this.loadInitialLog();
    this.unsubscribe = FRONTEND_EVENTS.subscribe({
      onJobLog: (id: number, chunk: string): void => {
        if (!this.alive || id !== this.jobId || chunk.length === 0) {
          return;
        }
        let next: string = this.logText + chunk;
        if (next.length > MAX_LOG_CHARS) {
          next = next.slice(next.length - MAX_LOG_CHARS);
          this.truncated = true;
        }
        this.logText = next;
        if (this.autoFollow) {
          setTimeout((): void => {
            if (this.alive) {
              this.scroller.scrollEdge(Edge.Bottom);
            }
          }, 16);
        }
      }
    });
  }

  aboutToDisappear(): void {
    this.alive = false;
    if (this.unsubscribe !== undefined) {
      this.unsubscribe();
      this.unsubscribe = undefined;
    }
  }

  private loadInitialLog(): void {
    if (this.jobId <= 0) {
      this.logText = '';
      this.loadError = '无效的任务编号。';
      return;
    }
    const res: JobLogResult = fetchJobLog(this.jobId, 400);
    if (!res.ok) {
      this.loadError = res.message.length > 0 ? res.message : '无法读取任务日志。';
      return;
    }
    this.loadError = '';
    this.logText = res.text;
    this.truncated = res.truncated;
    setTimeout((): void => {
      if (this.alive) {
        this.scroller.scrollEdge(Edge.Bottom);
      }
    }, 32);
  }

  private async copyLog(): Promise<void> {
    if (this.logText.length === 0) {
      showToastMessage(this.getUIContext(), '暂无可复制的日志内容');
      return;
    }
    try {
      await pasteboard.getSystemPasteboard().setData(
        pasteboard.createData(pasteboard.MIMETYPE_TEXT_PLAIN, this.logText)
      );
      showToastMessage(this.getUIContext(), '已复制编译日志');
    } catch (_error) {
      showToastMessage(this.getUIContext(), '复制失败，系统剪贴板不可用');
    }
  }

  build() {
    Column({ space: 12 }) {
      Row({ space: 10 }) {
        Column({ space: 2 }) {
          Text(this.jobName.length > 0 ? this.jobName : `任务 #${this.jobId}`)
            .fontSize(17)
            .fontWeight(FontWeight.Bold)
            .fontColor($r('app.color.text_primary'))
            .maxLines(1)
            .textOverflow({ overflow: TextOverflow.Ellipsis })
          Text(this.truncated ? '显示最近输出（已截断早期日志）' : '实时编译输出')
            .fontSize(12)
            .fontColor($r('app.color.text_tertiary'))
        }
        .layoutWeight(1)
        .alignItems(HorizontalAlign.Start)

        Button('关闭')
          .height(38)
          .padding({ left: 14, right: 14 })
          .fontSize(13)
          .fontColor($r('app.color.text_secondary'))
          .backgroundColor($r('app.color.surface_subtle'))
          .borderRadius(999)
          .onClick((): void => {
            this.onClose();
          })
      }
      .width('100%')

      if (this.loadError.length > 0) {
        Text(this.loadError)
          .fontSize(13)
          .fontColor($r('app.color.error_text'))
          .width('100%')
          .padding(12)
          .backgroundColor($r('app.color.error_surface'))
          .borderRadius(14)
      }

      Scroll(this.scroller) {
        Text(this.logText.length > 0 ? this.logText : '等待任务输出…')
          .fontSize(11)
          .lineHeight(17)
          .fontFamily('monospace')
          .fontColor('#E6EDF3')
          .copyOption(CopyOptions.InApp)
          .width('100%')
          .padding(14)
      }
      .width('100%')
      .layoutWeight(1)
      .backgroundColor('#171B22')
      .borderRadius(16)
      .border({ width: 1, color: '#2B3240' })
      .scrollBar(BarState.Auto)
      .edgeEffect(EdgeEffect.Spring)

      Row({ space: 10 }) {
        Button('复制日志')
          .layoutWeight(1)
          .height(42)
          .fontSize(14)
          .fontWeight(FontWeight.Medium)
          .fontColor($r('app.color.text_primary'))
          .backgroundColor($r('app.color.surface'))
          .border({ width: 1, color: $r('app.color.border') })
          .borderRadius(999)
          .onClick((): void => {
            void this.copyLog();
          })

        Button('滚动到底部')
          .layoutWeight(1)
          .height(42)
          .fontSize(14)
          .fontWeight(FontWeight.Medium)
          .fontColor($r('app.color.on_accent'))
          .backgroundColor($r('app.color.accent'))
          .borderRadius(999)
          .onClick((): void => {
            this.autoFollow = true;
            this.scroller.scrollEdge(Edge.Bottom);
          })
      }
      .width('100%')
    }
    .width('100%')
    .height('100%')
    .padding({ left: 18, right: 18, top: 16, bottom: 20 })
    .backgroundColor($r('app.color.page_background'))
  }
}
