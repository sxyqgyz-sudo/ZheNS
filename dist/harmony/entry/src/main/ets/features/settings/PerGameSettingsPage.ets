// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
import { fileUri } from '@kit.CoreFileKit';
import { SwitchArtwork } from '../../components/SwitchArtwork';
import {
  fetchGameDetails,
  GameDetailsResult,
  GameEntry,
  resetScopeSettings,
  ResetSettingsResult
} from '../../native/NativeBridge';
import { showConfirmDialog, showToastMessage } from '../../services/DialogService';
import { SchemaSettingsPage } from './SchemaSettingsPage';

type PerGameSegment = 'basic' | 'geek';

@Component
export struct PerGameSettingsPage {
  @Prop game: GameEntry = {
    id: '',
    path: '',
    title: '',
    titleId: '',
    version: '',
    kind: 'recompiled',
    state: 'ready',
    icon: '',
    recentRank: -1,
    addons: 0,
    hidden: false,
    sizeBytes: 0,
    sourcePath: '',
    activeJobId: 0
  };
  @Prop @Watch('onBackRequest') backRequestSerial: number = 0;
  onClose: () => void = (): void => {};

  @State private segment: PerGameSegment = 'basic';
  @State private overrideCount: number = 0;
  @State private reloadSerial: number = 0;
  @State private schemaInSubpage: boolean = false;
  @State private schemaBackSerial: number = 0;
  @State private patchStatusHint: string = '';
  private readonly scroller: Scroller = new Scroller();
  private alive: boolean = false;

  aboutToAppear(): void {
    this.alive = true;
    void this.loadPatchCapabilities();
  }

  aboutToDisappear(): void {
    this.alive = false;
  }

  private async loadPatchCapabilities(): Promise<void> {
    if (this.game.path.length === 0) {
      return;
    }
    const details: GameDetailsResult = await fetchGameDetails(this.game.path);
    if (!this.alive || !details.ok) {
      return;
    }
    if (details.supportsDynamicFps && details.supportsNativeRes) {
      this.patchStatusHint = '内置补丁支持：动态帧率 + 原生分辨率（热生效）';
    } else if (details.supportsDynamicFps) {
      this.patchStatusHint = '内置补丁支持：动态帧率（原生分辨率暂未收录）';
    } else if (details.supportsNativeRes) {
      this.patchStatusHint = '内置补丁支持：原生分辨率（动态帧率暂未收录）';
    } else {
      this.patchStatusHint = '当前游戏暂未收录内置动态帧率 / 原生分辨率补丁';
    }
  }

  private onBackRequest(): void {
    if (this.backRequestSerial <= 0) {
      return;
    }
    if (this.schemaInSubpage) {
      this.schemaBackSerial++;
      return;
    }
    this.onClose();
  }

  private iconUri(path: string): string {
    if (path.length === 0) {
      return '';
    }
    try {
      return fileUri.getUriFromPath(path);
    } catch (_err) {
      return '';
    }
  }

  private confirmResetAllOverrides(): void {
    showConfirmDialog(
      this.getUIContext(),
      '全部恢复跟随全局',
      `将清空《${this.game.title}》的全部 ${this.overrideCount} 项独立覆盖设置（.picks），恢复为全局设置。`,
      '确认恢复',
      (): void => {
        const res: ResetSettingsResult = resetScopeSettings(this.game.path);
        if (!res.ok) {
          showToastMessage(this.getUIContext(), res.message.length > 0 ? res.message : '恢复失败。');
          return;
        }
        this.overrideCount = 0;
        this.reloadSerial++;
        showToastMessage(this.getUIContext(), res.message.length > 0 ? res.message : '已全部恢复跟随全局。');
      },
      true
    );
  }

  build() {
    Column() {
      // 顶部导航栏与游戏信息卡
      Column({ space: 12 }) {
        Row({ space: 10 }) {
          Button('‹')
            .width(38)
            .height(38)
            .fontSize(24)
            .fontColor($r('app.color.accent'))
            .backgroundColor($r('app.color.surface'))
            .border({ width: '1px', color: $r('app.color.border') })
            .borderRadius(999)
            .accessibilityText('关闭单游戏设置')
            .onClick((): void => {
              if (this.schemaInSubpage) {
                this.schemaBackSerial++;
              } else {
                this.onClose();
              }
            })

          Text('单游戏设置')
            .fontSize(20)
            .fontWeight(FontWeight.Bold)
            .fontColor($r('app.color.text_primary'))
            .layoutWeight(1)

          if (this.overrideCount > 0) {
            Button('全部恢复跟随全局')
              .height(38)
              .padding({ left: 14, right: 14 })
              .fontSize(12)
              .fontWeight(FontWeight.Medium)
              .fontColor($r('app.color.destructive'))
              .backgroundColor($r('app.color.surface'))
              .border({ width: '1px', color: $r('app.color.border') })
              .borderRadius(19)
              .onClick((): void => this.confirmResetAllOverrides())
          }
        }
        .width('100%')
        .alignItems(VerticalAlign.Center)

        // 游戏封面、标题与已覆盖项计数
        Row({ space: 12 }) {
          if (this.iconUri(this.game.icon).length > 0) {
            Image(this.iconUri(this.game.icon))
              .width(52)
              .height(52)
              .borderRadius(14)
              .objectFit(ImageFit.Cover)
          } else {
            SwitchArtwork({ mode: 'cover', title: this.game.title, coverFontSize: 20 })
              .width(52)
              .height(52)
              .borderRadius(14)
              .clip(true)
          }

          Column({ space: 4 }) {
            Text(this.game.title)
              .fontSize(16)
              .fontWeight(FontWeight.Bold)
              .fontColor($r('app.color.text_primary'))
              .maxLines(1)
              .textOverflow({ overflow: TextOverflow.Ellipsis })
            Row({ space: 8 }) {
              Text(this.overrideCount > 0 ? `已独立覆盖 ${this.overrideCount} 项` : '全部跟随全局设置')
                .fontSize(12)
                .fontWeight(FontWeight.Medium)
                .fontColor(this.overrideCount > 0 ? $r('app.color.accent_text') : $r('app.color.text_tertiary'))
                .padding({ left: 8, right: 8, top: 2, bottom: 2 })
                .backgroundColor(this.overrideCount > 0 ? $r('app.color.accent_surface') : $r('app.color.surface_subtle'))
                .borderRadius(8)
              if (this.game.titleId.length > 0) {
                Text(this.game.titleId)
                  .fontSize(11)
                  .fontColor($r('app.color.text_tertiary'))
              }
            }
            if (this.patchStatusHint.length > 0) {
              Text(this.patchStatusHint)
                .fontSize(11)
                .fontColor($r('app.color.text_tertiary'))
                .maxLines(1)
                .textOverflow({ overflow: TextOverflow.Ellipsis })
            }
          }
          .layoutWeight(1)
          .alignItems(HorizontalAlign.Start)
        }
        .width('100%')
        .padding(12)
        .backgroundColor($r('app.color.surface'))
        .borderRadius(18)
        .border({ width: '1px', color: $r('app.color.border') })

        // 分段切换（Segmented Pill）：常用设置 / 极客设置
        Row({ space: 4 }) {
          Button('常用设置')
            .layoutWeight(1)
            .height(38)
            .fontSize(14)
            .fontWeight(this.segment === 'basic' ? FontWeight.Bold : FontWeight.Medium)
            .fontColor(this.segment === 'basic' ? $r('app.color.on_accent') : $r('app.color.text_secondary'))
            .backgroundColor(this.segment === 'basic' ? $r('app.color.accent') : Color.Transparent)
            .borderRadius(999)
            .onClick((): void => {
              if (this.segment !== 'basic') {
                this.segment = 'basic';
                this.schemaInSubpage = false;
                this.scroller.scrollEdge(Edge.Top);
              }
            })

          Button('极客设置')
            .layoutWeight(1)
            .height(38)
            .fontSize(14)
            .fontWeight(this.segment === 'geek' ? FontWeight.Bold : FontWeight.Medium)
            .fontColor(this.segment === 'geek' ? $r('app.color.on_accent') : $r('app.color.text_secondary'))
            .backgroundColor(this.segment === 'geek' ? $r('app.color.accent') : Color.Transparent)
            .borderRadius(999)
            .onClick((): void => {
              if (this.segment !== 'geek') {
                this.segment = 'geek';
                this.schemaInSubpage = false;
                this.scroller.scrollEdge(Edge.Top);
              }
            })
        }
        .width('100%')
        .padding(4)
        .backgroundColor($r('app.color.surface'))
        .borderRadius(999)
        .border({ width: '1px', color: $r('app.color.border') })
      }
      .width('100%')
      .padding({ left: 18, right: 18, top: 16, bottom: 10 })
      .constraintSize({ maxWidth: 720 })

      // 滚动设置体
      Scroll(this.scroller) {
        Column() {
          if (this.segment === 'basic') {
            SchemaSettingsPage({
              scope: this.game.path,
              categoryFilter: 'basic',
              title: '常用设置',
              reloadSerial: this.reloadSerial,
              backRequestSerial: this.schemaBackSerial,
              onSubpageStateChanged: (inSub: boolean): void => {
                if (this.schemaInSubpage !== inSub) {
                  setTimeout((): void => {
                    if (this.alive) {
                      this.schemaInSubpage = inSub;
                    }
                  }, 0);
                }
              },
              onChangedCountUpdate: (count: number): void => {
                if (this.overrideCount !== count) {
                  setTimeout((): void => {
                    if (this.alive) {
                      this.overrideCount = count;
                    }
                  }, 0);
                }
              }
            })
          } else {
            SchemaSettingsPage({
              scope: this.game.path,
              categoryFilter: 'geek',
              title: '极客设置',
              reloadSerial: this.reloadSerial,
              backRequestSerial: this.schemaBackSerial,
              onSubpageStateChanged: (inSub: boolean): void => {
                if (this.schemaInSubpage !== inSub) {
                  setTimeout((): void => {
                    if (this.alive) {
                      this.schemaInSubpage = inSub;
                    }
                  }, 0);
                }
              },
              onChangedCountUpdate: (count: number): void => {
                if (this.overrideCount !== count) {
                  setTimeout((): void => {
                    if (this.alive) {
                      this.overrideCount = count;
                    }
                  }, 0);
                }
              }
            })
          }
        }
        .width('100%')
        .padding({ left: 18, right: 18, top: 4, bottom: 32 })
        .constraintSize({ maxWidth: 720 })
      }
      .layoutWeight(1)
      .width('100%')
      .align(Alignment.Top)
      .edgeEffect(EdgeEffect.Spring, { alwaysEnabled: true })
    }
    .width('100%')
    .height('100%')
    .alignItems(HorizontalAlign.Center)
    .backgroundColor($r('app.color.page_background'))
  }
}
