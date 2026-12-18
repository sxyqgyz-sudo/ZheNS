// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
import {
  controlVpadLiveEdit,
  readVpadLayoutConfig,
  reloadGameSettings,
  resetVpadLayoutConfig,
  VpadControlItem,
  VpadEditStateResult,
  VpadLayoutConfigResult,
  VpadLayoutWriteItem,
  VpadLayoutWritePayload,
  writeVpadLayoutConfig
} from '../../native/NativeBridge';
import { showConfirmDialog, showToastMessage } from '../../services/DialogService';
import { fallbackGlassBlurStyle } from '../../theme/LiquidGlass';

@Component
export struct VpadLayoutOverlay {
  @Prop liveInGame: boolean = false;
  @Prop scope: string = 'global';
  @Prop topSafeInsetVp: number = 8;
  onExit: () => void = (): void => {};
  onSaved: () => void = (): void => {};

  @State private controls: VpadControlItem[] = [];
  @State private selectedIndex: number = -1;
  @State private selectedName: string = '';
  @State private selectedSize: number = 100;
  @State private snapToGrid: boolean = false;
  @State private globalScale: number = 50;
  @State private globalOpacity: number = 50;
  @State private showAllChips: boolean = false;
  @State private toolbarAtBottom: boolean = false;
  @State private canvasWidthVp: number = 320;
  @State private canvasHeightVp: number = 180;

  private alive: boolean = false;
  private livePollTimer: number | undefined = undefined;
  private dragStartX: number = 0;
  private dragStartY: number = 0;

  aboutToAppear(): void {
    this.alive = true;
    if (this.liveInGame) {
      this.syncFromLiveNative('state', -1, 0);
      this.livePollTimer = setInterval((): void => {
        if (this.alive && this.liveInGame) {
          this.syncFromLiveNative('state', -1, 0);
        }
      }, 220);
    } else {
      this.loadOfflineConfig();
    }
  }

  aboutToDisappear(): void {
    this.alive = false;
    if (this.livePollTimer !== undefined) {
      clearInterval(this.livePollTimer);
      this.livePollTimer = undefined;
    }
  }

  private syncFromLiveNative(
    action: 'state' | 'enter' | 'exit' | 'select' | 'stepSize' | 'setSize' | 'setShown' | 'setSnap' | 'reset',
    controlIndex: number,
    value: number
  ): void {
    const state: VpadEditStateResult = controlVpadLiveEdit(action, controlIndex, value);
    if (!state.ok) {
      return;
    }
    this.controls = state.controls;
    this.selectedIndex = state.selected;
    this.selectedName = state.selectedName;
    this.selectedSize = state.selectedSize > 0 ? state.selectedSize : 100;
    this.snapToGrid = state.snapToGrid;
    if (!state.active && action !== 'enter') {
      this.onExit();
    }
  }

  private loadOfflineConfig(): void {
    const res: VpadLayoutConfigResult = readVpadLayoutConfig(this.scope);
    if (!res.ok) {
      showToastMessage(this.getUIContext(), res.message.length > 0 ? res.message : '读取虚拟按键布局失败');
      return;
    }
    this.controls = res.controls;
    this.snapToGrid = res.snapToGrid;
    this.globalScale = Math.max(25, Math.min(200, res.scale));
    this.globalOpacity = Math.max(10, Math.min(100, res.opacity));
    if (this.controls.length > 0 && this.selectedIndex < 0) {
      this.selectOfflineControl(this.controls[0].index);
    } else if (this.selectedIndex >= 0) {
      this.selectOfflineControl(this.selectedIndex);
    }
  }

  private findControlByIndex(ctrlIdx: number): VpadControlItem | undefined {
    for (let i: number = 0; i < this.controls.length; i++) {
      if (this.controls[i].index === ctrlIdx) {
        return this.controls[i];
      }
    }
    return undefined;
  }

  private cloneControlsWithUpdate(
    targetIndex: number,
    nextX: number | undefined,
    nextY: number | undefined,
    nextSize: number | undefined,
    nextShown: boolean | undefined
  ): VpadControlItem[] {
    const nextList: VpadControlItem[] = [];
    for (let i: number = 0; i < this.controls.length; i++) {
      const c: VpadControlItem = this.controls[i];
      if (c.index === targetIndex) {
        const updated: VpadControlItem = {
          index: c.index,
          id: c.id,
          name: c.name,
          x: nextX !== undefined ? nextX : c.x,
          y: nextY !== undefined ? nextY : c.y,
          size: nextSize !== undefined ? nextSize : c.size,
          shown: nextShown !== undefined ? nextShown : c.shown,
          available: c.available
        };
        nextList.push(updated);
      } else {
        nextList.push(c);
      }
    }
    return nextList;
  }

  private selectOfflineControl(ctrlIdx: number): void {
    const found: VpadControlItem | undefined = this.findControlByIndex(ctrlIdx);
    if (found !== undefined) {
      this.selectedIndex = found.index;
      this.selectedName = found.name;
      this.selectedSize = found.size;
    }
  }

  private isSelectedControlShown(): boolean {
    const found: VpadControlItem | undefined = this.findControlByIndex(this.selectedIndex);
    return found !== undefined ? found.shown : true;
  }

  private snapNormalized(val: number): number {
    const clamped: number = Math.max(0.03, Math.min(0.97, val));
    if (!this.snapToGrid) {
      return Math.round(clamped * 10000) / 10000;
    }
    return Math.round(clamped * 40) / 40;
  }

  private handleSaveOffline(): void {
    const items: VpadLayoutWriteItem[] = [];
    for (let i: number = 0; i < this.controls.length; i++) {
      const c: VpadControlItem = this.controls[i];
      items.push({
        id: c.id,
        x: c.x,
        y: c.y,
        size: c.size,
        shown: c.shown
      });
    }
    const payload: VpadLayoutWritePayload = {
      snapToGrid: this.snapToGrid,
      scale: Math.round(this.globalScale),
      opacity: Math.round(this.globalOpacity),
      controls: items
    };
    const res: VpadLayoutConfigResult = writeVpadLayoutConfig(this.scope, payload);
    if (!res.ok) {
      showToastMessage(this.getUIContext(), res.message.length > 0 ? res.message : '保存虚拟按键布局失败');
      return;
    }
    if (this.scope !== 'global') {
      reloadGameSettings();
    }
    showToastMessage(this.getUIContext(), '虚拟按键布局已保存');
    this.onSaved();
  }

  private confirmResetLayout(): void {
    showConfirmDialog(
      this.getUIContext(),
      '恢复默认按键布局',
      this.liveInGame
        ? '确定将当前虚拟按键位置、单键尺寸与显隐全部恢复为默认布局吗？'
        : (this.scope !== 'global'
          ? '确定清除此游戏的独立按键布局覆盖，恢复跟随全局默认布局吗？'
          : '确定将全局虚拟按键位置与显隐恢复为默认布局吗？'),
      '恢复默认',
      (): void => {
        if (this.liveInGame) {
          this.syncFromLiveNative('reset', -1, 0);
          showToastMessage(this.getUIContext(), '已恢复默认虚拟按键布局');
        } else {
          const res: VpadLayoutConfigResult = resetVpadLayoutConfig(this.scope);
          if (res.ok) {
            this.controls = res.controls;
            this.snapToGrid = res.snapToGrid;
            this.globalScale = Math.max(25, Math.min(200, res.scale));
            this.globalOpacity = Math.max(10, Math.min(100, res.opacity));
            if (this.controls.length > 0) {
              this.selectOfflineControl(this.controls[0].index);
            }
            if (this.scope !== 'global') {
              reloadGameSettings();
            }
            showToastMessage(this.getUIContext(), '已恢复默认虚拟按键布局');
            this.onSaved();
          } else {
            showToastMessage(this.getUIContext(), res.message.length > 0 ? res.message : '重置失败');
          }
        }
      },
      true
    );
  }

  private previewItemDiameterVp(item: VpadControlItem): number {
    const base: number = item.id === 'lstick' || item.id === 'rstick' || item.id === 'dpad' ? 46 : 30;
    const scaleFactor: number = (this.globalScale / 50) * (item.size / 100);
    const computed: number = Math.round(base * Math.max(0.55, Math.min(1.65, scaleFactor)));
    return Math.max(20, Math.min(76, computed));
  }

  @Builder
  private LiveInGameToolbar() {
    Stack({ alignContent: this.toolbarAtBottom ? Alignment.Bottom : Alignment.Top }) {
      Column({ space: 8 }) {
        Row({ space: 8 }) {
          Text(this.selectedIndex >= 0 && this.selectedName.length > 0
            ? `已选：${this.selectedName} (${this.selectedSize}%)`
            : '直接拖动屏幕按键调整位置')
            .fontSize(12)
            .fontWeight(FontWeight.Bold)
            .fontColor('#FFFFFF')
            .maxLines(1)
            .textOverflow({ overflow: TextOverflow.Ellipsis })
            .layoutWeight(1)

          Button(this.toolbarAtBottom ? '移至顶部' : '移至底部')
            .height(26)
            .padding({ left: 8, right: 8 })
            .fontSize(11)
            .fontColor('#D9FFFFFF')
            .backgroundColor('#33FFFFFF')
            .borderRadius(999)
            .onClick((): void => {
              this.toolbarAtBottom = !this.toolbarAtBottom;
            })

          Button('完成')
            .height(28)
            .padding({ left: 12, right: 12 })
            .fontSize(12)
            .fontWeight(FontWeight.Bold)
            .fontColor($r('app.color.on_accent'))
            .backgroundColor($r('app.color.accent'))
            .borderRadius(999)
            .onClick((): void => {
              controlVpadLiveEdit('exit', -1, 0);
              this.onExit();
            })
        }
        .width('100%')
        .alignItems(VerticalAlign.Center)

        Row({ space: 6 }) {
          Button('尺寸 −')
            .height(28)
            .padding({ left: 10, right: 10 })
            .fontSize(11)
            .fontColor('#FFFFFF')
            .backgroundColor('#2EFFFFFF')
            .borderRadius(999)
            .enabled(this.selectedIndex >= 0)
            .onClick((): void => {
              if (this.selectedIndex >= 0) {
                this.syncFromLiveNative('stepSize', this.selectedIndex, -1);
              }
            })

          Button('尺寸 +')
            .height(28)
            .padding({ left: 10, right: 10 })
            .fontSize(11)
            .fontColor('#FFFFFF')
            .backgroundColor('#2EFFFFFF')
            .borderRadius(999)
            .enabled(this.selectedIndex >= 0)
            .onClick((): void => {
              if (this.selectedIndex >= 0) {
                this.syncFromLiveNative('stepSize', this.selectedIndex, 1);
              }
            })

          Button(this.isSelectedControlShown() ? '隐藏此键' : '显示此键')
            .height(28)
            .padding({ left: 10, right: 10 })
            .fontSize(11)
            .fontColor(this.isSelectedControlShown() ? '#FFFFFF' : $r('app.color.on_accent'))
            .backgroundColor(this.isSelectedControlShown() ? '#2EFFFFFF' : $r('app.color.accent'))
            .borderRadius(999)
            .enabled(this.selectedIndex >= 0)
            .onClick((): void => {
              if (this.selectedIndex >= 0) {
                const nextShown: number = this.isSelectedControlShown() ? 0 : 1;
                this.syncFromLiveNative('setShown', this.selectedIndex, nextShown);
              }
            })

          Button(this.snapToGrid ? '网格：开' : '网格：关')
            .height(28)
            .padding({ left: 10, right: 10 })
            .fontSize(11)
            .fontColor(this.snapToGrid ? $r('app.color.on_accent') : '#FFFFFF')
            .backgroundColor(this.snapToGrid ? $r('app.color.accent') : '#2EFFFFFF')
            .borderRadius(999)
            .onClick((): void => {
              this.syncFromLiveNative('setSnap', -1, this.snapToGrid ? 0 : 1);
            })

          Button(this.showAllChips ? '收起列表' : '全部按键')
            .height(28)
            .padding({ left: 10, right: 10 })
            .fontSize(11)
            .fontColor('#FFFFFF')
            .backgroundColor('#2EFFFFFF')
            .borderRadius(999)
            .onClick((): void => {
              this.showAllChips = !this.showAllChips;
            })

          Button('重置')
            .height(28)
            .padding({ left: 10, right: 10 })
            .fontSize(11)
            .fontColor('#FF9AA8')
            .backgroundColor('#2EFF4D6A')
            .borderRadius(999)
            .onClick((): void => {
              this.confirmResetLayout();
            })
        }
        .width('100%')

        if (this.showAllChips && this.controls.length > 0) {
          Scroll() {
            Flex({ wrap: FlexWrap.Wrap, justifyContent: FlexAlign.Start }) {
              ForEach(this.controls, (ctrl: VpadControlItem) => {
                Button(ctrl.shown ? ctrl.name : `${ctrl.name} (隐)`)
                  .height(26)
                  .padding({ left: 9, right: 9 })
                  .fontSize(11)
                  .fontColor(this.selectedIndex === ctrl.index ? $r('app.color.on_accent') : (ctrl.shown ? '#FFFFFF' : '#99FFFFFF'))
                  .backgroundColor(this.selectedIndex === ctrl.index ? $r('app.color.accent') : '#26FFFFFF')
                  .borderRadius(999)
                  .margin({ right: 5, bottom: 5 })
                  .onClick((): void => {
                    if (!ctrl.shown) {
                      this.syncFromLiveNative('setShown', ctrl.index, 1);
                    }
                    this.syncFromLiveNative('select', ctrl.index, 0);
                  })
              }, (ctrl: VpadControlItem): string => `${ctrl.id}-${ctrl.shown ? 1 : 0}-${this.selectedIndex === ctrl.index ? 1 : 0}`)
            }
            .width('100%')
          }
          .width('100%')
          .constraintSize({ maxHeight: 96 })
          .scrollBar(BarState.Auto)
        }
      }
      .constraintSize({ maxWidth: 520 })
      .padding({ left: 14, right: 14, top: 10, bottom: 10 })
      .backgroundColor('#D9161922')
      .backgroundBlurStyle(fallbackGlassBlurStyle())
      .border({ width: 1, color: '#40FFFFFF' })
      .borderRadius(20)
      .shadow({ radius: 18, color: '#55000000', offsetY: 4 })
      .margin({
        top: this.toolbarAtBottom ? 0 : Math.max(8, this.topSafeInsetVp + 2),
        bottom: this.toolbarAtBottom ? 14 : 0,
        left: 12,
        right: 12
      })
    }
    .width('100%')
    .height('100%')
    .hitTestBehavior(HitTestMode.Transparent)
  }

  @Builder
  private OfflineEditorSheet() {
    Column({ space: 12 }) {
      Row({ space: 10 }) {
        Column({ space: 2 }) {
          Text('虚拟触屏按键布局编辑器')
            .fontSize(18)
            .fontWeight(FontWeight.Bold)
            .fontColor($r('app.color.text_primary'))
          Text(this.scope === 'global' ? '全局触屏布局 · 拖动预览区圆钮调整位置' : '单游戏触屏布局 · 拖动预览区圆钮调整位置')
            .fontSize(12)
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
            this.onExit();
          })
      }
      .width('100%')

      Scroll() {
        Column({ space: 12 }) {
          // 16:9 可视化触屏画布
          Stack({ alignContent: Alignment.TopStart }) {
            Column() {
              Text('16:9 横屏游戏视野预览区')
                .fontSize(11)
                .fontColor('#55FFFFFF')
            }
            .width('100%')
            .height('100%')
            .justifyContent(FlexAlign.Center)
            .alignItems(HorizontalAlign.Center)
            .hitTestBehavior(HitTestMode.None)

            ForEach(this.controls, (item: VpadControlItem) => {
              if (item.shown) {
                Stack({ alignContent: Alignment.Center }) {
                  Text(item.name)
                    .fontSize(10)
                    .fontWeight(this.selectedIndex === item.index ? FontWeight.Bold : FontWeight.Medium)
                    .fontColor('#FFFFFF')
                    .maxLines(1)
                    .padding({ left: 3, right: 3 })
                }
                .width(this.previewItemDiameterVp(item))
                .height(this.previewItemDiameterVp(item))
                .borderRadius(999)
                .opacity(Math.max(0.25, Math.min(1.0, this.globalOpacity / 100)))
                .backgroundColor(this.selectedIndex === item.index ? '#CCDF1F53' : '#66262C3A')
                .border({
                  width: this.selectedIndex === item.index ? 2 : 1,
                  color: this.selectedIndex === item.index ? '#FFFFFF' : '#80FFFFFF'
                })
                .position({
                  x: Math.max(0, Math.min(
                    this.canvasWidthVp - this.previewItemDiameterVp(item),
                    item.x * this.canvasWidthVp - this.previewItemDiameterVp(item) / 2
                  )),
                  y: Math.max(0, Math.min(
                    this.canvasHeightVp - this.previewItemDiameterVp(item),
                    item.y * this.canvasHeightVp - this.previewItemDiameterVp(item) / 2
                  ))
                })
                .onClick((): void => {
                  this.selectOfflineControl(item.index);
                })
                .gesture(
                  PanGesture({ distance: 1 })
                    .onActionStart((): void => {
                      this.selectOfflineControl(item.index);
                      const cur: VpadControlItem | undefined = this.findControlByIndex(item.index);
                      this.dragStartX = cur !== undefined ? cur.x : item.x;
                      this.dragStartY = cur !== undefined ? cur.y : item.y;
                    })
                    .onActionUpdate((event: GestureEvent): void => {
                      if (this.canvasWidthVp <= 10 || this.canvasHeightVp <= 10) {
                        return;
                      }
                      const nx: number = this.snapNormalized(this.dragStartX + event.offsetX / this.canvasWidthVp);
                      const ny: number = this.snapNormalized(this.dragStartY + event.offsetY / this.canvasHeightVp);
                      this.controls = this.cloneControlsWithUpdate(item.index, nx, ny, undefined, undefined);
                    })
                )
              }
            }, (item: VpadControlItem): string => `${item.id}_${item.shown ? 1 : 0}`)
          }
          .width('100%')
          .aspectRatio(16 / 9)
          .backgroundColor('#181C26')
          .borderRadius(16)
          .border({ width: 1, color: $r('app.color.border') })
          .clip(true)
          .onAreaChange((_oldArea: Area, newArea: Area): void => {
            const w: number = Number(newArea.width);
            const h: number = Number(newArea.height);
            if (Number.isFinite(w) && w > 0) {
              this.canvasWidthVp = w;
            }
            if (Number.isFinite(h) && h > 0) {
              this.canvasHeightVp = h;
            }
          })

          // 当前选中按键属性调节
          if (this.selectedIndex >= 0) {
            Column({ space: 8 }) {
              Row({ space: 10 }) {
                Text(`当前选中：${this.selectedName}`)
                  .fontSize(14)
                  .fontWeight(FontWeight.Bold)
                  .fontColor($r('app.color.text_primary'))
                  .layoutWeight(1)
                Text('显示此键')
                  .fontSize(12)
                  .fontColor($r('app.color.text_secondary'))
                Toggle({ type: ToggleType.Switch, isOn: this.isSelectedControlShown() })
                  .selectedColor($r('app.color.accent'))
                  .onChange((isOn: boolean): void => {
                    if (isOn !== this.isSelectedControlShown()) {
                      this.controls = this.cloneControlsWithUpdate(this.selectedIndex, undefined, undefined, undefined, isOn);
                    }
                  })
              }
              .width('100%')
              .alignItems(VerticalAlign.Center)

              Row({ space: 8 }) {
                Text('单键独立尺寸')
                  .fontSize(13)
                  .fontColor($r('app.color.text_secondary'))
                  .layoutWeight(1)
                Text(`${Math.round(this.selectedSize)}%`)
                  .fontSize(13)
                  .fontWeight(FontWeight.Medium)
                  .fontColor($r('app.color.accent_text'))
              }
              .width('100%')

              Slider({
                value: this.selectedSize,
                min: 50,
                max: 200,
                step: 5
              })
                .width('100%')
                .selectedColor($r('app.color.accent'))
                .onChange((val: number): void => {
                  const rounded: number = Math.round(val);
                  this.selectedSize = rounded;
                  this.controls = this.cloneControlsWithUpdate(this.selectedIndex, undefined, undefined, rounded, undefined);
                })
            }
            .width('100%')
            .padding(12)
            .backgroundColor($r('app.color.surface_subtle'))
            .borderRadius(14)
          }

          // 全部虚拟按键快速切换与显隐找回芯片栏
          Column({ space: 6 }) {
            Text('选择按键（点击已隐藏按键可重新开启）')
              .fontSize(12)
              .fontWeight(FontWeight.Medium)
              .fontColor($r('app.color.text_tertiary'))
              .width('100%')
            Flex({ wrap: FlexWrap.Wrap, justifyContent: FlexAlign.Start }) {
              ForEach(this.controls, (ctrl: VpadControlItem) => {
                Button(ctrl.shown ? ctrl.name : `${ctrl.name} (已隐藏)`)
                  .height(28)
                  .padding({ left: 10, right: 10 })
                  .fontSize(11)
                  .fontColor(
                    this.selectedIndex === ctrl.index
                      ? $r('app.color.on_accent')
                      : (ctrl.shown ? $r('app.color.text_primary') : $r('app.color.text_tertiary'))
                  )
                  .backgroundColor(
                    this.selectedIndex === ctrl.index
                      ? $r('app.color.accent')
                      : $r('app.color.surface_subtle')
                  )
                  .borderRadius(999)
                  .margin({ right: 6, bottom: 6 })
                  .onClick((): void => {
                    this.selectOfflineControl(ctrl.index);
                  })
              }, (ctrl: VpadControlItem): string => `${ctrl.id}_chip_${ctrl.shown ? 1 : 0}_${this.selectedIndex === ctrl.index ? 1 : 0}`)
            }
            .width('100%')
          }
          .width('100%')

          // 全局缩放、不透明度与网格吸附
          Column({ space: 10 }) {
            Row({ space: 10 }) {
              Text('网格对齐吸附 (controls_snap)')
                .fontSize(13)
                .fontWeight(FontWeight.Medium)
                .fontColor($r('app.color.text_primary'))
                .layoutWeight(1)
              Toggle({ type: ToggleType.Switch, isOn: this.snapToGrid })
                .selectedColor($r('app.color.accent'))
                .onChange((isOn: boolean): void => {
                  this.snapToGrid = isOn;
                })
            }
            .width('100%')

            Column({ space: 4 }) {
              Row() {
                Text('整体按键缩放 (controls_scale)')
                  .fontSize(13)
                  .fontColor($r('app.color.text_secondary'))
                  .layoutWeight(1)
                Text(`${Math.round(this.globalScale)}%`)
                  .fontSize(13)
                  .fontWeight(FontWeight.Medium)
                  .fontColor($r('app.color.accent_text'))
              }
              .width('100%')
              Slider({ value: this.globalScale, min: 25, max: 200, step: 5 })
                .width('100%')
                .selectedColor($r('app.color.accent'))
                .onChange((val: number): void => {
                  this.globalScale = Math.round(val);
                })
            }
            .width('100%')

            Column({ space: 4 }) {
              Row() {
                Text('按键不透明度 (controls_opacity)')
                  .fontSize(13)
                  .fontColor($r('app.color.text_secondary'))
                  .layoutWeight(1)
                Text(`${Math.round(this.globalOpacity)}%`)
                  .fontSize(13)
                  .fontWeight(FontWeight.Medium)
                  .fontColor($r('app.color.accent_text'))
              }
              .width('100%')
              Slider({ value: this.globalOpacity, min: 10, max: 100, step: 5 })
                .width('100%')
                .selectedColor($r('app.color.accent'))
                .onChange((val: number): void => {
                  this.globalOpacity = Math.round(val);
                })
            }
            .width('100%')
          }
          .width('100%')
          .padding(12)
          .backgroundColor($r('app.color.surface_subtle'))
          .borderRadius(14)
        }
        .width('100%')
        .padding({ bottom: 8 })
      }
      .layoutWeight(1)
      .scrollBar(BarState.Auto)

      Row({ space: 10 }) {
        Button('恢复默认')
          .layoutWeight(1)
          .height(44)
          .fontSize(14)
          .fontColor($r('app.color.destructive'))
          .backgroundColor($r('app.color.surface_subtle'))
          .borderRadius(999)
          .onClick((): void => {
            this.confirmResetLayout();
          })

        Button('保存布局')
          .layoutWeight(1)
          .height(44)
          .fontSize(15)
          .fontWeight(FontWeight.Bold)
          .fontColor($r('app.color.on_accent'))
          .backgroundColor($r('app.color.accent'))
          .borderRadius(999)
          .onClick((): void => {
            this.handleSaveOffline();
          })
      }
      .width('100%')
    }
    .width('100%')
    .height('100%')
    .padding({ left: 20, right: 20, top: 16, bottom: 20 })
    .backgroundColor($r('app.color.surface'))
  }

  build() {
    if (this.liveInGame) {
      this.LiveInGameToolbar()
    } else {
      this.OfflineEditorSheet()
    }
  }
}
