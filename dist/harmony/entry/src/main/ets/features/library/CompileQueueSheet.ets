// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
import { FRONTEND_EVENTS } from '../../native/FrontendEvents';
import {
  cancelCompileJob,
  CompileJobEntry,
  CompileJobKind,
  CompileJobState,
  JobsSnapshot,
  removeCompileJob,
  SimpleActionResult
} from '../../native/NativeBridge';
import { showConfirmDialog, showToastMessage } from '../../services/DialogService';
import { CompileLogSheet } from './CompileLogSheet';

@Component
export struct CompileQueueSheet {
  @Prop snapshot: JobsSnapshot = {
    ok: true,
    runningJobId: 0,
    overallPercent: -1,
    jobs: [],
    message: ''
  };
  onClose: () => void = (): void => {};

  @State private selectedLogJobId: number = 0;
  @State private selectedLogJobName: string = '';

  private kindLabel(kind: CompileJobKind): string {
    if (kind === 'compile') {
      return '首次编译';
    }
    if (kind === 'aot') {
      return 'AOT Pack';
    }
    return '重编译';
  }

  private stateLabel(job: CompileJobEntry): string {
    if (job.state === 'running') {
      return '进行中';
    }
    if (job.state === 'waiting') {
      return job.place >= 2 ? `排队 #${job.place - 1}` : '排队中';
    }
    if (job.state === 'ok') {
      return '已完成';
    }
    return '失败';
  }

  private stateTextColor(state: CompileJobState): Resource {
    if (state === 'running' || state === 'ok') {
      return $r('app.color.accent_text');
    }
    if (state === 'failed') {
      return $r('app.color.error_text');
    }
    return $r('app.color.warning_text');
  }

  private stateBgColor(state: CompileJobState): Resource {
    if (state === 'running' || state === 'ok') {
      return $r('app.color.accent_surface');
    }
    if (state === 'failed') {
      return $r('app.color.error_surface');
    }
    return $r('app.color.warning_surface');
  }

  private handleCancelJob(job: CompileJobEntry): void {
    const isRunning: boolean = job.state === 'running';
    showConfirmDialog(
      this.getUIContext(),
      isRunning ? '取消正在运行的任务' : '取消排队任务',
      isRunning
        ? `确定要中止「${job.name}」的当前编译任务吗？`
        : `确定要将「${job.name}」移出等待队列吗？`,
      '确认取消',
      (): void => {
        const res: SimpleActionResult = cancelCompileJob(job.id);
        if (!res.ok) {
          showToastMessage(this.getUIContext(), res.message.length > 0 ? res.message : '取消任务失败');
        } else {
          FRONTEND_EVENTS.refreshSnapshot();
        }
      },
      true
    );
  }

  private handleRemoveJob(job: CompileJobEntry): void {
    const res: SimpleActionResult = removeCompileJob(job.id);
    if (!res.ok) {
      showToastMessage(this.getUIContext(), res.message.length > 0 ? res.message : '移除任务失败');
    } else {
      FRONTEND_EVENTS.refreshSnapshot();
    }
  }

  @Builder
  private jobRow(job: CompileJobEntry) {
    Column({ space: 10 }) {
      Row({ space: 8 }) {
        Column({ space: 4 }) {
          Text(job.name)
            .fontSize(15)
            .fontWeight(FontWeight.Bold)
            .fontColor($r('app.color.text_primary'))
            .maxLines(2)
            .textOverflow({ overflow: TextOverflow.Ellipsis })
            .width('100%')

          Row({ space: 6 }) {
            Text(this.stateLabel(job))
              .fontSize(10)
              .fontWeight(FontWeight.Bold)
              .fontColor(this.stateTextColor(job.state))
              .padding({ left: 7, right: 7, top: 2, bottom: 2 })
              .backgroundColor(this.stateBgColor(job.state))
              .borderRadius(7)

            Text(this.kindLabel(job.kind))
              .fontSize(10)
              .fontColor($r('app.color.text_secondary'))
              .padding({ left: 7, right: 7, top: 2, bottom: 2 })
              .backgroundColor($r('app.color.surface_subtle'))
              .borderRadius(7)

            if (job.stepLabel.length > 0 && job.state === 'running') {
              Text(job.stepLabel)
                .fontSize(10)
                .fontColor($r('app.color.text_tertiary'))
                .maxLines(1)
                .textOverflow({ overflow: TextOverflow.Ellipsis })
            }
          }
          .width('100%')
        }
        .layoutWeight(1)
        .alignItems(HorizontalAlign.Start)
      }
      .width('100%')

      if (job.state === 'running') {
        Column({ space: 4 }) {
          if (job.percent >= 0) {
            Progress({ value: Math.min(100, Math.max(0, job.percent)), total: 100, type: ProgressType.Linear })
              .width('100%')
              .height(6)
              .color($r('app.color.accent'))
              .backgroundColor($r('app.color.surface_subtle'))
          } else {
            Progress({ value: 0, total: 100, type: ProgressType.Linear })
              .width('100%')
              .height(6)
              .color($r('app.color.accent'))
              .backgroundColor($r('app.color.surface_subtle'))
          }
          Row() {
            Text(job.stepDetail.length > 0 ? job.stepDetail : '正在处理…')
              .fontSize(12)
              .fontColor($r('app.color.text_secondary'))
              .maxLines(1)
              .textOverflow({ overflow: TextOverflow.Ellipsis })
              .layoutWeight(1)
            if (job.progressText.length > 0) {
              Text(job.progressText)
                .fontSize(12)
                .fontWeight(FontWeight.Medium)
                .fontColor($r('app.color.accent_text'))
            } else if (job.percent >= 0) {
              Text(`${Math.round(job.percent)}%`)
                .fontSize(12)
                .fontWeight(FontWeight.Medium)
                .fontColor($r('app.color.accent_text'))
            }
          }
          .width('100%')
        }
        .width('100%')
      } else if (job.said.length > 0) {
        Text(job.said)
          .fontSize(12)
          .lineHeight(18)
          .fontColor(job.state === 'failed' ? $r('app.color.error_text') : $r('app.color.text_secondary'))
          .width('100%')
      }

      Row({ space: 8 }) {
        Button('查看日志')
          .height(38)
          .padding({ left: 14, right: 14 })
          .fontSize(12)
          .fontColor($r('app.color.text_secondary'))
          .backgroundColor($r('app.color.surface_subtle'))
          .borderRadius(999)
          .onClick((): void => {
            this.selectedLogJobId = job.id;
            this.selectedLogJobName = job.name;
          })

        if (job.state === 'running' || job.state === 'waiting') {
          Button('取消')
            .height(38)
            .padding({ left: 14, right: 14 })
            .fontSize(12)
            .fontColor($r('app.color.destructive'))
            .backgroundColor($r('app.color.error_surface'))
            .borderRadius(999)
            .onClick((): void => {
              this.handleCancelJob(job);
            })
        }

        if (job.state === 'ok' || job.state === 'failed') {
          Button('移除')
            .height(38)
            .padding({ left: 14, right: 14 })
            .fontSize(12)
            .fontColor($r('app.color.text_secondary'))
            .backgroundColor($r('app.color.surface_subtle'))
            .borderRadius(999)
            .onClick((): void => {
              this.handleRemoveJob(job);
            })
        }
      }
      .width('100%')
      .justifyContent(FlexAlign.End)
    }
    .width('100%')
    .padding(14)
    .backgroundColor($r('app.color.surface'))
    .borderRadius(18)
    .border({ width: 1, color: $r('app.color.border') })
  }

  build() {
    if (this.selectedLogJobId > 0) {
      CompileLogSheet({
        jobId: this.selectedLogJobId,
        jobName: this.selectedLogJobName,
        onClose: (): void => {
          this.selectedLogJobId = 0;
          this.selectedLogJobName = '';
        }
      })
    } else {
      Column({ space: 12 }) {
        Row() {
          Column({ space: 2 }) {
            Text('编译任务队列')
              .fontSize(19)
              .fontWeight(FontWeight.Bold)
              .fontColor($r('app.color.text_primary'))
            Text(this.snapshot.jobs.length > 0 ? `共 ${this.snapshot.jobs.length} 个任务` : '当前队列空闲')
              .fontSize(12)
              .fontColor($r('app.color.text_tertiary'))
          }
          .alignItems(HorizontalAlign.Start)
          .layoutWeight(1)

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

        if (this.snapshot.jobs.length === 0) {
          Column({ space: 8 }) {
            Text('暂无编译或打包任务')
              .fontSize(15)
              .fontWeight(FontWeight.Medium)
              .fontColor($r('app.color.text_secondary'))
            Text('点击未重编译的游戏或通过单游戏操作菜单发起编译后，会在此展示实时进度。')
              .fontSize(12)
              .lineHeight(18)
              .fontColor($r('app.color.text_tertiary'))
              .textAlign(TextAlign.Center)
          }
          .width('100%')
          .layoutWeight(1)
          .justifyContent(FlexAlign.Center)
          .alignItems(HorizontalAlign.Center)
          .padding(24)
        } else {
          List({ space: 10 }) {
            ForEach(this.snapshot.jobs, (job: CompileJobEntry) => {
              ListItem() {
                this.jobRow(job)
              }
            }, (job: CompileJobEntry): string => `${job.id}:${job.state}:${job.percent}:${job.stepLabel}:${job.place}`)
          }
          .width('100%')
          .layoutWeight(1)
          .scrollBar(BarState.Auto)
          .edgeEffect(EdgeEffect.Spring)
        }
      }
      .width('100%')
      .height('100%')
      .padding({ left: 18, right: 18, top: 16, bottom: 20 })
      .backgroundColor($r('app.color.page_background'))
    }
  }
}
