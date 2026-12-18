// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
import { fileUri } from '@kit.CoreFileKit';
import {
  formatByteSize,
  GameSaveStateEntry,
  removeSaveState,
  SimpleActionResult
} from '../../native/NativeBridge';
import { showConfirmDialog, showToastMessage } from '../../services/DialogService';

@Component
export struct SaveStatesSheet {
  @Prop gamePath: string = '';
  @Prop gameTitle: string = '';
  @Prop saveStates: GameSaveStateEntry[] = [];
  onBack: () => void = (): void => {};
  onLaunchFromState: (statePath: string) => void = (_statePath: string): void => {};
  onReloadDetails: () => void = (): void => {};

  @State private deletingPath: string = '';

  private formatTime(ms: number): string {
    if (!Number.isFinite(ms) || ms <= 0) {
      return '时间未知';
    }
    const d: Date = new Date(ms);
    const pad = (n: number): string => (n < 10 ? `0${n}` : `${n}`);
    return `${d.getFullYear()}-${pad(d.getMonth() + 1)}-${pad(d.getDate())} ${pad(d.getHours())}:${pad(d.getMinutes())}`;
  }

  private thumbUri(path: string): string {
    if (path.length === 0) {
      return '';
    }
    try {
      return fileUri.getUriFromPath(path);
    } catch (_error) {
      return '';
    }
  }

  private confirmDelete(item: GameSaveStateEntry): void {
    showConfirmDialog(
      this.getUIContext(),
      '删除存档状态',
      `确定要永久删除「${item.name}」吗？此操作无法撤销。`,
      '确认删除',
      (): void => {
        void this.executeDelete(item);
      },
      true
    );
  }

  private async executeDelete(item: GameSaveStateEntry): Promise<void> {
    if (this.deletingPath.length > 0) {
      return;
    }
    this.deletingPath = item.path;
    try {
      const res: SimpleActionResult = await removeSaveState(this.gamePath, item.path);
      if (res.ok) {
        showToastMessage(this.getUIContext(), '已删除存档状态');
        this.onReloadDetails();
      } else {
        showToastMessage(this.getUIContext(), res.message.length > 0 ? res.message : '删除失败');
      }
    } finally {
      this.deletingPath = '';
    }
  }

  build() {
    Column({ space: 12 }) {
      Row({ space: 10 }) {
        Button('返回')
          .height(38)
          .padding({ left: 14, right: 14 })
          .fontSize(13)
          .fontColor($r('app.color.text_secondary'))
          .backgroundColor($r('app.color.surface_subtle'))
          .borderRadius(999)
          .onClick((): void => {
            this.onBack();
          })

        Column({ space: 2 }) {
          Text('存档状态')
            .fontSize(18)
            .fontWeight(FontWeight.Bold)
            .fontColor($r('app.color.text_primary'))
          Text(this.gameTitle)
            .fontSize(12)
            .fontColor($r('app.color.text_tertiary'))
            .maxLines(1)
            .textOverflow({ overflow: TextOverflow.Ellipsis })
        }
        .layoutWeight(1)
        .alignItems(HorizontalAlign.Start)
      }
      .width('100%')

      if (this.saveStates.length === 0) {
        Column({ space: 8 }) {
          Text('暂无即时存档状态')
            .fontSize(15)
            .fontWeight(FontWeight.Medium)
            .fontColor($r('app.color.text_secondary'))
          Text('在游戏运行菜单中创建即时存档后，可在此快速恢复或管理。')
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
          ForEach(this.saveStates, (item: GameSaveStateEntry) => {
            ListItem() {
              Column({ space: 10 }) {
                Row({ space: 12 }) {
                  if (item.thumbPath.length > 0 && this.thumbUri(item.thumbPath).length > 0) {
                    Image(this.thumbUri(item.thumbPath))
                      .width(76)
                      .height(48)
                      .borderRadius(10)
                      .objectFit(ImageFit.Cover)
                  }
                  Column({ space: 4 }) {
                    Text(item.name)
                      .fontSize(14)
                      .fontWeight(FontWeight.Bold)
                      .fontColor($r('app.color.text_primary'))
                      .maxLines(1)
                      .textOverflow({ overflow: TextOverflow.Ellipsis })
                    Text(`${this.formatTime(item.mtimeMs)} · ${formatByteSize(item.sizeBytes)}`)
                      .fontSize(12)
                      .fontColor($r('app.color.text_tertiary'))
                  }
                  .layoutWeight(1)
                  .alignItems(HorizontalAlign.Start)
                }
                .width('100%')

                Row({ space: 8 }) {
                  Button('从此状态启动')
                    .layoutWeight(1)
                    .height(38)
                    .fontSize(13)
                    .fontWeight(FontWeight.Medium)
                    .fontColor($r('app.color.on_accent'))
                    .backgroundColor($r('app.color.accent'))
                    .borderRadius(999)
                    .enabled(this.deletingPath.length === 0)
                    .onClick((): void => {
                      this.onLaunchFromState(item.path);
                    })

                  Button(this.deletingPath === item.path ? '删除中…' : '删除')
                    .height(38)
                    .padding({ left: 16, right: 16 })
                    .fontSize(13)
                    .fontColor($r('app.color.destructive'))
                    .backgroundColor($r('app.color.error_surface'))
                    .borderRadius(999)
                    .enabled(this.deletingPath.length === 0)
                    .onClick((): void => {
                      this.confirmDelete(item);
                    })
                }
                .width('100%')
              }
              .width('100%')
              .padding(14)
              .backgroundColor($r('app.color.surface'))
              .borderRadius(18)
              .border({ width: 1, color: $r('app.color.border') })
            }
          }, (item: GameSaveStateEntry): string => `${item.id}:${item.mtimeMs}:${item.sizeBytes}`)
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
