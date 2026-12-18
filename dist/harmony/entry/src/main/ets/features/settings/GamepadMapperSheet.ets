// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
import {
  ConnectedGamepadEntry,
  fetchConnectedGamepads,
  GamepadMappingPressResult,
  ListConnectedGamepadsResult,
  pollGamepadMappingListen,
  startGamepadMappingListen,
  stopGamepadMappingListen
} from '../../native/NativeBridge';
import { showToastMessage } from '../../services/DialogService';

interface PhysicalControlSpec {
  key: string;
  label: string;
  defaultTarget: string;
}

interface SwitchTargetOption {
  code: string;
  label: string;
}

const PHYSICAL_CONTROLS: PhysicalControlSpec[] = [
  { key: 'south', label: '底部动作键 (South / A·×)', defaultTarget: 'B' },
  { key: 'east', label: '右侧动作键 (East / B·○)', defaultTarget: 'A' },
  { key: 'west', label: '左侧动作键 (West / X·□)', defaultTarget: 'Y' },
  { key: 'north', label: '顶部动作键 (North / Y·△)', defaultTarget: 'X' },
  { key: 'lb', label: '左肩键 (LB / L1)', defaultTarget: 'L' },
  { key: 'rb', label: '右肩键 (RB / R1)', defaultTarget: 'R' },
  { key: 'lt', label: '左扳机 (LT / L2)', defaultTarget: 'ZL' },
  { key: 'rt', label: '右扳机 (RT / R2)', defaultTarget: 'ZR' },
  { key: 'ls', label: '左摇杆按下 (LS / L3)', defaultTarget: 'L3' },
  { key: 'rs', label: '右摇杆按下 (RS / R3)', defaultTarget: 'R3' },
  { key: 'back', label: '视图/分享键 (Back / −)', defaultTarget: 'Minus' },
  { key: 'start', label: '菜单/开始键 (Start / +)', defaultTarget: 'Plus' },
  { key: 'up', label: '十字键 上 (D-Pad Up)', defaultTarget: 'Up' },
  { key: 'down', label: '十字键 下 (D-Pad Down)', defaultTarget: 'Down' },
  { key: 'left', label: '十字键 左 (D-Pad Left)', defaultTarget: 'Left' },
  { key: 'right', label: '十字键 右 (D-Pad Right)', defaultTarget: 'Right' }
];

const SWITCH_TARGETS: SwitchTargetOption[] = [
  { code: 'A', label: 'Switch A' },
  { code: 'B', label: 'Switch B' },
  { code: 'X', label: 'Switch X' },
  { code: 'Y', label: 'Switch Y' },
  { code: 'L', label: 'L' },
  { code: 'R', label: 'R' },
  { code: 'ZL', label: 'ZL' },
  { code: 'ZR', label: 'ZR' },
  { code: 'L3', label: 'L3' },
  { code: 'R3', label: 'R3' },
  { code: 'Plus', label: '+ (Plus)' },
  { code: 'Minus', label: '− (Minus)' },
  { code: 'Up', label: '十字上' },
  { code: 'Down', label: '十字下' },
  { code: 'Left', label: '十字左' },
  { code: 'Right', label: '十字右' },
  { code: 'None', label: '禁用 (None)' }
];

@Component
export struct GamepadMapperSheet {
  @Prop settingKey: string = 'gamepad_map';
  @Prop title: string = '手柄按键映射';
  @Prop currentRaw: string = '';
  @Prop isGameScope: boolean = false;
  onSave: (newValue: string | null) => void = (_newValue: string | null): void => {};
  onClose: () => void = (): void => {};

  @State private gamepads: ConnectedGamepadEntry[] = [];
  @State private mappingTable: Record<string, string> = {};
  @State private activePhysicalKey: string = '';
  @State private listeningTargetSwitchBtn: string = '';
  @State private deviceDraft: string = '';
  @State private showRawPreview: boolean = false;

  private alive: boolean = false;
  private listenPollTimer: number | undefined = undefined;

  aboutToAppear(): void {
    this.alive = true;
    this.refreshConnectedGamepads();
    if (this.isDevicePickerMode()) {
      this.deviceDraft = this.currentRaw.trim();
    } else {
      this.mappingTable = this.parseMapString(this.currentRaw);
    }
  }

  aboutToDisappear(): void {
    this.alive = false;
    this.stopHardwareListen();
  }

  private isDevicePickerMode(): boolean {
    return this.settingKey.endsWith('_device');
  }

  private refreshConnectedGamepads(): void {
    const res: ListConnectedGamepadsResult = fetchConnectedGamepads();
    this.gamepads = res.ok ? res.gamepads : [];
  }

  private parseMapString(raw: string): Record<string, string> {
    const table: Record<string, string> = {};
    for (let i: number = 0; i < PHYSICAL_CONTROLS.length; i++) {
      const spec: PhysicalControlSpec = PHYSICAL_CONTROLS[i];
      table[spec.key] = spec.defaultTarget;
    }
    const trimmed: string = raw.trim();
    if (trimmed.length === 0) {
      return table;
    }
    const tokens: string[] = trimmed.split(/[\s,]+/);
    for (let i: number = 0; i < tokens.length; i++) {
      const tok: string = tokens[i].trim();
      const colonIdx: number = tok.indexOf(':');
      if (colonIdx <= 0 || colonIdx + 1 >= tok.length) {
        continue;
      }
      const ctrlKey: string = tok.substring(0, colonIdx).toLowerCase();
      const btnRaw: string = tok.substring(colonIdx + 1);
      const matchedTarget: string = this.normalizeSwitchTarget(btnRaw);
      if (this.isKnownPhysicalKey(ctrlKey) && matchedTarget.length > 0) {
        table[ctrlKey] = matchedTarget;
      }
    }
    return table;
  }

  private isKnownPhysicalKey(key: string): boolean {
    for (let i: number = 0; i < PHYSICAL_CONTROLS.length; i++) {
      if (PHYSICAL_CONTROLS[i].key === key) {
        return true;
      }
    }
    return false;
  }

  private normalizeSwitchTarget(raw: string): string {
    const lower: string = raw.trim().toLowerCase();
    for (let i: number = 0; i < SWITCH_TARGETS.length; i++) {
      if (SWITCH_TARGETS[i].code.toLowerCase() === lower) {
        return SWITCH_TARGETS[i].code;
      }
    }
    return '';
  }

  private setPhysicalMapping(physKey: string, switchCode: string): void {
    const next: Record<string, string> = {};
    for (let i: number = 0; i < PHYSICAL_CONTROLS.length; i++) {
      const k: string = PHYSICAL_CONTROLS[i].key;
      next[k] = k === physKey ? switchCode : (this.mappingTable[k] ?? PHYSICAL_CONTROLS[i].defaultTarget);
    }
    this.mappingTable = next;
  }

  private applyPresetNintendoDefault(): void {
    const next: Record<string, string> = {};
    for (let i: number = 0; i < PHYSICAL_CONTROLS.length; i++) {
      next[PHYSICAL_CONTROLS[i].key] = PHYSICAL_CONTROLS[i].defaultTarget;
    }
    this.mappingTable = next;
  }

  private applyPresetXboxLabels(): void {
    const next: Record<string, string> = {};
    for (let i: number = 0; i < PHYSICAL_CONTROLS.length; i++) {
      next[PHYSICAL_CONTROLS[i].key] = PHYSICAL_CONTROLS[i].defaultTarget;
    }
    next['south'] = 'A';
    next['east'] = 'B';
    next['west'] = 'X';
    next['north'] = 'Y';
    this.mappingTable = next;
  }

  private encodeMapString(): string {
    const pairs: string[] = [];
    for (let i: number = 0; i < PHYSICAL_CONTROLS.length; i++) {
      const spec: PhysicalControlSpec = PHYSICAL_CONTROLS[i];
      const target: string = this.mappingTable[spec.key] ?? spec.defaultTarget;
      if (target !== spec.defaultTarget) {
        pairs.push(`${spec.key}:${target}`);
      }
    }
    return pairs.join(' ');
  }

  private startHardwareListenForSwitchButton(switchCode: string): void {
    if (this.gamepads.length === 0) {
      showToastMessage(this.getUIContext(), '当前未检测到已连接的实体手柄，请直接点击下方列表选择映射');
      return;
    }
    this.stopHardwareListen();
    this.listeningTargetSwitchBtn = switchCode;
    startGamepadMappingListen(-1);
    this.listenPollTimer = setInterval((): void => {
      if (!this.alive || this.listeningTargetSwitchBtn.length === 0) {
        this.stopHardwareListen();
        return;
      }
      const res: GamepadMappingPressResult = pollGamepadMappingListen();
      if (res.ok && res.pressedControl >= 0 && res.controlKey.length > 0) {
        const physKey: string = res.controlKey.toLowerCase();
        const targetBtn: string = this.listeningTargetSwitchBtn;
        this.stopHardwareListen();
        if (this.isKnownPhysicalKey(physKey)) {
          this.setPhysicalMapping(physKey, targetBtn);
          this.activePhysicalKey = physKey;
          showToastMessage(this.getUIContext(), `已将手柄「${res.controlLabel || physKey}」映射为 ${targetBtn}`);
        }
      } else if (!res.listening) {
        this.stopHardwareListen();
      }
    }, 80);
  }

  private stopHardwareListen(): void {
    if (this.listenPollTimer !== undefined) {
      clearInterval(this.listenPollTimer);
      this.listenPollTimer = undefined;
    }
    if (this.listeningTargetSwitchBtn.length > 0) {
      this.listeningTargetSwitchBtn = '';
      stopGamepadMappingListen();
    }
  }

  private targetBadgeLabel(code: string): string {
    for (let i: number = 0; i < SWITCH_TARGETS.length; i++) {
      if (SWITCH_TARGETS[i].code === code) {
        return SWITCH_TARGETS[i].label;
      }
    }
    return code;
  }

  @Builder
  private ConnectedControllersBanner() {
    Row({ space: 8 }) {
      Column({ space: 2 }) {
        Text(this.gamepads.length > 0
          ? `已连接 ${this.gamepads.length} 个实体控制器`
          : '未检测到实体手柄（仍可离线预设按键映射）')
          .fontSize(13)
          .fontWeight(FontWeight.Medium)
          .fontColor(this.gamepads.length > 0 ? $r('app.color.accent_text') : $r('app.color.text_secondary'))
        if (this.gamepads.length > 0) {
          Text(this.gamepads[0].name)
            .fontSize(11)
            .fontColor($r('app.color.text_tertiary'))
            .maxLines(1)
            .textOverflow({ overflow: TextOverflow.Ellipsis })
        }
      }
      .layoutWeight(1)
      .alignItems(HorizontalAlign.Start)

      Button('刷新手柄')
        .height(28)
        .padding({ left: 10, right: 10 })
        .fontSize(12)
        .fontColor($r('app.color.text_secondary'))
        .backgroundColor($r('app.color.surface'))
        .border({ width: 1, color: $r('app.color.border') })
        .borderRadius(999)
        .onClick((): void => {
          this.refreshConnectedGamepads();
        })
    }
    .width('100%')
    .padding({ left: 12, right: 12, top: 10, bottom: 10 })
    .backgroundColor($r('app.color.surface_subtle'))
    .borderRadius(14)
  }

  @Builder
  private DevicePickerBody() {
    Scroll() {
      Column({ space: 10 }) {
        this.ConnectedControllersBanner()

        // 自动分配默认项
        Row({ space: 10 }) {
          Column({ space: 2 }) {
            Text('自动分配（按接入顺序）')
              .fontSize(15)
              .fontWeight(this.deviceDraft.length === 0 ? FontWeight.Bold : FontWeight.Medium)
              .fontColor(this.deviceDraft.length === 0 ? $r('app.color.accent_text') : $r('app.color.text_primary'))
            Text('默认留空，自动绑定下一个连接的蓝牙或有线手柄')
              .fontSize(12)
              .fontColor($r('app.color.text_tertiary'))
          }
          .layoutWeight(1)
          .alignItems(HorizontalAlign.Start)

          if (this.deviceDraft.length === 0) {
            Text('✓').fontSize(18).fontWeight(FontWeight.Bold).fontColor($r('app.color.accent'))
          }
        }
        .width('100%')
        .padding(14)
        .backgroundColor(this.deviceDraft.length === 0 ? $r('app.color.accent_surface') : $r('app.color.surface_subtle'))
        .borderRadius(14)
        .onClick((): void => {
          this.deviceDraft = '';
        })

        ForEach(this.gamepads, (pad: ConnectedGamepadEntry) => {
          Row({ space: 10 }) {
            Column({ space: 2 }) {
              Text(pad.name)
                .fontSize(15)
                .fontWeight(this.deviceDraft === pad.deviceKey ? FontWeight.Bold : FontWeight.Medium)
                .fontColor(this.deviceDraft === pad.deviceKey ? $r('app.color.accent_text') : $r('app.color.text_primary'))
              Text(`设备标识：${pad.deviceKey}${pad.playerSlot >= 0 ? ` · 当前 P${pad.playerSlot + 1}` : ''}`)
                .fontSize(11)
                .fontColor($r('app.color.text_tertiary'))
                .maxLines(1)
                .textOverflow({ overflow: TextOverflow.Ellipsis })
            }
            .layoutWeight(1)
            .alignItems(HorizontalAlign.Start)

            if (this.deviceDraft === pad.deviceKey) {
              Text('✓').fontSize(18).fontWeight(FontWeight.Bold).fontColor($r('app.color.accent'))
            }
          }
          .width('100%')
          .padding(14)
          .backgroundColor(this.deviceDraft === pad.deviceKey ? $r('app.color.accent_surface') : $r('app.color.surface_subtle'))
          .borderRadius(14)
          .onClick((): void => {
            this.deviceDraft = pad.deviceKey;
          })
        }, (pad: ConnectedGamepadEntry): string => `${pad.deviceKey}_${this.deviceDraft === pad.deviceKey ? 1 : 0}`)

        Column({ space: 6 }) {
          Text('手动指定 SDL GUID（高级可选）')
            .fontSize(12)
            .fontColor($r('app.color.text_tertiary'))
            .width('100%')
          TextInput({ text: this.deviceDraft, placeholder: '留空为自动分配，或输入 32 位 GUID（同名第二支加 /2）' })
            .width('100%')
            .height(42)
            .fontSize(13)
            .backgroundColor($r('app.color.surface_subtle'))
            .borderRadius(12)
            .onChange((val: string): void => {
              this.deviceDraft = val.trim();
            })
        }
        .width('100%')
        .padding({ top: 4 })
      }
      .width('100%')
      .padding({ bottom: 12 })
    }
    .layoutWeight(1)
    .scrollBar(BarState.Auto)
  }

  @Builder
  private ButtonMapperBody() {
    Scroll() {
      Column({ space: 12 }) {
        this.ConnectedControllersBanner()

        // 快捷预设与实体按键侦测
        Row({ space: 8 }) {
          Button('任天堂标准布局')
            .layoutWeight(1)
            .height(34)
            .fontSize(12)
            .fontColor($r('app.color.text_primary'))
            .backgroundColor($r('app.color.surface_subtle'))
            .borderRadius(999)
            .onClick((): void => {
              this.applyPresetNintendoDefault();
            })
          Button('互换 A/B 与 X/Y')
            .layoutWeight(1)
            .height(34)
            .fontSize(12)
            .fontColor($r('app.color.text_primary'))
            .backgroundColor($r('app.color.surface_subtle'))
            .borderRadius(999)
            .onClick((): void => {
              this.applyPresetXboxLabels();
            })
        }
        .width('100%')

        if (this.gamepads.length > 0) {
          Column({ space: 6 }) {
            Text(this.listeningTargetSwitchBtn.length > 0
              ? `请按下实体手柄上的任意按键以绑定至「${this.listeningTargetSwitchBtn}」…`
              : '按键侦测：点击下方目标 Switch 键后按下手柄实体键即可自动绑定')
              .fontSize(12)
              .fontColor(this.listeningTargetSwitchBtn.length > 0 ? $r('app.color.accent_text') : $r('app.color.text_tertiary'))
              .width('100%')
            Flex({ wrap: FlexWrap.Wrap, justifyContent: FlexAlign.Start }) {
              ForEach(SWITCH_TARGETS, (opt: SwitchTargetOption) => {
                if (opt.code !== 'None') {
                  Button(this.listeningTargetSwitchBtn === opt.code ? `等待按键 → ${opt.code}` : opt.code)
                    .height(28)
                    .padding({ left: 10, right: 10 })
                    .fontSize(11)
                    .fontColor(this.listeningTargetSwitchBtn === opt.code ? $r('app.color.on_accent') : $r('app.color.text_secondary'))
                    .backgroundColor(this.listeningTargetSwitchBtn === opt.code ? $r('app.color.accent') : $r('app.color.surface_subtle'))
                    .borderRadius(999)
                    .margin({ right: 5, bottom: 5 })
                    .onClick((): void => {
                      if (this.listeningTargetSwitchBtn === opt.code) {
                        this.stopHardwareListen();
                      } else {
                        this.startHardwareListenForSwitchButton(opt.code);
                      }
                    })
                }
              }, (opt: SwitchTargetOption): string => `listen_${opt.code}_${this.listeningTargetSwitchBtn === opt.code ? 1 : 0}`)
            }
            .width('100%')
          }
          .width('100%')
          .padding(12)
          .backgroundColor($r('app.color.surface_subtle'))
          .borderRadius(14)
        }

        // 16 个物理按键可视化映射列表
        Column({ space: 8 }) {
          ForEach(PHYSICAL_CONTROLS, (spec: PhysicalControlSpec) => {
            Column({ space: 8 }) {
              Row({ space: 8 }) {
                Column({ space: 2 }) {
                  Text(spec.label)
                    .fontSize(14)
                    .fontWeight(FontWeight.Medium)
                    .fontColor($r('app.color.text_primary'))
                  Text((this.mappingTable[spec.key] ?? spec.defaultTarget) !== spec.defaultTarget
                    ? `默认：${spec.defaultTarget}（已自定义）`
                    : `默认：${spec.defaultTarget}`)
                    .fontSize(11)
                    .fontColor((this.mappingTable[spec.key] ?? spec.defaultTarget) !== spec.defaultTarget
                      ? $r('app.color.accent_text')
                      : $r('app.color.text_tertiary'))
                }
                .layoutWeight(1)
                .alignItems(HorizontalAlign.Start)

                Button(this.targetBadgeLabel(this.mappingTable[spec.key] ?? spec.defaultTarget))
                  .height(30)
                  .padding({ left: 12, right: 12 })
                  .fontSize(12)
                  .fontWeight(FontWeight.Bold)
                  .fontColor((this.mappingTable[spec.key] ?? spec.defaultTarget) !== spec.defaultTarget
                    ? $r('app.color.on_accent')
                    : $r('app.color.accent_text'))
                  .backgroundColor((this.mappingTable[spec.key] ?? spec.defaultTarget) !== spec.defaultTarget
                    ? $r('app.color.accent')
                    : $r('app.color.accent_surface'))
                  .borderRadius(999)
                  .onClick((): void => {
                    this.activePhysicalKey = this.activePhysicalKey === spec.key ? '' : spec.key;
                  })
              }
              .width('100%')
              .onClick((): void => {
                this.activePhysicalKey = this.activePhysicalKey === spec.key ? '' : spec.key;
              })

              if (this.activePhysicalKey === spec.key) {
                Flex({ wrap: FlexWrap.Wrap, justifyContent: FlexAlign.Start }) {
                  ForEach(SWITCH_TARGETS, (targetOpt: SwitchTargetOption) => {
                    Button(targetOpt.label)
                      .height(28)
                      .padding({ left: 10, right: 10 })
                      .fontSize(11)
                      .fontColor((this.mappingTable[spec.key] ?? spec.defaultTarget) === targetOpt.code
                        ? $r('app.color.on_accent')
                        : $r('app.color.text_secondary'))
                      .backgroundColor((this.mappingTable[spec.key] ?? spec.defaultTarget) === targetOpt.code
                        ? $r('app.color.accent')
                        : $r('app.color.surface'))
                      .border({ width: 1, color: $r('app.color.border') })
                      .borderRadius(999)
                      .margin({ right: 5, bottom: 5 })
                      .onClick((): void => {
                        this.setPhysicalMapping(spec.key, targetOpt.code);
                        this.activePhysicalKey = '';
                      })
                  }, (targetOpt: SwitchTargetOption): string => `${spec.key}_opt_${targetOpt.code}_${(this.mappingTable[spec.key] ?? spec.defaultTarget) === targetOpt.code ? 1 : 0}`)
                }
                .width('100%')
                .padding({ top: 4 })
              }
            }
            .width('100%')
            .padding({ left: 12, right: 12, top: 10, bottom: 10 })
            .backgroundColor($r('app.color.surface_subtle'))
            .borderRadius(14)
          }, (spec: PhysicalControlSpec): string => `${spec.key}_${this.mappingTable[spec.key] ?? spec.defaultTarget}_${this.activePhysicalKey === spec.key ? 1 : 0}`)
        }
        .width('100%')

        Row() {
          Button(this.showRawPreview ? '收起配置串预览' : '查看底层配置串')
            .height(28)
            .fontSize(11)
            .fontColor($r('app.color.text_tertiary'))
            .backgroundColor(Color.Transparent)
            .onClick((): void => {
              this.showRawPreview = !this.showRawPreview;
            })
        }
        .width('100%')

        if (this.showRawPreview) {
          Text(this.encodeMapString().length > 0 ? this.encodeMapString() : '（全部保持默认映射，底层配置串为空）')
            .fontSize(12)
            .fontColor($r('app.color.text_secondary'))
            .width('100%')
            .padding(10)
            .backgroundColor($r('app.color.surface_subtle'))
            .borderRadius(10)
        }
      }
      .width('100%')
      .padding({ bottom: 12 })
    }
    .layoutWeight(1)
    .scrollBar(BarState.Auto)
  }

  build() {
    Column({ space: 12 }) {
      Row({ space: 10 }) {
        Column({ space: 2 }) {
          Text(this.title)
            .fontSize(18)
            .fontWeight(FontWeight.Bold)
            .fontColor($r('app.color.text_primary'))
          Text(this.settingKey)
            .fontSize(11)
            .fontColor($r('app.color.text_tertiary'))
        }
        .layoutWeight(1)
        .alignItems(HorizontalAlign.Start)

        Button('关闭')
          .height(32)
          .padding({ left: 12, right: 12 })
          .fontSize(13)
          .fontColor($r('app.color.text_secondary'))
          .backgroundColor($r('app.color.surface_subtle'))
          .borderRadius(999)
          .onClick((): void => {
            this.stopHardwareListen();
            this.onClose();
          })
      }
      .width('100%')

      if (this.isDevicePickerMode()) {
        this.DevicePickerBody()
      } else {
        this.ButtonMapperBody()
      }

      Row({ space: 10 }) {
        Button(this.isGameScope ? '恢复跟随全局' : '恢复默认')
          .layoutWeight(1)
          .height(44)
          .fontSize(14)
          .fontColor($r('app.color.text_secondary'))
          .backgroundColor($r('app.color.surface_subtle'))
          .borderRadius(999)
          .onClick((): void => {
            this.stopHardwareListen();
            this.onSave(null);
          })

        Button('保存映射')
          .layoutWeight(1)
          .height(44)
          .fontSize(15)
          .fontWeight(FontWeight.Bold)
          .fontColor($r('app.color.on_accent'))
          .backgroundColor($r('app.color.accent'))
          .borderRadius(999)
          .onClick((): void => {
            this.stopHardwareListen();
            if (this.isDevicePickerMode()) {
              this.onSave(this.deviceDraft.length > 0 ? this.deviceDraft : null);
            } else {
              const encoded: string = this.encodeMapString();
              this.onSave(encoded.length > 0 ? encoded : null);
            }
          })
      }
      .width('100%')
    }
    .width('100%')
    .height('100%')
    .padding({ left: 20, right: 20, top: 16, bottom: 20 })
    .backgroundColor($r('app.color.surface'))
  }
}
