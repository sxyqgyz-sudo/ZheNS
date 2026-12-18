// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
import { LengthMetrics } from '@kit.ArkUI';
import {
  applyGameTvMode,
  controlVpadLiveEdit,
  fetchGameDetails,
  fetchSettingsSchema,
  fetchSettingsValues,
  GameDetailsResult,
  GameRuntimeGeekResult,
  GameSaveStateEntry,
  gameStateAction,
  GameStateActionResult,
  GameTvModeResult,
  popGameStateResult,
  queryGameTvMode,
  ReadSettingsResult,
  reloadGameSettings,
  removeSaveState,
  requestGameScreenshot,
  RuntimeGeekActionKind,
  runGameRuntimeGeekAction,
  SettingSchemaItem,
  SettingValueEntry,
  SettingWordOption,
  SettingsSchemaResult,
  SimpleActionResult,
  stepGameEffect,
  StepGameEffectResult,
  updateSettingValue,
  WriteSettingResult
} from '../../native/NativeBridge';
import { showConfirmDialog, showInfoDialog, showToastMessage } from '../../services/DialogService';
import { fallbackGlassBlurStyle } from '../../theme/LiquidGlass';
import { GamepadMapperSheet } from '../settings/GamepadMapperSheet';
import { SchemaSettingsPage } from '../settings/SchemaSettingsPage';

@Component
export struct GameSessionDrawer {
  @Prop gamePath: string = '';
  @Prop gameTitle: string = '';
  @Prop viewportWidth: number = 0;
  @Prop viewportHeight: number = 0;
  @Prop exportingLogs: boolean = false;
  onClose: () => void = (): void => {};
  onQuitGame: () => void = (): void => {};
  onExportLogs: () => void = (): void => {};
  onStartVpadLiveEdit: () => void = (): void => {};

  @State private showingAllSettings: boolean = false;
  @State private schemaItems: SettingSchemaItem[] = [];
  @State private values: Record<string, SettingValueEntry> = {};
  @State private saveStates: GameSaveStateEntry[] = [];
  @State private showMoreSlots: boolean = false;
  @State private volumePreview: number = -1;
  @State private allSettingsInSubpage: boolean = false;
  @State private allSettingsBackSerial: number = 0;
  @State private detailsLoaded: boolean = false;
  @State private supportsDynamicFps: boolean = false;
  @State private dynamicFpsSupportedVer: string = '';
  @State private supportsNativeRes: boolean = false;
  @State private nativeResSupportedVer: string = '';
  @State private stateBusySlot: number = 0;
  @State private stateBusyOp: 'save' | 'load' | 'delete' | '' = '';

  @State private tvChoice: number = 0;
  @State private tvModeActive: number = 0;
  @State private gamepadSheetVisible: boolean = false;
  @State private geekExpanded: boolean = false;
  @State private tasSelectedSlot: number = 1;
  @State private tasRecordingSlot: number = 0;
  @State private tasReplayingSlot: number = 0;
  @State private renderDocAvailable: boolean = false;

  private alive: boolean = false;
  private statePollTimer: number | undefined = undefined;

  aboutToAppear(): void {
    this.alive = true;
    const schema: SettingsSchemaResult = fetchSettingsSchema(this.gamePath);
    const items: SettingSchemaItem[] = [];
    for (let i: number = 0; i < schema.sections.length; i++) {
      const section = schema.sections[i];
      for (let j: number = 0; j < section.items.length; j++) {
        items.push(section.items[j]);
      }
    }
    this.schemaItems = items;

    this.refreshValues();
    this.refreshTvMode();
    void this.reloadSaveStates();
  }

  aboutToDisappear(): void {
    this.alive = false;
    this.clearStatePollTimer();
  }

  private clearStatePollTimer(): void {
    if (this.statePollTimer !== undefined) {
      clearInterval(this.statePollTimer);
      this.statePollTimer = undefined;
    }
  }

  private refreshValues(): void {
    const read: ReadSettingsResult = fetchSettingsValues(this.gamePath);
    this.values = read.values;
  }

  private refreshTvMode(): void {
    const tv: GameTvModeResult = queryGameTvMode();
    if (tv.ok) {
      this.tvChoice = tv.choice;
      this.tvModeActive = tv.tvMode;
    }
  }

  private handleSelectTvMode(choice: number): void {
    const res: GameTvModeResult = applyGameTvMode(choice);
    if (!res.ok) {
      showToastMessage(this.getUIContext(), res.error.length > 0 ? res.error : '切换主机模式失败');
      return;
    }
    this.tvChoice = res.choice;
    this.tvModeActive = res.tvMode;
    this.refreshValues();
    const labelText: string = res.label.length > 0
      ? res.label
      : (res.tvMode !== 0 ? '底座 TV 模式' : '掌机模式');
    showToastMessage(this.getUIContext(), `已切换为：${labelText}`);
  }

  private handleTakeScreenshot(): void {
    const ok: boolean = requestGameScreenshot();
    if (!ok) {
      showToastMessage(this.getUIContext(), '当前无法请求游戏截图');
      return;
    }
    this.onClose();
  }

  private handleStepEffect(antiAliasing: boolean): void {
    const res: StepGameEffectResult = stepGameEffect(antiAliasing);
    if (!res.ok) {
      showToastMessage(this.getUIContext(), '当前无法切换后处理效果');
      return;
    }
    this.refreshValues();
    const prefix: string = antiAliasing ? '抗锯齿' : '色彩滤镜';
    showToastMessage(this.getUIContext(), `${prefix}：${res.value.length > 0 ? res.value : '默认'}`);
  }

  private handleStartVpadLiveEdit(): void {
    const enterRes = controlVpadLiveEdit('enter', -1, 0);
    if (!enterRes.ok) {
      showToastMessage(this.getUIContext(), '当前尚未启用屏幕虚拟按键或暂无法进入编辑模式');
      return;
    }
    this.onStartVpadLiveEdit();
  }

  private refreshGeekStatus(): void {
    const res: GameRuntimeGeekResult = runGameRuntimeGeekAction('status', this.tasSelectedSlot);
    if (res.ok) {
      this.tasRecordingSlot = res.recordingSlot;
      this.tasReplayingSlot = res.replayingSlot;
      this.renderDocAvailable = res.renderDocAvailable;
    }
  }

  private handleGeekAction(action: RuntimeGeekActionKind): void {
    const res: GameRuntimeGeekResult = runGameRuntimeGeekAction(action, this.tasSelectedSlot);
    this.tasRecordingSlot = res.recordingSlot;
    this.tasReplayingSlot = res.replayingSlot;
    this.renderDocAvailable = res.renderDocAvailable;
    if (res.message.length > 0) {
      showToastMessage(this.getUIContext(), res.message);
    }
  }

  private currentGamepadMapRaw(): string {
    const entry: SettingValueEntry | undefined = this.values['gamepad_map'];
    if (entry !== undefined) {
      return entry.raw;
    }
    return '';
  }

  private handleSaveGamepadMap(newRaw: string | null): void {
    const res: WriteSettingResult = updateSettingValue(this.gamePath, 'gamepad_map', newRaw);
    if (!res.ok) {
      showToastMessage(this.getUIContext(), res.message.length > 0 ? res.message : '保存手柄按键映射失败');
      return;
    }
    reloadGameSettings();
    this.refreshValues();
    this.gamepadSheetVisible = false;
    showToastMessage(this.getUIContext(), newRaw === null ? '已恢复手柄按键映射跟随全局' : '手柄按键映射已实时生效');
  }

  private drawerWidth(): Length {
    if (this.viewportWidth <= 0 || this.viewportHeight <= 0) {
      return '48%';
    }
    if (this.viewportWidth > this.viewportHeight) {
      return Math.min(430, Math.max(320, Math.round(this.viewportWidth * 0.48)));
    }
    return '82%';
  }

  private findItem(key: string): SettingSchemaItem | undefined {
    for (let i: number = 0; i < this.schemaItems.length; i++) {
      if (this.schemaItems[i].key === key) {
        return this.schemaItems[i];
      }
    }
    return undefined;
  }

  private currentRaw(item: SettingSchemaItem): string {
    const entry: SettingValueEntry | undefined = this.values[item.key];
    if (entry !== undefined) {
      return entry.effectiveRaw.length > 0 ? entry.effectiveRaw : entry.raw;
    }
    return item.defaultValue;
  }

  private isSelected(item: SettingSchemaItem, value: string): boolean {
    return this.currentRaw(item) === value;
  }

  private wordLabel(itemKey: string, word: SettingWordOption): string {
    if (itemKey === 'game_native_res') {
      if (word.value === '0') {
        return '默认';
      }
      if (word.value === '50' || word.value === '67' || word.value === '75' || word.value === '85' || word.value === '100') {
        return `${word.value}%`;
      }
    }
    return word.label.length > 0 ? word.label : word.value;
  }

  private toggleOnValue(item: SettingSchemaItem): string {
    for (let i: number = 0; i < item.words.length; i++) {
      const value: string = item.words[i].value.toLowerCase();
      if (value === '1' || value === 'true' || value === 'on' || value === 'yes') {
        return item.words[i].value;
      }
    }
    return item.words.length > 0 ? item.words[item.words.length - 1].value : '1';
  }

  private toggleOffValue(item: SettingSchemaItem): string {
    for (let i: number = 0; i < item.words.length; i++) {
      const value: string = item.words[i].value.toLowerCase();
      if (value === '0' || value === 'false' || value === 'off' || value === 'no') {
        return item.words[i].value;
      }
    }
    return item.words.length > 0 ? item.words[0].value : '0';
  }

  private isToggleOn(item: SettingSchemaItem): boolean {
    return this.currentRaw(item) === this.toggleOnValue(item);
  }

  private volumeMax(item: SettingSchemaItem): number {
    return item.max > item.min ? item.max : 100;
  }

  private volumeValue(item: SettingSchemaItem): number {
    if (this.volumePreview >= 0) {
      return this.volumePreview;
    }
    const value: number = Number.parseFloat(this.currentRaw(item));
    if (Number.isFinite(value)) {
      return Math.max(item.min, Math.min(this.volumeMax(item), value));
    }
    return item.min;
  }

  private commitQuickSetting(item: SettingSchemaItem, rawValue: string): void {
    const res: WriteSettingResult = updateSettingValue(this.gamePath, item.key, rawValue);
    if (!res.ok) {
      showToastMessage(this.getUIContext(), res.message.length > 0 ? res.message : '保存设置失败');
      return;
    }
    reloadGameSettings();
    const nextValues: Record<string, SettingValueEntry> = {};
    const keys: string[] = Object.keys(this.values);
    for (let i: number = 0; i < keys.length; i++) {
      nextValues[keys[i]] = this.values[keys[i]];
    }
    nextValues[item.key] = {
      raw: res.raw,
      effectiveRaw: res.effectiveRaw.length > 0 ? res.effectiveRaw : res.raw,
      shown: res.shown,
      isDefault: res.isDefault,
      inherited: res.isDefault
    };
    this.values = nextValues;
    if (res.needsRecompile === true) {
      const hint: string = res.recompileHint.length > 0
        ? res.recompileHint
        : '已修改影响编译的设置，请重新编译一次以生效。';
      showInfoDialog(this.getUIContext(), '需要重新编译一次', hint, '知道了');
    }
  }

  private async reloadSaveStates(): Promise<void> {
    const details: GameDetailsResult = await fetchGameDetails(this.gamePath);
    if (this.alive && details.ok) {
      this.saveStates = details.saveStates;
      this.supportsDynamicFps = details.supportsDynamicFps;
      this.dynamicFpsSupportedVer = details.dynamicFpsSupportedVer;
      this.supportsNativeRes = details.supportsNativeRes;
      this.nativeResSupportedVer = details.nativeResSupportedVer;
      this.detailsLoaded = true;
    }
  }

  private slotOf(entry: GameSaveStateEntry): number {
    const rawPath: string = entry.path.length > 0 ? entry.path : entry.name;
    const slashIdx: number = rawPath.lastIndexOf('/');
    const baseName: string = slashIdx >= 0 ? rawPath.substring(slashIdx + 1) : rawPath;
    const extDot: number = baseName.lastIndexOf('.');
    if (extDot > 1) {
      const stem: string = baseName.substring(0, extDot);
      const slotDot: number = stem.lastIndexOf('.');
      if (slotDot >= 0 && slotDot + 1 < stem.length) {
        const parsed: number = Number.parseInt(stem.substring(slotDot + 1), 10);
        if (Number.isInteger(parsed) && parsed >= 1 && parsed <= 8 && String(parsed) === stem.substring(slotDot + 1)) {
          return parsed;
        }
      }
    }
    return 0;
  }

  private stateForSlot(slot: number): GameSaveStateEntry | undefined {
    for (let i: number = 0; i < this.saveStates.length; i++) {
      if (this.slotOf(this.saveStates[i]) === slot) {
        return this.saveStates[i];
      }
    }
    return undefined;
  }

  private slotList(): number[] {
    const list: number[] = [];
    const max: number = this.showMoreSlots ? 8 : 4;
    for (let i: number = 1; i <= max; i++) {
      list.push(i);
    }
    return list;
  }

  private formatTime(ms: number): string {
    if (!Number.isFinite(ms) || ms <= 0) {
      return '时间未知';
    }
    const d: Date = new Date(ms);
    const pad = (n: number): string => (n < 10 ? `0${n}` : `${n}`);
    return `${d.getFullYear()}-${pad(d.getMonth() + 1)}-${pad(d.getDate())} ${pad(d.getHours())}:${pad(d.getMinutes())}`;
  }

  private runStateAction(op: 'save' | 'load' | 'delete', slot: number): void {
    if (this.stateBusySlot > 0) {
      showToastMessage(this.getUIContext(), '上一个存档操作正在进行，请稍候');
      return;
    }
    while (popGameStateResult() !== undefined) {
      // 清空未消费的历史回执
    }
    if (!gameStateAction(op, slot)) {
      showToastMessage(this.getUIContext(), '上一个存档操作正在进行，或当前暂不可执行即时存档');
      return;
    }

    this.stateBusySlot = slot;
    this.stateBusyOp = op;
    this.clearStatePollTimer();

    let ticks: number = 0;
    const maxTicks: number = 150;
    this.statePollTimer = setInterval((): void => {
      if (!this.alive) {
        this.clearStatePollTimer();
        return;
      }
      ticks++;
      const receipt: GameStateActionResult | undefined = popGameStateResult();
      if (receipt !== undefined) {
        const opMatched: boolean = receipt.op === op || receipt.op === 'unknown';
        const slotMatched: boolean = receipt.slot === slot || receipt.slot === 0;
        if (opMatched && slotMatched) {
          this.clearStatePollTimer();
          this.stateBusySlot = 0;
          this.stateBusyOp = '';
          if (receipt.ok) {
            if (op === 'save') {
              showToastMessage(this.getUIContext(), `已成功保存到槽位 ${slot}`);
            } else if (op === 'load') {
              showToastMessage(this.getUIContext(), `已成功读取槽位 ${slot}`);
            } else {
              showToastMessage(this.getUIContext(), `已删除槽位 ${slot} 即时存档`);
            }
            void this.reloadSaveStates();
            if (op === 'load') {
              this.onClose();
            }
          } else {
            const detailWhy: string = receipt.why.length > 0 ? `：${receipt.why}` : '';
            if (op === 'save') {
              showToastMessage(this.getUIContext(), `槽位 ${slot} 存档失败${detailWhy}`);
            } else if (op === 'load') {
              showToastMessage(
                this.getUIContext(),
                receipt.why.length > 0 ? `槽位 ${slot} 读档失败：${receipt.why}` : `槽位 ${slot} 读档失败（槽位为空或版本不兼容）`
              );
            } else {
              showToastMessage(this.getUIContext(), `槽位 ${slot} 删除失败${detailWhy}`);
            }
            void this.reloadSaveStates();
          }
          return;
        }
      }
      if (ticks >= maxTicks) {
        this.clearStatePollTimer();
        this.stateBusySlot = 0;
        this.stateBusyOp = '';
        showToastMessage(this.getUIContext(), '等待即时存档结果超时（15 秒），请稍后重试');
        void this.reloadSaveStates();
      }
    }, 100);
  }

  private confirmDeleteSlot(slot: number): void {
    const existing: GameSaveStateEntry | undefined = this.stateForSlot(slot);
    if (existing === undefined || this.stateBusySlot > 0) {
      return;
    }
    showConfirmDialog(
      this.getUIContext(),
      `删除槽位 ${slot} 即时存档`,
      `确定永久删除槽位 ${slot}（${this.formatTime(existing.mtimeMs)}）的即时存档吗？此操作不影响游戏内原生存档。`,
      '确认删除',
      (): void => {
        if (existing.path.length > 0) {
          void this.executeRemoveSlotFile(slot, existing.path);
        } else {
          this.runStateAction('delete', slot);
        }
      },
      true
    );
  }

  private async executeRemoveSlotFile(slot: number, statePath: string): Promise<void> {
    if (this.stateBusySlot > 0) {
      return;
    }
    this.stateBusySlot = slot;
    this.stateBusyOp = 'delete';
    try {
      const res: SimpleActionResult = await removeSaveState(this.gamePath, statePath);
      if (!this.alive) {
        return;
      }
      if (res.ok) {
        showToastMessage(this.getUIContext(), `已删除槽位 ${slot} 即时存档`);
      } else {
        showToastMessage(this.getUIContext(), res.message.length > 0 ? res.message : `删除槽位 ${slot} 失败`);
      }
      await this.reloadSaveStates();
    } finally {
      if (this.alive) {
        this.stateBusySlot = 0;
        this.stateBusyOp = '';
      }
    }
  }

  private confirmQuit(): void {
    showConfirmDialog(
      this.getUIContext(),
      '退出到游戏库',
      '当前未保存的即时进度将丢失（已写入的游戏内原生存档不受影响），确定退出当前游戏吗？',
      '确认退出',
      (): void => {
        this.onQuitGame();
      },
      true
    );
  }

  @Builder
  private GamepadMapperSheetBuilder() {
    GamepadMapperSheet({
      settingKey: 'gamepad_map',
      title: '单游戏手柄按键映射',
      currentRaw: this.currentGamepadMapRaw(),
      isGameScope: true,
      onSave: (newVal: string | null): void => {
        this.handleSaveGamepadMap(newVal);
      },
      onClose: (): void => {
        this.gamepadSheetVisible = false;
      }
    })
  }

  @Builder
  private WordButtons(item: SettingSchemaItem) {
    Flex({ wrap: FlexWrap.Wrap, justifyContent: FlexAlign.Start }) {
      ForEach(item.words, (word: SettingWordOption, index: number) => {
        if (word.value.length > 0) {
          Button(this.wordLabel(item.key, word))
            .height(30)
            .padding({ left: 12, right: 12 })
            .fontSize(12)
            .fontWeight(this.isSelected(item, word.value) ? FontWeight.Bold : FontWeight.Medium)
            .fontColor(this.isSelected(item, word.value) ? $r('app.color.on_accent') : $r('app.color.text_secondary'))
            .backgroundColor(this.isSelected(item, word.value) ? $r('app.color.accent') : $r('app.color.surface'))
            .border({
              width: 1,
              color: this.isSelected(item, word.value) ? $r('app.color.accent') : $r('app.color.border')
            })
            .borderRadius(999)
            .margin({ right: 6, bottom: 6 })
            .onClick((): void => {
              this.commitQuickSetting(item, word.value);
            })
        }
      }, (word: SettingWordOption, index: number): string => {
        return `${item.key}:${word.value}:${index}`;
      })
    }
    .width('100%')
  }

  @Builder
  private SectionTitle(text: string) {
    Text(text)
      .fontSize(13)
      .fontWeight(FontWeight.Bold)
      .fontColor($r('app.color.text_secondary'))
      .width('100%')
      .margin({ bottom: 4 })
  }

  @Builder
  private SettingCardLabel(text: string) {
    Text(text)
      .fontSize(13)
      .fontWeight(FontWeight.Medium)
      .fontColor($r('app.color.text_primary'))
      .width('100%')
  }

  @Builder
  private TvModeChoicePill(choice: number, label: string) {
    Button(label)
      .layoutWeight(1)
      .height(32)
      .fontSize(12)
      .fontWeight(this.tvChoice === choice ? FontWeight.Bold : FontWeight.Medium)
      .fontColor(this.tvChoice === choice ? $r('app.color.on_accent') : $r('app.color.text_secondary'))
      .backgroundColor(this.tvChoice === choice ? $r('app.color.accent') : $r('app.color.surface'))
      .border({
        width: 1,
        color: this.tvChoice === choice ? $r('app.color.accent') : $r('app.color.border')
      })
      .borderRadius(999)
      .onClick((): void => {
        this.handleSelectTvMode(choice);
      })
  }

  @Builder
  private QuickView() {
    Scroll() {
      Column({ space: 14 }) {
        Row({ space: 10 }) {
          Text(this.gameTitle.length > 0 ? this.gameTitle : '正在运行的游戏')
            .fontSize(17)
            .fontWeight(FontWeight.Bold)
            .fontColor($r('app.color.text_primary'))
            .maxLines(1)
            .textOverflow({ overflow: TextOverflow.Ellipsis })
            .layoutWeight(1)
          Text('已暂停')
            .fontSize(11)
            .fontWeight(FontWeight.Medium)
            .fontColor($r('app.color.accent_text'))
            .backgroundColor($r('app.color.accent_surface'))
            .borderRadius(999)
            .padding({ left: 8, right: 8, top: 3, bottom: 3 })
          Button('关闭')
            .height(32)
            .padding({ left: 12, right: 12 })
            .fontSize(13)
            .fontWeight(FontWeight.Medium)
            .fontColor($r('app.color.text_secondary'))
            .backgroundColor($r('app.color.surface'))
            .border({ width: 1, color: $r('app.color.border') })
            .borderRadius(999)
            .onClick((): void => {
              this.onClose();
            })
        }
        .width('100%')

        Row({ space: 10 }) {
          Button('继续游戏')
            .layoutWeight(1)
            .height(42)
            .fontSize(14)
            .fontWeight(FontWeight.Bold)
            .fontColor($r('app.color.on_accent'))
            .backgroundColor($r('app.color.accent'))
            .borderRadius(999)
            .onClick((): void => {
              this.onClose();
            })
          Button('退出到游戏库')
            .layoutWeight(1)
            .height(42)
            .fontSize(14)
            .fontWeight(FontWeight.Medium)
            .fontColor($r('app.color.on_accent'))
            .backgroundColor($r('app.color.destructive'))
            .borderRadius(999)
            .onClick((): void => {
              this.confirmQuit();
            })
        }
        .width('100%')

        // 主机形态与画面快捷操作（复刻原版 overlay 顶栏核心功能）
        Column({ space: 10 }) {
          Row({ space: 6 }) {
            Text('主机运行形态（热切换）')
              .fontSize(13)
              .fontWeight(FontWeight.Bold)
              .fontColor($r('app.color.text_secondary'))
              .layoutWeight(1)
            Text(this.tvModeActive !== 0 ? '当前：底座 1080p' : '当前：掌机 720p')
              .fontSize(11)
              .fontColor($r('app.color.accent_text'))
          }
          .width('100%')

          Row({ space: 6 }) {
            this.TvModeChoicePill(0, '掌机模式')
            this.TvModeChoicePill(1, '底座 TV')
            this.TvModeChoicePill(2, '自动跟随')
          }
          .width('100%')

          Row({ space: 8 }) {
            Button('截取游戏画面')
              .layoutWeight(1)
              .height(34)
              .fontSize(12)
              .fontWeight(FontWeight.Medium)
              .fontColor($r('app.color.accent_text'))
              .backgroundColor($r('app.color.accent_surface'))
              .borderRadius(12)
              .onClick((): void => {
                this.handleTakeScreenshot();
              })
            Button('抗锯齿轮换')
              .height(34)
              .padding({ left: 10, right: 10 })
              .fontSize(12)
              .fontColor($r('app.color.text_primary'))
              .backgroundColor($r('app.color.surface'))
              .border({ width: 1, color: $r('app.color.border') })
              .borderRadius(12)
              .onClick((): void => {
                this.handleStepEffect(true);
              })
            Button('色彩滤镜')
              .height(34)
              .padding({ left: 10, right: 10 })
              .fontSize(12)
              .fontColor($r('app.color.text_primary'))
              .backgroundColor($r('app.color.surface'))
              .border({ width: 1, color: $r('app.color.border') })
              .borderRadius(12)
              .onClick((): void => {
                this.handleStepEffect(false);
              })
          }
          .width('100%')
        }
        .width('100%')
        .padding(14)
        .backgroundColor($r('app.color.surface_subtle'))
        .borderRadius(18)
        .border({ width: 1, color: $r('app.color.border') })

        Column({ space: 10 }) {
          this.SectionTitle('画质与帧率（热生效）')
          if (this.supportsDynamicFps && this.findItem('game_dynamic_fps') !== undefined) {
            Column({ space: 6 }) {
              Row({ space: 6 }) {
                Text('游戏动态帧率')
                  .fontSize(13)
                  .fontWeight(FontWeight.Medium)
                  .fontColor($r('app.color.text_primary'))
                  .layoutWeight(1)
                if (this.dynamicFpsSupportedVer.length > 0) {
                  Text(`适配 ${this.dynamicFpsSupportedVer}`)
                    .fontSize(11)
                    .fontColor($r('app.color.accent_text'))
                }
              }
              .width('100%')
              this.WordButtons(this.findItem('game_dynamic_fps') as SettingSchemaItem)
            }
            .width('100%')
          } else {
            Column({ space: 4 }) {
              Row({ space: 6 }) {
                Text('游戏动态帧率')
                  .fontSize(13)
                  .fontWeight(FontWeight.Medium)
                  .fontColor($r('app.color.text_tertiary'))
                  .layoutWeight(1)
                Text('未收录')
                  .fontSize(11)
                  .fontColor($r('app.color.text_tertiary'))
                  .padding({ left: 8, right: 8, top: 2, bottom: 2 })
                  .backgroundColor($r('app.color.surface'))
                  .borderRadius(999)
              }
              .width('100%')
              Row({ space: 6 }) {
                Button('关').height(28).fontSize(11).enabled(false).borderRadius(999)
                  .backgroundColor($r('app.color.surface')).fontColor($r('app.color.text_tertiary'))
                Button('30 FPS').height(28).fontSize(11).enabled(false).borderRadius(999)
                  .backgroundColor($r('app.color.surface')).fontColor($r('app.color.text_tertiary'))
                Button('45 FPS').height(28).fontSize(11).enabled(false).borderRadius(999)
                  .backgroundColor($r('app.color.surface')).fontColor($r('app.color.text_tertiary'))
                Button('60 FPS').height(28).fontSize(11).enabled(false).borderRadius(999)
                  .backgroundColor($r('app.color.surface')).fontColor($r('app.color.text_tertiary'))
              }
              .width('100%')
              .opacity(0.5)
              Text(this.detailsLoaded ? '当前游戏暂未收录内置动态帧率补丁（可通过单游戏金手指或 Mod 扩展）' : '正在检查内置补丁收录状态…')
                .fontSize(11)
                .fontColor($r('app.color.text_tertiary'))
                .width('100%')
            }
            .width('100%')
          }

          if (this.supportsNativeRes && this.findItem('game_native_res') !== undefined) {
            Column({ space: 6 }) {
              Row({ space: 6 }) {
                Text('游戏原生分辨率')
                  .fontSize(13)
                  .fontWeight(FontWeight.Medium)
                  .fontColor($r('app.color.text_primary'))
                  .layoutWeight(1)
                if (this.nativeResSupportedVer.length > 0) {
                  Text(`适配 ${this.nativeResSupportedVer}`)
                    .fontSize(11)
                    .fontColor($r('app.color.accent_text'))
                }
              }
              .width('100%')
              this.WordButtons(this.findItem('game_native_res') as SettingSchemaItem)
            }
            .width('100%')
          } else {
            Column({ space: 4 }) {
              Row({ space: 6 }) {
                Text('游戏原生分辨率')
                  .fontSize(13)
                  .fontWeight(FontWeight.Medium)
                  .fontColor($r('app.color.text_tertiary'))
                  .layoutWeight(1)
                Text('未收录')
                  .fontSize(11)
                  .fontColor($r('app.color.text_tertiary'))
                  .padding({ left: 8, right: 8, top: 2, bottom: 2 })
                  .backgroundColor($r('app.color.surface'))
                  .borderRadius(999)
              }
              .width('100%')
              Row({ space: 6 }) {
                Button('默认').height(28).fontSize(11).enabled(false).borderRadius(999)
                  .backgroundColor($r('app.color.surface')).fontColor($r('app.color.text_tertiary'))
                Button('50%').height(28).fontSize(11).enabled(false).borderRadius(999)
                  .backgroundColor($r('app.color.surface')).fontColor($r('app.color.text_tertiary'))
                Button('75%').height(28).fontSize(11).enabled(false).borderRadius(999)
                  .backgroundColor($r('app.color.surface')).fontColor($r('app.color.text_tertiary'))
                Button('100%').height(28).fontSize(11).enabled(false).borderRadius(999)
                  .backgroundColor($r('app.color.surface')).fontColor($r('app.color.text_tertiary'))
              }
              .width('100%')
              .opacity(0.5)
              Text(this.detailsLoaded ? '当前游戏暂未收录内置原生分辨率补丁' : '正在检查内置补丁收录状态…')
                .fontSize(11)
                .fontColor($r('app.color.text_tertiary'))
                .width('100%')
            }
            .width('100%')
          }

          if (this.findItem('upscaler') !== undefined) {
            Column({ space: 6 }) {
              this.SettingCardLabel('放大滤镜 (upscaler)')
              this.WordButtons(this.findItem('upscaler') as SettingSchemaItem)
            }
            .width('100%')
          }
          if (this.findItem('ohos_frame_gen') !== undefined) {
            Column({ space: 6 }) {
              this.SettingCardLabel('鸿蒙 AI 插帧 (ohos_frame_gen)')
              this.WordButtons(this.findItem('ohos_frame_gen') as SettingSchemaItem)
            }
            .width('100%')
          }
          if (this.findItem('speed') !== undefined && (this.findItem('speed') as SettingSchemaItem).words.length > 0) {
            Column({ space: 6 }) {
              this.SettingCardLabel('运行速度限制 (speed)')
              this.WordButtons(this.findItem('speed') as SettingSchemaItem)
            }
            .width('100%')
          }
        }
        .width('100%')
        .padding(14)
        .backgroundColor($r('app.color.surface_subtle'))
        .borderRadius(18)
        .border({ width: 1, color: $r('app.color.border') })

        Column({ space: 10 }) {
          this.SectionTitle('显示与操控（热生效）')
          if (this.findItem('stats') !== undefined) {
            Row({ space: 10 }) {
              Text('性能统计浮窗 (stats)')
                .fontSize(13)
                .fontWeight(FontWeight.Medium)
                .fontColor($r('app.color.text_primary'))
                .layoutWeight(1)
              Toggle({ type: ToggleType.Switch, isOn: this.isToggleOn(this.findItem('stats') as SettingSchemaItem) })
                .selectedColor($r('app.color.accent'))
                .onChange((isOn: boolean): void => {
                  const item: SettingSchemaItem = this.findItem('stats') as SettingSchemaItem;
                  if (isOn !== this.isToggleOn(item)) {
                    this.commitQuickSetting(item, isOn ? this.toggleOnValue(item) : this.toggleOffValue(item));
                  }
                })
            }
            .width('100%')
            .alignItems(VerticalAlign.Center)
          }

          if (this.findItem('showcase') !== undefined) {
            Row({ space: 10 }) {
              Text('按键输入实时展示 (showcase)')
                .fontSize(13)
                .fontWeight(FontWeight.Medium)
                .fontColor($r('app.color.text_primary'))
                .layoutWeight(1)
              Toggle({ type: ToggleType.Switch, isOn: this.isToggleOn(this.findItem('showcase') as SettingSchemaItem) })
                .selectedColor($r('app.color.accent'))
                .onChange((isOn: boolean): void => {
                  const item: SettingSchemaItem = this.findItem('showcase') as SettingSchemaItem;
                  if (isOn !== this.isToggleOn(item)) {
                    this.commitQuickSetting(item, isOn ? this.toggleOnValue(item) : this.toggleOffValue(item));
                  }
                })
            }
            .width('100%')
            .alignItems(VerticalAlign.Center)
          }

          if (this.findItem('controls') !== undefined) {
            Column({ space: 6 }) {
              this.SettingCardLabel('屏幕虚拟按键 (controls)')
              this.WordButtons(this.findItem('controls') as SettingSchemaItem)
            }
            .width('100%')
          }

          Row({ space: 8 }) {
            Button('调整虚拟按键布局')
              .layoutWeight(1)
              .height(36)
              .fontSize(12)
              .fontWeight(FontWeight.Medium)
              .fontColor($r('app.color.text_primary'))
              .backgroundColor($r('app.color.surface'))
              .border({ width: 1, color: $r('app.color.border') })
              .borderRadius(12)
              .onClick((): void => {
                this.handleStartVpadLiveEdit();
              })

            Button('手柄按键映射')
              .layoutWeight(1)
              .height(36)
              .fontSize(12)
              .fontWeight(FontWeight.Medium)
              .fontColor($r('app.color.text_primary'))
              .backgroundColor($r('app.color.surface'))
              .border({ width: 1, color: $r('app.color.border') })
              .borderRadius(12)
              .onClick((): void => {
                this.gamepadSheetVisible = true;
              })
          }
          .width('100%')

          if (this.findItem('mute') !== undefined) {
            Row({ space: 10 }) {
              Text('游戏静音 (mute)')
                .fontSize(13)
                .fontWeight(FontWeight.Medium)
                .fontColor($r('app.color.text_primary'))
                .layoutWeight(1)
              Toggle({ type: ToggleType.Switch, isOn: this.isToggleOn(this.findItem('mute') as SettingSchemaItem) })
                .selectedColor($r('app.color.accent'))
                .onChange((isOn: boolean): void => {
                  const item: SettingSchemaItem = this.findItem('mute') as SettingSchemaItem;
                  if (isOn !== this.isToggleOn(item)) {
                    this.commitQuickSetting(item, isOn ? this.toggleOnValue(item) : this.toggleOffValue(item));
                  }
                })
            }
            .width('100%')
            .alignItems(VerticalAlign.Center)
          }

          if (this.findItem('volume') !== undefined) {
            Column({ space: 6 }) {
              Row({ space: 8 }) {
                Text('主音量 (volume)')
                  .fontSize(13)
                  .fontWeight(FontWeight.Medium)
                  .fontColor($r('app.color.text_primary'))
                  .layoutWeight(1)
                Text(`${Math.round(this.volumeValue(this.findItem('volume') as SettingSchemaItem))}`)
                  .fontSize(12)
                  .fontWeight(FontWeight.Medium)
                  .fontColor($r('app.color.text_secondary'))
              }
              .width('100%')
              Slider({
                value: this.volumeValue(this.findItem('volume') as SettingSchemaItem),
                min: (this.findItem('volume') as SettingSchemaItem).min,
                max: this.volumeMax(this.findItem('volume') as SettingSchemaItem),
                step: 1,
                style: SliderStyle.OutSet
              })
                .width('100%')
                .selectedColor($r('app.color.accent'))
                .onChange((value: number, mode: SliderChangeMode): void => {
                  this.volumePreview = value;
                  if (mode === SliderChangeMode.End || mode === SliderChangeMode.Click) {
                    this.commitQuickSetting(this.findItem('volume') as SettingSchemaItem, String(Math.round(value)));
                    this.volumePreview = -1;
                  }
                })
            }
            .width('100%')
          }
        }
        .width('100%')
        .padding(14)
        .backgroundColor($r('app.color.surface_subtle'))
        .borderRadius(18)
        .border({ width: 1, color: $r('app.color.border') })

        Column({ space: 10 }) {
          this.SectionTitle('即时存档')
          ForEach(this.slotList(), (slot: number) => {
            Row({ space: 6 }) {
              Column({ space: 2 }) {
                Text(`槽位 ${slot}`)
                  .fontSize(13)
                  .fontWeight(FontWeight.Medium)
                  .fontColor($r('app.color.text_primary'))
                Text(this.stateForSlot(slot) !== undefined
                  ? this.formatTime((this.stateForSlot(slot) as GameSaveStateEntry).mtimeMs)
                  : '空')
                  .fontSize(11)
                  .fontColor($r('app.color.text_tertiary'))
              }
              .layoutWeight(1)
              .alignItems(HorizontalAlign.Start)

              Button(this.stateBusySlot === slot && this.stateBusyOp === 'save' ? '保存中…' : '存')
                .height(30)
                .padding({ left: 11, right: 11 })
                .fontSize(12)
                .fontWeight(FontWeight.Medium)
                .fontColor($r('app.color.accent_text'))
                .backgroundColor($r('app.color.accent_surface'))
                .borderRadius(999)
                .enabled(this.stateBusySlot === 0)
                .onClick((): void => {
                  this.runStateAction('save', slot);
                })
              Button(this.stateBusySlot === slot && this.stateBusyOp === 'load' ? '读取中…' : '读')
                .height(30)
                .padding({ left: 11, right: 11 })
                .fontSize(12)
                .fontWeight(FontWeight.Medium)
                .fontColor($r('app.color.text_secondary'))
                .backgroundColor($r('app.color.surface'))
                .border({ width: 1, color: $r('app.color.border') })
                .borderRadius(999)
                .enabled(this.stateBusySlot === 0 && this.stateForSlot(slot) !== undefined)
                .onClick((): void => {
                  this.runStateAction('load', slot);
                })
              if (this.stateForSlot(slot) !== undefined) {
                Button(this.stateBusySlot === slot && this.stateBusyOp === 'delete' ? '…' : '删')
                  .height(30)
                  .padding({ left: 10, right: 10 })
                  .fontSize(12)
                  .fontColor($r('app.color.destructive'))
                  .backgroundColor($r('app.color.surface'))
                  .border({ width: 1, color: $r('app.color.border') })
                  .borderRadius(999)
                  .enabled(this.stateBusySlot === 0)
                  .onClick((): void => {
                    this.confirmDeleteSlot(slot);
                  })
              }
            }
            .width('100%')
          }, (slot: number): string => {
            const st: GameSaveStateEntry | undefined = this.stateForSlot(slot);
            return `slot-${slot}-${st !== undefined ? st.mtimeMs : 0}-${this.stateBusySlot === slot ? this.stateBusyOp : ''}`;
          })
          Button(this.showMoreSlots ? '收起 5~8' : '展开更多 5~8')
            .height(30)
            .padding({ left: 12, right: 12 })
            .fontSize(12)
            .fontColor($r('app.color.text_secondary'))
            .backgroundColor($r('app.color.surface'))
            .borderRadius(999)
            .onClick((): void => {
              this.showMoreSlots = !this.showMoreSlots;
            })
        }
        .width('100%')
        .padding(14)
        .backgroundColor($r('app.color.surface_subtle'))
        .borderRadius(18)
        .border({ width: 1, color: $r('app.color.border') })

        // 可折叠极客运行态工具（对等原版 overlay_geek：TAS 输入脚本、线程快照、RenderDoc 抓帧）
        Column({ space: 10 }) {
          Row() {
            Text('极客实时调试（TAS / 线程栈 / 抓帧）')
              .fontSize(13)
              .fontWeight(FontWeight.Bold)
              .fontColor($r('app.color.text_secondary'))
              .layoutWeight(1)
            Text(this.geekExpanded ? '⌄' : '›')
              .fontSize(16)
              .fontColor($r('app.color.text_tertiary'))
          }
          .width('100%')
          .onClick((): void => {
            this.geekExpanded = !this.geekExpanded;
            if (this.geekExpanded) {
              this.refreshGeekStatus();
            }
          })

          if (this.geekExpanded) {
            Row({ space: 6 }) {
              Text('TAS 槽位')
                .fontSize(12)
                .fontColor($r('app.color.text_secondary'))
              ForEach([1, 2, 3, 4], (s: number) => {
                Button(`#${s}`)
                  .height(26)
                  .padding({ left: 10, right: 10 })
                  .fontSize(11)
                  .fontColor(this.tasSelectedSlot === s ? $r('app.color.on_accent') : $r('app.color.text_secondary'))
                  .backgroundColor(this.tasSelectedSlot === s ? $r('app.color.accent') : $r('app.color.surface'))
                  .border({ width: 1, color: $r('app.color.border') })
                  .borderRadius(999)
                  .onClick((): void => {
                    this.tasSelectedSlot = s;
                  })
              }, (s: number): string => `tas_slot_${s}_${this.tasSelectedSlot === s ? 1 : 0}`)
            }
            .width('100%')
            .alignItems(VerticalAlign.Center)

            if (this.tasRecordingSlot > 0 || this.tasReplayingSlot > 0) {
              Text(this.tasRecordingSlot > 0
                ? `正在录制 TAS 输入脚本（槽位 #${this.tasRecordingSlot}）`
                : `正在回放 TAS 输入脚本（槽位 #${this.tasReplayingSlot}）`)
                .fontSize(11)
                .fontColor($r('app.color.accent_text'))
                .width('100%')
            }

            Row({ space: 6 }) {
              Button('录制输入')
                .layoutWeight(1)
                .height(32)
                .fontSize(12)
                .fontColor($r('app.color.text_primary'))
                .backgroundColor($r('app.color.surface'))
                .border({ width: 1, color: $r('app.color.border') })
                .borderRadius(10)
                .onClick((): void => {
                  this.handleGeekAction('tasRecord');
                })
              Button('回放输入')
                .layoutWeight(1)
                .height(32)
                .fontSize(12)
                .fontColor($r('app.color.text_primary'))
                .backgroundColor($r('app.color.surface'))
                .border({ width: 1, color: $r('app.color.border') })
                .borderRadius(10)
                .onClick((): void => {
                  this.handleGeekAction('tasReplay');
                })
              Button('停止')
                .height(32)
                .padding({ left: 12, right: 12 })
                .fontSize(12)
                .fontColor($r('app.color.destructive'))
                .backgroundColor($r('app.color.surface'))
                .border({ width: 1, color: $r('app.color.border') })
                .borderRadius(10)
                .enabled(this.tasRecordingSlot > 0 || this.tasReplayingSlot > 0)
                .onClick((): void => {
                  this.handleGeekAction('tasStop');
                })
            }
            .width('100%')

            Row({ space: 8 }) {
              Button('导出线程快照 (threads.txt)')
                .layoutWeight(1)
                .height(34)
                .fontSize(12)
                .fontColor($r('app.color.text_primary'))
                .backgroundColor($r('app.color.surface'))
                .border({ width: 1, color: $r('app.color.border') })
                .borderRadius(10)
                .onClick((): void => {
                  this.handleGeekAction('threadDump');
                })
              if (this.renderDocAvailable) {
                Button('RenderDoc 抓帧')
                  .height(34)
                  .padding({ left: 10, right: 10 })
                  .fontSize(12)
                  .fontColor($r('app.color.accent_text'))
                  .backgroundColor($r('app.color.accent_surface'))
                  .borderRadius(10)
                  .onClick((): void => {
                    this.handleGeekAction('renderDocCapture');
                  })
              }
            }
            .width('100%')
          }
        }
        .width('100%')
        .padding(14)
        .backgroundColor($r('app.color.surface_subtle'))
        .borderRadius(18)
        .border({ width: 1, color: $r('app.color.border') })

        Column({ space: 10 }) {
          this.SectionTitle('设置与诊断')
          Button('全部单游戏设置')
            .width('100%')
            .height(40)
            .fontSize(13)
            .fontWeight(FontWeight.Medium)
            .fontColor($r('app.color.text_primary'))
            .backgroundColor($r('app.color.surface'))
            .border({ width: 1, color: $r('app.color.border') })
            .borderRadius(14)
            .onClick((): void => {
              this.showingAllSettings = true;
            })
          Button(this.exportingLogs ? '导出中…' : '导出诊断日志')
            .width('100%')
            .height(40)
            .fontSize(13)
            .fontWeight(FontWeight.Medium)
            .fontColor($r('app.color.text_primary'))
            .backgroundColor($r('app.color.surface'))
            .border({ width: 1, color: $r('app.color.border') })
            .borderRadius(14)
            .enabled(!this.exportingLogs)
            .onClick((): void => {
              this.onExportLogs();
            })
        }
        .width('100%')
        .padding(14)
        .backgroundColor($r('app.color.surface_subtle'))
        .borderRadius(18)
        .border({ width: 1, color: $r('app.color.border') })
      }
      .width('100%')
      .padding({ left: 18, right: 18, top: 16, bottom: 24 })
    }
    .width('100%')
    .layoutWeight(1)
    .scrollBar(BarState.Auto)
    .edgeEffect(EdgeEffect.Spring)
  }

  @Builder
  private AllSettingsView() {
    Column({ space: 12 }) {
      Row({ space: 10 }) {
        Button(this.allSettingsInSubpage ? '‹ 返回上一级' : '‹ 返回快捷菜单')
          .height(34)
          .padding({ left: 12, right: 12 })
          .fontSize(13)
          .fontColor($r('app.color.text_secondary'))
          .backgroundColor($r('app.color.surface_subtle'))
          .borderRadius(999)
          .onClick((): void => {
            if (this.allSettingsInSubpage) {
              this.allSettingsBackSerial++;
            } else {
              this.refreshValues();
              this.showingAllSettings = false;
            }
          })
        Text('全部单游戏设置')
          .fontSize(16)
          .fontWeight(FontWeight.Bold)
          .fontColor($r('app.color.text_primary'))
          .maxLines(1)
          .textOverflow({ overflow: TextOverflow.Ellipsis })
          .layoutWeight(1)
      }
      .width('100%')

      Scroll() {
        SchemaSettingsPage({
          scope: this.gamePath,
          categoryFilter: 'all',
          title: '单游戏设置',
          backRequestSerial: this.allSettingsBackSerial,
          onSubpageStateChanged: (inSubpage: boolean): void => {
            if (this.allSettingsInSubpage !== inSubpage) {
              setTimeout((): void => {
                if (this.alive) {
                  this.allSettingsInSubpage = inSubpage;
                }
              }, 0);
            }
          }
        })
      }
      .width('100%')
      .layoutWeight(1)
      .scrollBar(BarState.Auto)
      .edgeEffect(EdgeEffect.Spring)
    }
    .width('100%')
    .height('100%')
    .padding({ left: 18, right: 18, top: 16, bottom: 20 })
  }

  build() {
    Stack() {
      Column()
        .width('100%')
        .height('100%')
        .backgroundColor('#73000000')
        .onClick((): void => {
          this.onClose();
        })

      Row() {
        Blank()
          .layoutWeight(1)
          .height('100%')
          .onClick((): void => {
            this.onClose();
          })

        Column() {
          if (this.showingAllSettings) {
            this.AllSettingsView()
          } else {
            this.QuickView()
          }
        }
        .width(this.drawerWidth())
        .height('100%')
        .padding({ top: 8, bottom: 8 })
        .backgroundColor($r('app.color.glass_dock_tint'))
        .backgroundBlurStyle(fallbackGlassBlurStyle())
        .border({ width: { left: 1 }, color: $r('app.color.glass_border_tint') })
        .shadow({ radius: 24, color: '#40000000', offsetX: -6 })
      }
      .width('100%')
      .height('100%')
    }
    .width('100%')
    .height('100%')
    .bindSheet($$this.gamepadSheetVisible, this.GamepadMapperSheetBuilder(), {
      height: SheetSize.LARGE,
      radius: LengthMetrics.vp(28),
      dragBar: true,
      showClose: false,
      backgroundColor: $r('app.color.surface')
    })
  }
}
