// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
import {
  fetchHiddenGames,
  HiddenGameEntry,
  ListHiddenGamesResult,
  restoreGameEntry,
  SimpleActionResult
} from '../../native/NativeBridge';
import { showToastMessage } from '../../services/DialogService';

@Component
export struct HiddenGamesSheet {
  onClose: () => void = (): void => {};
  onRestored: () => void = (): void => {};

  @State private hiddenGames: HiddenGameEntry[] = [];
  @State private errorMessage: string = '';

  aboutToAppear(): void {
    this.reloadHidden();
  }

  private reloadHidden(): void {
    const res: ListHiddenGamesResult = fetchHiddenGames();
    if (res.ok) {
      this.hiddenGames = res.games;
      this.errorMessage = '';
    } else {
      this.errorMessage = res.message.length > 0 ? res.message : '读取已隐藏游戏失败。';
    }
  }

  private handleRestore(item: HiddenGameEntry): void {
    const res: SimpleActionResult = restoreGameEntry(item.path);
    if (res.ok) {
      showToastMessage(this.getUIContext(), `已恢复显示《${item.title}》`);
      this.reloadHidden();
      this.onRestored();
    } else {
      showToastMessage(this.getUIContext(), res.message.length > 0 ? res.message : '恢复失败');
    }
  }

  build() {
    Column({ space: 12 }) {
      Row() {
        Column({ space: 2 }) {
          Text('已隐藏的游戏')
            .fontSize(19)
            .fontWeight(FontWeight.Bold)
            .fontColor($r('app.color.text_primary'))
          Text(`共 ${this.hiddenGames.length} 款`)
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

      if (this.errorMessage.length > 0) {
        Text(this.errorMessage)
          .fontSize(13)
          .fontColor($r('app.color.error_text'))
          .width('100%')
          .padding(12)
          .backgroundColor($r('app.color.error_surface'))
          .borderRadius(12)
      }

      if (this.hiddenGames.length === 0) {
        Column({ space: 8 }) {
          Text('没有已隐藏的游戏')
            .fontSize(15)
            .fontWeight(FontWeight.Medium)
            .fontColor($r('app.color.text_secondary'))
          Text('在单游戏操作菜单中隐藏游戏后，可在此随时恢复显示。')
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
          ForEach(this.hiddenGames, (item: HiddenGameEntry) => {
            ListItem() {
              Row({ space: 12 }) {
                Column({ space: 3 }) {
                  Text(item.title)
                    .fontSize(15)
                    .fontWeight(FontWeight.Bold)
                    .fontColor($r('app.color.text_primary'))
                    .maxLines(2)
                    .textOverflow({ overflow: TextOverflow.Ellipsis })
                  Text(item.kind === 'recompiled' ? '已重编译' : '游戏镜像')
                    .fontSize(11)
                    .fontColor($r('app.color.text_tertiary'))
                }
                .layoutWeight(1)
                .alignItems(HorizontalAlign.Start)

                Button('恢复显示')
                  .height(38)
                  .padding({ left: 14, right: 14 })
                  .fontSize(12)
                  .fontWeight(FontWeight.Medium)
                  .fontColor($r('app.color.on_accent'))
                  .backgroundColor($r('app.color.accent'))
                  .borderRadius(999)
                  .onClick((): void => {
                    this.handleRestore(item);
                  })
              }
              .width('100%')
              .padding(14)
              .backgroundColor($r('app.color.surface'))
              .borderRadius(18)
              .border({ width: 1, color: $r('app.color.border') })
            }
          }, (item: HiddenGameEntry): string => item.path)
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
