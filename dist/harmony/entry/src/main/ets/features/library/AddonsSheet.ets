// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
import { common } from '@kit.AbilityKit';
import {
  GameAddonEntry,
  GameCheatEntry,
  GameModEntry,
  SimpleActionResult,
  toggleGameAddon,
  toggleGameCheat,
  toggleGameMod
} from '../../native/NativeBridge';
import { showToastMessage } from '../../services/DialogService';
import {
  FileActionOutcome,
  pickAndImportCheat,
  pickAndImportMod
} from '../../services/FilePickerService';

@Component
export struct AddonsSheet {
  @Prop gamePath: string = '';
  @Prop gameTitle: string = '';
  @Prop addons: GameAddonEntry[] = [];
  @Prop mods: GameModEntry[] = [];
  @Prop cheats: GameCheatEntry[] = [];
  onBack: () => void = (): void => {};
  onReloadDetails: () => void = (): void => {};

  @State private busy: boolean = false;

  private handleAddonToggle(item: GameAddonEntry, enabled: boolean): void {
    if (item.enabled === enabled) {
      return;
    }
    const res: SimpleActionResult = toggleGameAddon(this.gamePath, item.entry, enabled);
    if (!res.ok) {
      showToastMessage(this.getUIContext(), res.message.length > 0 ? res.message : '切换失败');
    }
    this.onReloadDetails();
  }

  private handleModToggle(item: GameModEntry, enabled: boolean): void {
    if (item.enabled === enabled) {
      return;
    }
    const res: SimpleActionResult = toggleGameMod(this.gamePath, item.name, enabled);
    if (!res.ok) {
      showToastMessage(this.getUIContext(), res.message.length > 0 ? res.message : '切换失败');
    }
    this.onReloadDetails();
  }

  private handleCheatToggle(item: GameCheatEntry, enabled: boolean): void {
    if (item.enabled === enabled) {
      return;
    }
    const res: SimpleActionResult = toggleGameCheat(this.gamePath, item.name, enabled);
    if (!res.ok) {
      showToastMessage(this.getUIContext(), res.message.length > 0 ? res.message : '切换失败');
    }
    this.onReloadDetails();
  }

  private async handleImportMod(): Promise<void> {
    if (this.busy) {
      return;
    }
    this.busy = true;
    try {
      const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
      const outcome: FileActionOutcome = await pickAndImportMod(context, this.gamePath);
      if (!outcome.cancelled) {
        showToastMessage(this.getUIContext(), outcome.message);
        if (outcome.ok) {
          this.onReloadDetails();
        }
      }
    } finally {
      this.busy = false;
    }
  }

  private async handleImportCheat(): Promise<void> {
    if (this.busy) {
      return;
    }
    this.busy = true;
    try {
      const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
      const outcome: FileActionOutcome = await pickAndImportCheat(context, this.gamePath);
      if (!outcome.cancelled) {
        showToastMessage(this.getUIContext(), outcome.message);
        if (outcome.ok) {
          this.onReloadDetails();
        }
      }
    } finally {
      this.busy = false;
    }
  }

  @Builder
  private sectionTitle(title: string) {
    Text(title)
      .fontSize(13)
      .fontWeight(FontWeight.Bold)
      .fontColor($r('app.color.text_tertiary'))
      .width('100%')
      .padding({ left: 4, top: 4 })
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
          Text('附加内容')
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

      Scroll() {
        Column({ space: 12 }) {
          // 更新与 DLC
          this.sectionTitle('更新与 DLC')
          Column() {
            if (this.addons.length === 0) {
              Text('未检测到更新或 DLC，开关调整后需要重新编译生效。')
                .fontSize(13)
                .fontColor($r('app.color.text_tertiary'))
                .padding(14)
                .width('100%')
            } else {
              ForEach(this.addons, (item: GameAddonEntry, index: number) => {
                Column() {
                  if (index > 0) {
                    Divider().color($r('app.color.border')).margin({ left: 14, right: 14 })
                  }
                  Row({ space: 10 }) {
                    Column({ space: 3 }) {
                      Text(item.shown.length > 0 ? item.shown : item.name)
                        .fontSize(14)
                        .fontWeight(FontWeight.Medium)
                        .fontColor($r('app.color.text_primary'))
                        .maxLines(2)
                        .textOverflow({ overflow: TextOverflow.Ellipsis })
                      Text(item.kind === 'update' ? '游戏更新' : 'DLC 扩展包')
                        .fontSize(11)
                        .fontColor($r('app.color.text_tertiary'))
                    }
                    .layoutWeight(1)
                    .alignItems(HorizontalAlign.Start)

                    Toggle({ type: ToggleType.Switch, isOn: item.enabled })
                      .selectedColor($r('app.color.accent'))
                      .onChange((isOn: boolean): void => {
                        this.handleAddonToggle(item, isOn);
                      })
                  }
                  .width('100%')
                  .padding({ left: 14, right: 14, top: 10, bottom: 10 })
                }
              }, (item: GameAddonEntry): string => `addon:${item.entry}:${item.enabled}`)
            }
          }
          .width('100%')
          .backgroundColor($r('app.color.surface'))
          .borderRadius(18)
          .border({ width: 1, color: $r('app.color.border') })

          // Mod
          this.sectionTitle('Mod 模组')
          Column() {
            if (this.mods.length === 0) {
              Text('尚未安装 Mod，支持导入 .zip 模组包或 .pchtxt/.ips 补丁（ExeFS 补丁需重新编译生效）。')
                .fontSize(13)
                .fontColor($r('app.color.text_tertiary'))
                .padding(14)
                .width('100%')
            } else {
              ForEach(this.mods, (item: GameModEntry, index: number) => {
                Column() {
                  if (index > 0) {
                    Divider().color($r('app.color.border')).margin({ left: 14, right: 14 })
                  }
                  Row({ space: 10 }) {
                    Text(item.name)
                      .fontSize(14)
                      .fontWeight(FontWeight.Medium)
                      .fontColor($r('app.color.text_primary'))
                      .maxLines(2)
                      .textOverflow({ overflow: TextOverflow.Ellipsis })
                      .layoutWeight(1)

                    Toggle({ type: ToggleType.Switch, isOn: item.enabled })
                      .selectedColor($r('app.color.accent'))
                      .onChange((isOn: boolean): void => {
                        this.handleModToggle(item, isOn);
                      })
                  }
                  .width('100%')
                  .padding({ left: 14, right: 14, top: 10, bottom: 10 })
                }
              }, (item: GameModEntry): string => `mod:${item.name}:${item.enabled}`)
            }
          }
          .width('100%')
          .backgroundColor($r('app.color.surface'))
          .borderRadius(18)
          .border({ width: 1, color: $r('app.color.border') })

          // 金手指
          this.sectionTitle('金手指')
          Column() {
            if (this.cheats.length === 0) {
              Text('尚未安装金手指，支持导入 .txt 金手指文件（.pchtxt 补丁将自动归入 Mod 模组）。')
                .fontSize(13)
                .fontColor($r('app.color.text_tertiary'))
                .padding(14)
                .width('100%')
            } else {
              ForEach(this.cheats, (item: GameCheatEntry, index: number) => {
                Column() {
                  if (index > 0) {
                    Divider().color($r('app.color.border')).margin({ left: 14, right: 14 })
                  }
                  Row({ space: 10 }) {
                    Text(item.name)
                      .fontSize(14)
                      .fontWeight(FontWeight.Medium)
                      .fontColor($r('app.color.text_primary'))
                      .maxLines(2)
                      .textOverflow({ overflow: TextOverflow.Ellipsis })
                      .layoutWeight(1)

                    Toggle({ type: ToggleType.Switch, isOn: item.enabled })
                      .selectedColor($r('app.color.accent'))
                      .onChange((isOn: boolean): void => {
                        this.handleCheatToggle(item, isOn);
                      })
                  }
                  .width('100%')
                  .padding({ left: 14, right: 14, top: 10, bottom: 10 })
                }
              }, (item: GameCheatEntry): string => `cheat:${item.name}:${item.enabled}`)
            }
          }
          .width('100%')
          .backgroundColor($r('app.color.surface'))
          .borderRadius(18)
          .border({ width: 1, color: $r('app.color.border') })
        }
        .width('100%')
        .padding({ bottom: 12 })
      }
      .width('100%')
      .layoutWeight(1)
      .scrollBar(BarState.Auto)
      .edgeEffect(EdgeEffect.Spring)

      Row({ space: 10 }) {
        Button(this.busy ? '处理中…' : '导入 Mod/补丁')
          .layoutWeight(1)
          .height(42)
          .fontSize(13)
          .fontWeight(FontWeight.Medium)
          .fontColor($r('app.color.on_accent'))
          .backgroundColor($r('app.color.accent'))
          .borderRadius(999)
          .enabled(!this.busy)
          .onClick((): void => {
            void this.handleImportMod();
          })

        Button(this.busy ? '处理中…' : '导入金手指')
          .layoutWeight(1)
          .height(42)
          .fontSize(13)
          .fontWeight(FontWeight.Medium)
          .fontColor($r('app.color.text_primary'))
          .backgroundColor($r('app.color.surface'))
          .border({ width: 1, color: $r('app.color.border') })
          .borderRadius(999)
          .enabled(!this.busy)
          .onClick((): void => {
            void this.handleImportCheat();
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
