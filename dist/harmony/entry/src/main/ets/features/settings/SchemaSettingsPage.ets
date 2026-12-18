// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
import { LengthMetrics } from '@kit.ArkUI';
import { SectionCard } from '../../components/SectionCard';
import { StatusBanner } from '../../components/StatusBanner';
import {
  fetchSettingsSchema,
  fetchSettingsValues,
  ReadSettingsResult,
  reloadGameSettings,
  resetScopeSettings,
  ResetSettingsResult,
  SettingBoxOption,
  SettingSchemaItem,
  SettingSchemaSection,
  SettingsSchemaResult,
  SettingValueEntry,
  SettingWordOption,
  updateSettingValue,
  WriteSettingResult
} from '../../native/NativeBridge';
import { showConfirmDialog, showInfoDialog, showToastMessage } from '../../services/DialogService';
import { VpadLayoutOverlay } from '../session/VpadLayoutOverlay';
import { GamepadMapperSheet } from './GamepadMapperSheet';
import { getSettingBriefHelp } from './SettingBriefs';

export type SettingCategoryFilter = 'general' | 'graphics' | 'controls' | 'geek' | 'basic' | 'all';

interface SubpageGroupEntry {
  sectionName: string;
  pageName: string;
  pageLabel: string;
  items: SettingSchemaItem[];
  changedCount: number;
}

interface FilteredSectionEntry {
  name: string;
  label: string;
  directItems: SettingSchemaItem[];
  subpages: SubpageGroupEntry[];
}

type EditorSheetMode = 'none' | 'words' | 'input' | 'boxes' | 'toggle' | 'slider' | 'gamepadMap' | 'vpadLayout';

@Component
export struct SchemaSettingsPage {
  @Prop scope: string = 'global';
  @Prop categoryFilter: SettingCategoryFilter = 'all';
  @Prop title: string = '';
  @Prop @Watch('onExternalReload') reloadSerial: number = 0;
  @Prop @Watch('onExternalBack') backRequestSerial: number = 0;
  onSubpageStateChanged: (inSubpage: boolean) => void = (_inSubpage: boolean): void => {};
  onChangedCountUpdate: (count: number) => void = (_count: number): void => {};

  @State private sections: SettingSchemaSection[] = [];
  @State private isGameScope: boolean = false;
  @State private values: Record<string, SettingValueEntry> = {};
  @State private changedCount: number = 0;
  @State private loading: boolean = true;
  @State private loadError: string = '';

  @State private searchText: string = '';
  @State private activeSubpageSection: string = '';
  @State private activeSubpageName: string = '';
  @State private activeSubpageLabel: string = '';

  // 滑块实时拖拽预览（key -> 临时标签）
  @State private sliderPreviewKey: string = '';
  @State private sliderPreviewValue: number = 0;

  // 底部编辑 Sheet 状态
  @State private sheetVisible: boolean = false;
  @State private sheetMode: EditorSheetMode = 'none';
  @State private editingItem: SettingSchemaItem | undefined = undefined;
  @State private inputDraft: string = '';
  @State private inputError: string = '';
  @State private boxesDraft: string[] = [];
  private alive: boolean = false;

  aboutToAppear(): void {
    this.alive = true;
    this.loadAll();
  }

  aboutToDisappear(): void {
    this.alive = false;
  }

  private emitChangedCountDeferred(count: number): void {
    setTimeout((): void => {
      if (this.alive) {
        this.onChangedCountUpdate(count);
      }
    }, 0);
  }

  private emitSubpageDeferred(inSubpage: boolean): void {
    setTimeout((): void => {
      if (this.alive) {
        this.onSubpageStateChanged(inSubpage);
      }
    }, 0);
  }

  private onExternalReload(): void {
    if (this.reloadSerial > 0) {
      this.loadAll();
    }
  }

  private onExternalBack(): void {
    if (this.backRequestSerial > 0 && this.activeSubpageName.length > 0) {
      this.exitSubpage();
    }
  }

  private loadAll(): void {
    this.loading = true;
    this.loadError = '';
    const schemaRes: SettingsSchemaResult = fetchSettingsSchema(this.scope);
    if (!schemaRes.ok) {
      this.loading = false;
      this.loadError = schemaRes.message.length > 0 ? schemaRes.message : '读取设置列表失败。';
      return;
    }
    this.sections = schemaRes.sections;
    this.isGameScope = schemaRes.isGame || this.scope !== 'global';

    const valRes: ReadSettingsResult = fetchSettingsValues(this.scope);
    if (!valRes.ok) {
      this.loading = false;
      this.loadError = valRes.message.length > 0 ? valRes.message : '读取当前设置值失败。';
      return;
    }
    this.values = valRes.values;
    this.changedCount = valRes.changedCount;
    this.emitChangedCountDeferred(this.changedCount);
    this.loading = false;
  }

  private reloadValuesOnly(): void {
    const valRes: ReadSettingsResult = fetchSettingsValues(this.scope);
    if (valRes.ok) {
      this.values = valRes.values;
      this.changedCount = valRes.changedCount;
      this.emitChangedCountDeferred(this.changedCount);
    }
  }

  private enterSubpage(sectionName: string, pageName: string, pageLabel: string): void {
    this.activeSubpageSection = sectionName;
    this.activeSubpageName = pageName;
    this.activeSubpageLabel = pageLabel;
    this.emitSubpageDeferred(true);
  }

  private exitSubpage(): void {
    this.activeSubpageSection = '';
    this.activeSubpageName = '';
    this.activeSubpageLabel = '';
    this.emitSubpageDeferred(false);
  }

  private matchesCategory(item: SettingSchemaItem): boolean {
    if (this.categoryFilter === 'all') {
      return true;
    }
    if (this.categoryFilter === 'basic') {
      return item.basicCategory === 'general' ||
        item.basicCategory === 'graphics' ||
        item.basicCategory === 'controls';
    }
    return item.basicCategory === this.categoryFilter;
  }

  private matchesSearch(item: SettingSchemaItem): boolean {
    const q: string = this.searchText.trim().toLowerCase();
    if (q.length === 0) {
      return true;
    }
    return item.label.toLowerCase().includes(q);
  }

  private getValueEntry(item: SettingSchemaItem): SettingValueEntry {
    const existing: SettingValueEntry | undefined = this.values[item.key];
    if (existing !== undefined) {
      return existing;
    }
    return {
      raw: item.defaultValue,
      effectiveRaw: item.defaultValue,
      shown: item.defaultLabel.length > 0 ? item.defaultLabel : item.defaultValue,
      isDefault: true,
      inherited: this.isGameScope
    };
  }

  private isItemModified(item: SettingSchemaItem): boolean {
    const entry: SettingValueEntry = this.getValueEntry(item);
    return !entry.isDefault;
  }

  private isToggleWords(item: SettingSchemaItem): boolean {
    if (item.kind !== 'words' || item.open || item.words.length !== 2) {
      return false;
    }
    const v0: string = item.words[0].value.toLowerCase();
    const v1: string = item.words[1].value.toLowerCase();
    const l0: string = item.words[0].label.toLowerCase();
    const l1: string = item.words[1].label.toLowerCase();
    const boolPair: boolean =
      (v0 === '0' && v1 === '1') ||
      (v0 === '1' && v1 === '0') ||
      (v0 === 'false' && v1 === 'true') ||
      (v0 === 'true' && v1 === 'false') ||
      (v0 === 'off' && v1 === 'on') ||
      (v0 === 'on' && v1 === 'off') ||
      (v0 === 'no' && v1 === 'yes') ||
      (v0 === 'yes' && v1 === 'no') ||
      (l0 === '关' && l1 === '开') ||
      (l0 === '关闭' && l1 === '开启') ||
      (l0 === '否' && l1 === '是');
    return boolPair;
  }

  private toggleOnOption(item: SettingSchemaItem): SettingWordOption {
    const v0: string = item.words[0].value.toLowerCase();
    if (v0 === '1' || v0 === 'true' || v0 === 'on' || v0 === 'yes') {
      return item.words[0];
    }
    return item.words[1];
  }

  private toggleOffOption(item: SettingSchemaItem): SettingWordOption {
    const v0: string = item.words[0].value.toLowerCase();
    if (v0 === '1' || v0 === 'true' || v0 === 'on' || v0 === 'yes') {
      return item.words[1];
    }
    return item.words[0];
  }

  private isToggleOn(item: SettingSchemaItem): boolean {
    const entry: SettingValueEntry = this.getValueEntry(item);
    const onOpt: SettingWordOption = this.toggleOnOption(item);
    const currentRaw: string =
      entry.effectiveRaw.length > 0
        ? entry.effectiveRaw
        : (entry.raw.length > 0 ? entry.raw : item.defaultValue);
    return currentRaw === onOpt.value || entry.shown === onOpt.label;
  }

  private commitSetting(item: SettingSchemaItem, newValue: string | null): void {
    const res: WriteSettingResult = updateSettingValue(this.scope, item.key, newValue);
    if (!res.ok) {
      showToastMessage(this.getUIContext(), res.message.length > 0 ? res.message : '保存设置失败。');
      return;
    }
    if (this.isGameScope) {
      reloadGameSettings();
    }
    // 拷贝一份新的 Record 以触发 @State 刷新
    const nextValues: Record<string, SettingValueEntry> = {};
    const keys: string[] = Object.keys(this.values);
    for (let i: number = 0; i < keys.length; i++) {
      const k: string = keys[i];
      nextValues[k] = this.values[k];
    }
    nextValues[item.key] = {
      raw: res.raw,
      effectiveRaw: res.effectiveRaw.length > 0 ? res.effectiveRaw : (res.raw.length > 0 ? res.raw : item.defaultValue),
      shown: res.shown,
      isDefault: res.isDefault,
      inherited: this.isGameScope && res.isDefault
    };
    this.values = nextValues;
    this.changedCount = res.changedCount;
    this.emitChangedCountDeferred(this.changedCount);
    if (res.needsRecompile === true) {
      const hint: string = res.recompileHint.length > 0
        ? res.recompileHint
        : '已自动安装内置帧率补丁。请返回游戏详情菜单执行一次「重新编译」以生效，之后切换 30 / 45 / 60 帧均无需再次重编译。';
      showInfoDialog(this.getUIContext(), '需要重新编译一次', hint, '知道了');
    }
  }

  private resetSingleItem(item: SettingSchemaItem): void {
    if (item.disabled || !this.isItemModified(item)) {
      return;
    }
    this.commitSetting(item, null);
    showToastMessage(
      this.getUIContext(),
      this.isGameScope ? `已恢复「${item.label}」跟随全局` : `已恢复「${item.label}」为默认值`
    );
  }

  private collectCategoryItems(): SettingSchemaItem[] {
    const list: SettingSchemaItem[] = [];
    for (let i: number = 0; i < this.sections.length; i++) {
      const sec: SettingSchemaSection = this.sections[i];
      for (let j: number = 0; j < sec.items.length; j++) {
        if (this.matchesCategory(sec.items[j])) {
          list.push(sec.items[j]);
        }
      }
    }
    return list;
  }

  private categoryChangedCount(): number {
    const list: SettingSchemaItem[] = this.collectCategoryItems();
    let count: number = 0;
    for (let i: number = 0; i < list.length; i++) {
      if (this.isItemModified(list[i])) {
        count++;
      }
    }
    return count;
  }

  private confirmResetCurrentCategory(): void {
    const isFullReset: boolean = this.categoryFilter === 'all';
    const titleText: string = isFullReset
      ? (this.isGameScope ? '全部恢复跟随全局' : '恢复全部默认设置')
      : (this.isGameScope ? '恢复本页设置跟随全局' : '恢复本类默认设置');
    const msgText: string = isFullReset
      ? (this.isGameScope ? '将清除此游戏的全部独立覆盖项，全部恢复跟随全局设置。' : '将把所有全局设置恢复为出厂默认值。')
      : (this.isGameScope ? '将清除本分类下此游戏的独立覆盖项，恢复跟随全局设置。' : '将把本分类下所有已修改的设置恢复为默认值。');

    showConfirmDialog(
      this.getUIContext(),
      titleText,
      msgText,
      '确认恢复',
      (): void => {
        if (isFullReset) {
          const res: ResetSettingsResult = resetScopeSettings(this.scope);
          if (!res.ok) {
            showToastMessage(this.getUIContext(), res.message.length > 0 ? res.message : '重置失败。');
            return;
          }
          if (this.isGameScope) {
            reloadGameSettings();
          }
          this.reloadValuesOnly();
          showToastMessage(this.getUIContext(), res.message.length > 0 ? res.message : '已恢复默认设置。');
          return;
        }
        const items: SettingSchemaItem[] = this.collectCategoryItems();
        let resetCnt: number = 0;
        for (let i: number = 0; i < items.length; i++) {
          if (this.isItemModified(items[i])) {
            const r: WriteSettingResult = updateSettingValue(this.scope, items[i].key, null);
            if (r.ok) {
              resetCnt++;
            }
          }
        }
        if (this.isGameScope) {
          reloadGameSettings();
        }
        this.reloadValuesOnly();
        showToastMessage(
          this.getUIContext(),
          resetCnt > 0 ? `已恢复 ${resetCnt} 项设置。` : '当前分类没有需要恢复的修改项。'
        );
      },
      true
    );
  }

  private buildFilteredSections(): FilteredSectionEntry[] {
    const searching: boolean = this.searchText.trim().length > 0;
    const result: FilteredSectionEntry[] = [];
    for (let i: number = 0; i < this.sections.length; i++) {
      const sec: SettingSchemaSection = this.sections[i];
      const directItems: SettingSchemaItem[] = [];
      const subpageMap: Map<string, SubpageGroupEntry> = new Map<string, SubpageGroupEntry>();
      const subpageOrder: string[] = [];

      for (let j: number = 0; j < sec.items.length; j++) {
        const it: SettingSchemaItem = sec.items[j];
        if (!this.matchesCategory(it)) {
          continue;
        }
        if (!this.matchesSearch(it)) {
          continue;
        }
        if (searching || it.page.length === 0) {
          directItems.push(it);
        } else {
          const existing: SubpageGroupEntry | undefined = subpageMap.get(it.page);
          if (existing !== undefined) {
            existing.items.push(it);
            if (this.isItemModified(it)) {
              existing.changedCount++;
            }
          } else {
            const entry: SubpageGroupEntry = {
              sectionName: sec.name,
              pageName: it.page,
              pageLabel: it.pageLabel.length > 0 ? it.pageLabel : it.page,
              items: [it],
              changedCount: this.isItemModified(it) ? 1 : 0
            };
            subpageMap.set(it.page, entry);
            subpageOrder.push(it.page);
          }
        }
      }

      const subpages: SubpageGroupEntry[] = [];
      for (let k: number = 0; k < subpageOrder.length; k++) {
        const grp: SubpageGroupEntry | undefined = subpageMap.get(subpageOrder[k]);
        if (grp !== undefined) {
          subpages.push(grp);
        }
      }

      if (directItems.length > 0 || subpages.length > 0) {
        result.push({
          name: sec.name,
          label: sec.label,
          directItems: directItems,
          subpages: subpages
        });
      }
    }
    return result;
  }

  private filteredSectionKey(sec: FilteredSectionEntry): string {
    const q: string = this.searchText.trim().toLowerCase();
    const parts: string[] = [sec.name, q, `${sec.directItems.length}`, `${sec.subpages.length}`];
    for (let i: number = 0; i < sec.directItems.length; i++) {
      parts.push(sec.directItems[i].key);
    }
    for (let i: number = 0; i < sec.subpages.length; i++) {
      parts.push(`${sec.subpages[i].pageName}:${sec.subpages[i].changedCount}`);
    }
    return parts.join('|');
  }

  private activeSubpageItems(): SettingSchemaItem[] {
    const items: SettingSchemaItem[] = [];
    for (let i: number = 0; i < this.sections.length; i++) {
      const sec: SettingSchemaSection = this.sections[i];
      if (this.activeSubpageSection.length > 0 && sec.name !== this.activeSubpageSection) {
        continue;
      }
      for (let j: number = 0; j < sec.items.length; j++) {
        const it: SettingSchemaItem = sec.items[j];
        if (it.page === this.activeSubpageName && this.matchesCategory(it)) {
          items.push(it);
        }
      }
    }
    return items;
  }

  private openWordsSheet(item: SettingSchemaItem): void {
    this.editingItem = item;
    this.inputDraft = this.getValueEntry(item).raw;
    this.inputError = '';
    this.sheetMode = 'words';
    this.sheetVisible = true;
  }

  private isVisualGamepadKey(key: string): boolean {
    if (key === 'gamepad_map') {
      return true;
    }
    if (key.startsWith('gamepad_p') && (key.endsWith('_map') || key.endsWith('_device'))) {
      return true;
    }
    return false;
  }

  private openGamepadMapperSheet(item: SettingSchemaItem): void {
    this.editingItem = item;
    this.inputError = '';
    this.sheetMode = 'gamepadMap';
    this.sheetVisible = true;
  }

  private openVpadLayoutSheet(): void {
    this.editingItem = undefined;
    this.inputError = '';
    this.sheetMode = 'vpadLayout';
    this.sheetVisible = true;
  }

  private openInputSheet(item: SettingSchemaItem): void {
    if (this.isVisualGamepadKey(item.key)) {
      this.openGamepadMapperSheet(item);
      return;
    }
    this.editingItem = item;
    const entry: SettingValueEntry = this.getValueEntry(item);
    this.inputDraft = item.kind === 'secret' ? '' : (entry.raw.length > 0 ? entry.raw : item.defaultValue);
    this.inputError = '';
    this.sheetMode = 'input';
    this.sheetVisible = true;
  }

  private isBitmaskBoxes(item: SettingSchemaItem): boolean {
    return item.numberType === 'int';
  }

  private parseBoxTokens(raw: string): string[] {
    if (raw.trim().length === 0) {
      return [];
    }
    const parts: string[] = raw.split(/[,\s]+/);
    const out: string[] = [];
    for (let i: number = 0; i < parts.length; i++) {
      const token: string = parts[i].trim();
      if (token.length > 0 && out.indexOf(token) < 0) {
        out.push(token);
      }
    }
    return out;
  }

  private parseBoxesSelection(item: SettingSchemaItem, raw: string): string[] {
    if (this.isBitmaskBoxes(item)) {
      const trimmed: string = raw.trim();
      const parsed: number = trimmed.length > 0 ? Number(trimmed) : 0;
      const mask: number = Number.isInteger(parsed) && parsed > 0 ? parsed : 0;
      if (mask === 0) {
        return [];
      }
      const out: string[] = [];
      for (let i: number = 0; i < item.boxes.length; i++) {
        const box: SettingBoxOption = item.boxes[i];
        const bit: number = Number(box.value);
        if (Number.isInteger(bit) && bit > 0 && (mask & bit) !== 0) {
          out.push(box.value);
        }
      }
      return out;
    }
    return this.parseBoxTokens(raw);
  }

  private encodeBoxesSelection(item: SettingSchemaItem, selected: string[]): string | null {
    if (selected.length === 0) {
      return null;
    }
    if (this.isBitmaskBoxes(item)) {
      let mask: number = 0;
      for (let i: number = 0; i < selected.length; i++) {
        const bit: number = Number(selected[i]);
        if (Number.isInteger(bit) && bit > 0) {
          mask = mask | bit;
        }
      }
      return mask === 0 ? null : String(mask);
    }
    return selected.join(',');
  }

  private visibleWordOptions(item: SettingSchemaItem): SettingWordOption[] {
    if (!this.isGameScope) {
      return item.words;
    }
    const out: SettingWordOption[] = [];
    for (let i: number = 0; i < item.words.length; i++) {
      const opt: SettingWordOption = item.words[i];
      if (i === 0 && opt.value.length === 0) {
        continue;
      }
      out.push(opt);
    }
    return out;
  }

  private hasExactDefaultWordOption(item: SettingSchemaItem): boolean {
    for (let i: number = 0; i < item.words.length; i++) {
      if (item.words[i].value === item.defaultValue) {
        return true;
      }
    }
    return false;
  }

  private isWordOptionSelected(item: SettingSchemaItem, opt: SettingWordOption): boolean {
    const entry: SettingValueEntry = this.getValueEntry(item);
    if (this.isGameScope) {
      return !entry.isDefault && entry.raw === opt.value;
    }
    if (entry.isDefault) {
      if (this.hasExactDefaultWordOption(item)) {
        return opt.value === item.defaultValue;
      }
      return opt.value.length === 0;
    }
    return entry.raw === opt.value;
  }

  private openBoxesSheet(item: SettingSchemaItem): void {
    this.editingItem = item;
    const entry: SettingValueEntry = this.getValueEntry(item);
    const raw: string = entry.raw.length > 0 ? entry.raw : item.defaultValue;
    this.boxesDraft = this.parseBoxesSelection(item, raw);
    this.sheetMode = 'boxes';
    this.sheetVisible = true;
  }

  private openToggleSheet(item: SettingSchemaItem): void {
    this.editingItem = item;
    this.inputError = '';
    this.sheetMode = 'toggle';
    this.sheetVisible = true;
  }

  private openSliderSheet(item: SettingSchemaItem): void {
    this.editingItem = item;
    this.sliderPreviewKey = '';
    this.sheetMode = 'slider';
    this.sheetVisible = true;
  }

  private openDetailSheet(item: SettingSchemaItem): void {
    if (this.isToggleWords(item)) {
      this.openToggleSheet(item);
    } else if (item.kind === 'slider') {
      this.openSliderSheet(item);
    } else if (item.kind === 'words') {
      this.openWordsSheet(item);
    } else if (item.kind === 'boxes') {
      this.openBoxesSheet(item);
    } else {
      this.openInputSheet(item);
    }
  }

  private briefText(item: SettingSchemaItem): string {
    return getSettingBriefHelp(item.key, item.help);
  }

  private closeSheet(): void {
    this.sheetVisible = false;
    this.sheetMode = 'none';
    this.editingItem = undefined;
    this.inputError = '';
    this.sliderPreviewKey = '';
  }

  private submitInputDraft(): void {
    if (this.editingItem === undefined) {
      return;
    }
    const item: SettingSchemaItem = this.editingItem;
    const trimmed: string = this.inputDraft.trim();
    if (item.kind === 'number') {
      if (trimmed.length === 0) {
        this.inputError = '请输入有效数值。';
        return;
      }
      const parsed: number = Number(trimmed);
      if (!Number.isFinite(parsed)) {
        this.inputError = '格式错误，请输入合法数字。';
        return;
      }
      if (item.numberType === 'int' && !Number.isInteger(parsed)) {
        this.inputError = '此项仅支持整数。';
        return;
      }
      if (item.max > item.min && (parsed < item.min || parsed > item.max)) {
        this.inputError = `数值范围应为 ${item.min} ~ ${item.max}。`;
        return;
      }
      this.commitSetting(item, String(parsed));
      this.closeSheet();
      return;
    }
    this.commitSetting(item, trimmed);
    this.closeSheet();
  }

  private stepNumberItem(item: SettingSchemaItem, deltaSign: number): void {
    const entry: SettingValueEntry = this.getValueEntry(item);
    const rawStr: string = entry.raw.length > 0 ? entry.raw : item.defaultValue;
    const current: number = Number(rawStr);
    const baseVal: number = Number.isFinite(current) ? current : (item.min > 0 ? item.min : 0);
    const step: number = item.numberType === 'float' ? 0.1 : 1;
    let next: number = baseVal + deltaSign * step;
    if (item.numberType === 'float') {
      next = Math.round(next * 100) / 100;
    } else {
      next = Math.round(next);
    }
    if (item.max > item.min) {
      if (next < item.min) {
        next = item.min;
      } else if (next > item.max) {
        next = item.max;
      }
    }
    this.commitSetting(item, String(next));
  }

  private sliderCurrentNumericValue(item: SettingSchemaItem): number {
    if (this.sliderPreviewKey === item.key) {
      return this.sliderPreviewValue;
    }
    const entry: SettingValueEntry = this.getValueEntry(item);
    const rawStr: string = entry.raw.length > 0 ? entry.raw : item.defaultValue;
    if (item.words.length >= 2) {
      for (let i: number = 0; i < item.words.length; i++) {
        if (item.words[i].value === rawStr || item.words[i].label === entry.shown) {
          return i;
        }
      }
      return 0;
    }
    const parsed: number = Number(rawStr);
    if (Number.isFinite(parsed)) {
      return parsed;
    }
    return item.min;
  }

  private sliderDisplayText(item: SettingSchemaItem): string {
    if (this.sliderPreviewKey === item.key) {
      if (item.words.length >= 2) {
        const idx: number = Math.max(0, Math.min(item.words.length - 1, Math.round(this.sliderPreviewValue)));
        return item.words[idx].label;
      }
      return item.numberType === 'float'
        ? this.sliderPreviewValue.toFixed(1)
        : String(Math.round(this.sliderPreviewValue));
    }
    const entry: SettingValueEntry = this.getValueEntry(item);
    return entry.shown.length > 0 ? entry.shown : entry.raw;
  }

  private displayValueSummary(item: SettingSchemaItem): string {
    const entry: SettingValueEntry = this.getValueEntry(item);
    if (item.kind === 'secret') {
      return entry.raw.length > 0 ? '••••••••' : '未设置';
    }
    if (item.kind === 'boxes') {
      const tokens: string[] = this.parseBoxesSelection(
        item,
        entry.raw.length > 0 ? entry.raw : item.defaultValue
      );
      if (tokens.length === 0) {
        return entry.shown.length > 0 ? entry.shown : '未选择';
      }
      return entry.shown.length > 0 ? entry.shown : `已选 ${tokens.length} 项`;
    }
    const shown: string = entry.shown.length > 0 ? entry.shown : (entry.raw.length > 0 ? entry.raw : item.defaultLabel);
    if (this.isGameScope && entry.isDefault) {
      return shown.length > 0 ? `跟随全局 (${shown})` : '跟随全局';
    }
    return shown.length > 0 ? shown : '默认';
  }

  @Builder
  private EditorSheetBuilder() {
    if (this.sheetMode === 'vpadLayout') {
      VpadLayoutOverlay({
        liveInGame: false,
        scope: this.scope,
        onExit: (): void => {
          this.closeSheet();
        },
        onSaved: (): void => {
          this.reloadValuesOnly();
          this.closeSheet();
        }
      })
    } else if (this.sheetMode === 'gamepadMap' && this.editingItem !== undefined) {
      GamepadMapperSheet({
        settingKey: this.editingItem.key,
        title: this.editingItem.label,
        currentRaw: this.getValueEntry(this.editingItem).raw,
        isGameScope: this.isGameScope,
        onSave: (newVal: string | null): void => {
          if (this.editingItem !== undefined) {
            this.commitSetting(this.editingItem, newVal);
          }
          this.closeSheet();
        },
        onClose: (): void => {
          this.closeSheet();
        }
      })
    } else {
      this.StandardEditorSheetBody()
    }
  }

  @Builder
  private StandardEditorSheetBody() {
    Column({ space: 14 }) {
      if (this.editingItem !== undefined) {
        Row() {
          Column({ space: 2 }) {
            Text(this.editingItem.label)
              .fontSize(18)
              .fontWeight(FontWeight.Bold)
              .fontColor($r('app.color.text_primary'))
              .maxLines(2)
          }
          .layoutWeight(1)
          .alignItems(HorizontalAlign.Start)

          Button('关闭')
            .height(32)
            .fontSize(13)
            .fontColor($r('app.color.text_secondary'))
            .backgroundColor($r('app.color.surface_subtle'))
            .borderRadius(16)
            .onClick((): void => this.closeSheet())
        }
        .width('100%')
        .alignItems(VerticalAlign.Top)

        if (this.editingItem.help.length > 0) {
          Scroll() {
            Text(this.editingItem.help)
              .fontSize(13)
              .lineHeight(19)
              .fontColor($r('app.color.text_secondary'))
              .width('100%')
          }
          .width('100%')
          .constraintSize({ maxHeight: 150 })
          .scrollBar(BarState.Auto)
          .padding(12)
          .backgroundColor($r('app.color.surface_subtle'))
          .borderRadius(12)
        }

        if (this.sheetMode === 'words') {
          Scroll() {
            Column({ space: 8 }) {
              if (this.isGameScope) {
                this.wordOptionRow(
                  this.editingItem,
                  null,
                  '跟随全局',
                  (this.editingItem.inheritedLabel.length > 0 ? this.editingItem.inheritedLabel : this.editingItem.defaultLabel).length > 0
                    ? `全局：${this.editingItem.inheritedLabel.length > 0 ? this.editingItem.inheritedLabel : this.editingItem.defaultLabel}`
                    : '',
                  this.getValueEntry(this.editingItem).isDefault
                )
              }
              ForEach(this.visibleWordOptions(this.editingItem), (opt: SettingWordOption) => {
                this.wordOptionRow(
                  this.editingItem!,
                  opt.value,
                  opt.label,
                  opt.value === this.editingItem!.defaultValue ? '默认' : '',
                  this.isWordOptionSelected(this.editingItem!, opt)
                )
              }, (opt: SettingWordOption) => `${opt.value}_${opt.label}`)

              if (this.editingItem.open) {
                Column({ space: 8 }) {
                  Text('自定义值')
                    .fontSize(13)
                    .fontWeight(FontWeight.Medium)
                    .fontColor($r('app.color.text_secondary'))
                    .width('100%')
                  Row({ space: 8 }) {
                    TextInput({ text: this.inputDraft, placeholder: '输入自定义值…' })
                      .layoutWeight(1)
                      .height(42)
                      .fontSize(14)
                      .backgroundColor($r('app.color.surface_subtle'))
                      .borderRadius(12)
                      .onChange((val: string): void => {
                        this.inputDraft = val;
                      })
                    Button('应用')
                      .height(42)
                      .fontSize(14)
                      .fontColor($r('app.color.on_accent'))
                      .backgroundColor($r('app.color.accent'))
                      .borderRadius(12)
                      .onClick((): void => {
                        if (this.editingItem !== undefined) {
                          this.commitSetting(this.editingItem, this.inputDraft.trim());
                          this.closeSheet();
                        }
                      })
                  }
                  .width('100%')
                }
                .width('100%')
                .padding({ top: 8 })
              }
            }
            .width('100%')
            .padding({ bottom: 16 })
          }
          .layoutWeight(1)
          .scrollBar(BarState.Auto)
        } else if (this.sheetMode === 'input') {
          Column({ space: 12 }) {
            TextInput({
              text: this.inputDraft,
              placeholder: this.editingItem.kind === 'secret' ? '输入新值（将脱敏显示）' : '请输入内容…'
            })
              .width('100%')
              .height(46)
              .fontSize(15)
              .type(
                this.editingItem.kind === 'secret'
                  ? InputType.Password
                  : (this.editingItem.kind === 'number' ? InputType.NUMBER_DECIMAL : InputType.Normal)
              )
              .backgroundColor($r('app.color.surface_subtle'))
              .borderRadius(14)
              .onChange((val: string): void => {
                this.inputDraft = val;
                this.inputError = '';
              })

            if (this.editingItem.kind === 'number' && this.editingItem.max > this.editingItem.min) {
              Text(`允许范围：${this.editingItem.min} ~ ${this.editingItem.max}`)
                .fontSize(12)
                .fontColor($r('app.color.text_tertiary'))
                .width('100%')
            }
            if (this.inputError.length > 0) {
              Text(this.inputError)
                .fontSize(12)
                .fontColor($r('app.color.destructive'))
                .width('100%')
            }

            Row({ space: 10 }) {
              if (this.isItemModified(this.editingItem)) {
                Button(this.isGameScope ? '恢复跟随全局' : '恢复默认')
                  .layoutWeight(1)
                  .height(44)
                  .fontSize(14)
                  .fontColor($r('app.color.text_secondary'))
                  .backgroundColor($r('app.color.surface_subtle'))
                  .borderRadius(999)
                  .onClick((): void => {
                    if (this.editingItem !== undefined) {
                      this.commitSetting(this.editingItem, null);
                      this.closeSheet();
                    }
                  })
              }
              Button('保存')
                .layoutWeight(1)
                .height(44)
                .fontSize(15)
                .fontWeight(FontWeight.Medium)
                .fontColor($r('app.color.on_accent'))
                .backgroundColor($r('app.color.accent'))
                .borderRadius(999)
                .onClick((): void => this.submitInputDraft())
            }
            .width('100%')
          }
          .width('100%')
        } else if (this.sheetMode === 'boxes') {
          Scroll() {
            Column({ space: 8 }) {
              ForEach(this.editingItem.boxes, (box: SettingBoxOption) => {
                Row({ space: 12 }) {
                  Checkbox()
                    .select(this.boxesDraft.indexOf(box.value) >= 0)
                    .selectedColor($r('app.color.accent'))
                    .onChange((checked: boolean): void => {
                      const next: string[] = this.boxesDraft.slice();
                      const idx: number = next.indexOf(box.value);
                      if (checked && idx < 0) {
                        next.push(box.value);
                      } else if (!checked && idx >= 0) {
                        next.splice(idx, 1);
                      }
                      this.boxesDraft = next;
                    })
                  Column({ space: 2 }) {
                    Text(box.label)
                      .fontSize(15)
                      .fontWeight(FontWeight.Medium)
                      .fontColor($r('app.color.text_primary'))
                    if (box.about.length > 0) {
                      Text(box.about)
                        .fontSize(12)
                        .fontColor($r('app.color.text_tertiary'))
                    }
                  }
                  .layoutWeight(1)
                  .alignItems(HorizontalAlign.Start)
                }
                .width('100%')
                .padding({ left: 12, right: 12, top: 10, bottom: 10 })
                .backgroundColor($r('app.color.surface_subtle'))
                .borderRadius(14)
              }, (box: SettingBoxOption) => box.value)
            }
            .width('100%')
            .padding({ bottom: 12 })
          }
          .layoutWeight(1)
          .scrollBar(BarState.Auto)

          Row({ space: 10 }) {
            if (this.isItemModified(this.editingItem)) {
              Button(this.isGameScope ? '跟随全局' : '恢复默认')
                .layoutWeight(1)
                .height(44)
                .fontSize(14)
                .fontColor($r('app.color.text_secondary'))
                .backgroundColor($r('app.color.surface_subtle'))
                .borderRadius(999)
                .onClick((): void => {
                  if (this.editingItem !== undefined) {
                    this.commitSetting(this.editingItem, null);
                    this.closeSheet();
                  }
                })
            }
            Button('保存选择')
              .layoutWeight(1)
              .height(44)
              .fontSize(15)
              .fontWeight(FontWeight.Medium)
              .fontColor($r('app.color.on_accent'))
              .backgroundColor($r('app.color.accent'))
              .borderRadius(999)
              .onClick((): void => {
                if (this.editingItem !== undefined) {
                  this.commitSetting(
                    this.editingItem,
                    this.encodeBoxesSelection(this.editingItem, this.boxesDraft)
                  );
                  this.closeSheet();
                }
              })
          }
          .width('100%')
        } else if (this.sheetMode === 'toggle') {
          this.ToggleDetailBody(this.editingItem!)
        } else if (this.sheetMode === 'slider') {
          this.SliderDetailBody(this.editingItem!)
        }
      }
    }
    .width('100%')
    .height('100%')
    .padding({ left: 20, right: 20, top: 16, bottom: 20 })
    .backgroundColor($r('app.color.surface'))
  }

  @Builder
  private ToggleDetailBody(item: SettingSchemaItem) {
    Column({ space: 12 }) {
      Row({ space: 12 }) {
        Column({ space: 2 }) {
          Text('当前状态')
            .fontSize(13)
            .fontColor($r('app.color.text_tertiary'))
          Text(this.isToggleOn(item) ? this.toggleOnOption(item).label : this.toggleOffOption(item).label)
            .fontSize(16)
            .fontWeight(FontWeight.Medium)
            .fontColor($r('app.color.text_primary'))
        }
        .layoutWeight(1)
        .alignItems(HorizontalAlign.Start)

        Toggle({ type: ToggleType.Switch, isOn: this.isToggleOn(item) })
          .selectedColor($r('app.color.accent'))
          .enabled(!item.disabled)
          .onChange((isOn: boolean): void => {
            if (item.disabled || isOn === this.isToggleOn(item)) {
              return;
            }
            const target: SettingWordOption = isOn ? this.toggleOnOption(item) : this.toggleOffOption(item);
            this.commitSetting(item, target.value);
          })
      }
      .width('100%')
      .padding({ left: 14, right: 14, top: 12, bottom: 12 })
      .backgroundColor($r('app.color.surface_subtle'))
      .borderRadius(14)
      .alignItems(VerticalAlign.Center)

      if (this.isItemModified(item) && !item.disabled) {
        Button(this.isGameScope ? '恢复跟随全局' : '恢复默认')
          .width('100%')
          .height(44)
          .fontSize(14)
          .fontColor($r('app.color.text_secondary'))
          .backgroundColor($r('app.color.surface_subtle'))
          .borderRadius(999)
          .onClick((): void => {
            this.resetSingleItem(item);
            this.closeSheet();
          })
      }
    }
    .width('100%')
  }

  @Builder
  private SliderDetailBody(item: SettingSchemaItem) {
    Column({ space: 14 }) {
      Row({ space: 10 }) {
        Text('当前值')
          .fontSize(13)
          .fontColor($r('app.color.text_tertiary'))
          .layoutWeight(1)
        Text(this.sliderDisplayText(item))
          .fontSize(15)
          .fontWeight(FontWeight.Medium)
          .fontColor($r('app.color.accent_text'))
      }
      .width('100%')

      Slider({
        value: this.sliderCurrentNumericValue(item),
        min: item.words.length >= 2 ? 0 : item.min,
        max: item.words.length >= 2 ? item.words.length - 1 : (item.max > item.min ? item.max : 100),
        step: item.words.length >= 2 ? 1 : (item.numberType === 'float' ? 0.1 : 1)
      })
        .width('100%')
        .selectedColor($r('app.color.accent'))
        .enabled(!item.disabled)
        .onChange((val: number, mode: SliderChangeMode): void => {
          if (item.disabled) {
            return;
          }
          this.sliderPreviewKey = item.key;
          this.sliderPreviewValue = val;
          if (mode === SliderChangeMode.End || mode === SliderChangeMode.Click) {
            this.sliderPreviewKey = '';
            if (item.words.length >= 2) {
              const idx: number = Math.max(0, Math.min(item.words.length - 1, Math.round(val)));
              this.commitSetting(item, item.words[idx].value);
            } else {
              const formatted: string = item.numberType === 'float'
                ? String(Math.round(val * 100) / 100)
                : String(Math.round(val));
              this.commitSetting(item, formatted);
            }
          }
        })

      if (this.isItemModified(item) && !item.disabled) {
        Button(this.isGameScope ? '恢复跟随全局' : '恢复默认')
          .width('100%')
          .height(44)
          .fontSize(14)
          .fontColor($r('app.color.text_secondary'))
          .backgroundColor($r('app.color.surface_subtle'))
          .borderRadius(999)
          .onClick((): void => this.resetSingleItem(item))
      }
    }
    .width('100%')
  }

  @Builder
  private wordOptionRow(
    item: SettingSchemaItem,
    value: string | null,
    label: string,
    tag: string,
    selected: boolean
  ) {
    Row({ space: 10 }) {
      Column({ space: 2 }) {
        Text(label)
          .fontSize(15)
          .fontWeight(selected ? FontWeight.Bold : FontWeight.Medium)
          .fontColor(selected ? $r('app.color.accent_text') : $r('app.color.text_primary'))
        if (tag.length > 0) {
          Text(tag)
            .fontSize(11)
            .fontColor($r('app.color.text_tertiary'))
        }
      }
      .layoutWeight(1)
      .alignItems(HorizontalAlign.Start)

      if (selected) {
        Text('✓')
          .fontSize(18)
          .fontWeight(FontWeight.Bold)
          .fontColor($r('app.color.accent'))
      }
    }
    .width('100%')
    .padding({ left: 14, right: 14, top: 12, bottom: 12 })
    .backgroundColor(selected ? $r('app.color.accent_surface') : $r('app.color.surface_subtle'))
    .borderRadius(14)
    .onClick((): void => {
      this.commitSetting(item, value);
      this.closeSheet();
    })
  }

  @Builder
  private SettingRow(item: SettingSchemaItem, showSubpageBadge: boolean) {
    Column({ space: 8 }) {
      Row({ space: 10 }) {
        Column({ space: 3 }) {
          Row({ space: 6 }) {
            if (this.isItemModified(item)) {
              Column()
                .width(6)
                .height(6)
                .borderRadius(3)
                .backgroundColor($r('app.color.accent'))
            }
            Text(item.label)
              .fontSize(15)
              .fontWeight(FontWeight.Medium)
              .fontColor($r('app.color.text_primary'))
              .layoutWeight(1)
              .maxLines(2)
              .textOverflow({ overflow: TextOverflow.Ellipsis })
          }
          .width('100%')
          .alignItems(VerticalAlign.Center)

          if (showSubpageBadge && item.pageLabel.length > 0) {
            Text(`${item.pageLabel} · ${item.key}`)
              .fontSize(11)
              .fontColor($r('app.color.accent_text'))
              .maxLines(1)
          }
          if (this.briefText(item).length > 0) {
            Text(this.briefText(item))
              .fontSize(12)
              .fontColor($r('app.color.text_tertiary'))
              .maxLines(1)
              .textOverflow({ overflow: TextOverflow.Ellipsis })
          }
          if (item.disabled && item.disabledReason.length > 0) {
            Text(item.disabledReason)
              .fontSize(11)
              .fontColor($r('app.color.destructive'))
              .maxLines(2)
          }
        }
        .layoutWeight(1)
        .alignItems(HorizontalAlign.Start)
        .onClick((): void => {
          if (item.disabled) {
            return;
          }
          if (this.isToggleWords(item) || item.kind === 'slider' || item.kind === 'number') {
            this.openDetailSheet(item);
          }
        })

        if (this.isToggleWords(item)) {
          Row({ space: 6 }) {
            if (this.isItemModified(item) && !item.disabled) {
              Button('恢复')
                .height(26)
                .padding({ left: 8, right: 8 })
                .fontSize(11)
                .fontColor($r('app.color.accent_text'))
                .backgroundColor($r('app.color.accent_surface'))
                .borderRadius(13)
                .onClick((): void => this.resetSingleItem(item))
            }
            Toggle({ type: ToggleType.Switch, isOn: this.isToggleOn(item) })
              .selectedColor($r('app.color.accent'))
              .enabled(!item.disabled)
              .onChange((isOn: boolean): void => {
                if (item.disabled) {
                  return;
                }
                const target: SettingWordOption = isOn ? this.toggleOnOption(item) : this.toggleOffOption(item);
                if (this.getValueEntry(item).raw !== target.value || this.isGameScope) {
                  this.commitSetting(item, target.value);
                }
              })
          }
          .alignItems(VerticalAlign.Center)
        } else if (item.kind === 'number') {
          Row({ space: 6 }) {
            Button('−')
              .width(30)
              .height(30)
              .fontSize(16)
              .fontColor($r('app.color.text_primary'))
              .backgroundColor($r('app.color.surface_subtle'))
              .borderRadius(15)
              .enabled(!item.disabled)
              .onClick((): void => this.stepNumberItem(item, -1))
            Text(this.displayValueSummary(item))
              .fontSize(14)
              .fontWeight(FontWeight.Medium)
              .fontColor($r('app.color.accent_text'))
              .constraintSize({ minWidth: 36 })
              .textAlign(TextAlign.Center)
              .onClick((): void => {
                if (!item.disabled) {
                  this.openInputSheet(item);
                }
              })
            Button('+')
              .width(30)
              .height(30)
              .fontSize(16)
              .fontColor($r('app.color.text_primary'))
              .backgroundColor($r('app.color.surface_subtle'))
              .borderRadius(15)
              .enabled(!item.disabled)
              .onClick((): void => this.stepNumberItem(item, 1))
          }
          .alignItems(VerticalAlign.Center)
        } else if (item.kind !== 'slider') {
          Row({ space: 6 }) {
            Text(this.displayValueSummary(item))
              .fontSize(13)
              .fontColor(this.isItemModified(item) ? $r('app.color.accent_text') : $r('app.color.text_secondary'))
              .maxLines(1)
              .textOverflow({ overflow: TextOverflow.Ellipsis })
              .constraintSize({ maxWidth: 140 })
            Text('›')
              .fontSize(20)
              .fontColor($r('app.color.text_tertiary'))
          }
          .alignItems(VerticalAlign.Center)
        }
      }
      .width('100%')
      .alignItems(VerticalAlign.Center)

      if (item.kind === 'slider') {
        Row({ space: 10 }) {
          Slider({
            value: this.sliderCurrentNumericValue(item),
            min: item.words.length >= 2 ? 0 : item.min,
            max: item.words.length >= 2 ? item.words.length - 1 : (item.max > item.min ? item.max : 100),
            step: item.words.length >= 2 ? 1 : (item.numberType === 'float' ? 0.1 : 1)
          })
            .layoutWeight(1)
            .selectedColor($r('app.color.accent'))
            .enabled(!item.disabled)
            .onChange((val: number, mode: SliderChangeMode): void => {
              if (item.disabled) {
                return;
              }
              this.sliderPreviewKey = item.key;
              this.sliderPreviewValue = val;
              if (mode === SliderChangeMode.End || mode === SliderChangeMode.Click) {
                this.sliderPreviewKey = '';
                if (item.words.length >= 2) {
                  const idx: number = Math.max(0, Math.min(item.words.length - 1, Math.round(val)));
                  this.commitSetting(item, item.words[idx].value);
                } else {
                  const formatted: string = item.numberType === 'float'
                    ? String(Math.round(val * 100) / 100)
                    : String(Math.round(val));
                  this.commitSetting(item, formatted);
                }
              }
            })

          Text(this.sliderDisplayText(item))
            .fontSize(13)
            .fontWeight(FontWeight.Medium)
            .fontColor($r('app.color.accent_text'))
            .constraintSize({ minWidth: 52 })
            .textAlign(TextAlign.End)
        }
        .width('100%')
        .alignItems(VerticalAlign.Center)
      }

      if (this.isItemModified(item) && !this.isToggleWords(item) && !item.disabled) {
        Row() {
          Blank()
          Button(this.isGameScope ? '恢复跟随全局' : '恢复默认')
            .height(24)
            .padding({ left: 10, right: 10 })
            .fontSize(11)
            .fontColor($r('app.color.accent_text'))
            .backgroundColor($r('app.color.accent_surface'))
            .borderRadius(12)
            .onClick((): void => this.resetSingleItem(item))
        }
        .width('100%')
      }
    }
    .width('100%')
    .padding({ left: 16, right: 16, top: 12, bottom: 12 })
    .opacity(item.disabled ? 0.55 : 1)
    .onClick((): void => {
      if (item.disabled || this.isToggleWords(item) || item.kind === 'slider') {
        return;
      }
      if (item.kind === 'words') {
        this.openWordsSheet(item);
      } else if (item.kind === 'boxes') {
        this.openBoxesSheet(item);
      } else {
        this.openInputSheet(item);
      }
    })
    .gesture(
      LongPressGesture({ repeat: false })
        .onAction((): void => {
          this.resetSingleItem(item);
        })
    )
  }

  @Builder
  private SubpageNavRow(grp: SubpageGroupEntry) {
    Row({ space: 12 }) {
      Column({ space: 2 }) {
        Text(grp.pageLabel)
          .fontSize(15)
          .fontWeight(FontWeight.Medium)
          .fontColor($r('app.color.text_primary'))
        Text(grp.changedCount > 0 ? `${grp.items.length} 项 · 已修改 ${grp.changedCount} 项` : `${grp.items.length} 项设置`)
          .fontSize(12)
          .fontColor(grp.changedCount > 0 ? $r('app.color.accent_text') : $r('app.color.text_tertiary'))
      }
      .layoutWeight(1)
      .alignItems(HorizontalAlign.Start)

      Text('›')
        .fontSize(22)
        .fontColor($r('app.color.text_tertiary'))
    }
    .width('100%')
    .padding({ left: 16, right: 16, top: 13, bottom: 13 })
    .onClick((): void => {
      this.enterSubpage(grp.sectionName, grp.pageName, grp.pageLabel);
    })
  }

  build() {
    Column({ space: 14 }) {
      // 操控分类下顶部直达可视化虚拟触屏按键布局编辑器
      if ((this.categoryFilter === 'controls' || this.categoryFilter === 'all') &&
        this.activeSubpageName.length === 0 &&
        this.searchText.trim().length === 0 &&
        !this.loading &&
        this.loadError.length === 0) {
        SectionCard() {
          Row({ space: 12 }) {
            Column({ space: 2 }) {
              Text('虚拟触屏按键可视化布局编辑器')
                .fontSize(15)
                .fontWeight(FontWeight.Medium)
                .fontColor($r('app.color.text_primary'))
              Text('在 16:9 预览画布上自由拖动触屏按键位置、单键尺寸、整体缩放与透明度')
                .fontSize(12)
                .fontColor($r('app.color.text_tertiary'))
                .maxLines(2)
            }
            .layoutWeight(1)
            .alignItems(HorizontalAlign.Start)

            Text('›')
              .fontSize(22)
              .fontColor($r('app.color.text_tertiary'))
          }
          .width('100%')
          .padding({ left: 16, right: 16, top: 13, bottom: 13 })
          .onClick((): void => {
            this.openVpadLayoutSheet();
          })
        }
      }

      // 极客模式或全量模式下顶部提供搜索框
      if ((this.categoryFilter === 'geek' || this.categoryFilter === 'all') && this.activeSubpageName.length === 0) {
        Row({ space: 8 }) {
          TextInput({ text: this.searchText, placeholder: '搜索设置项名称…' })
            .layoutWeight(1)
            .height(42)
            .fontSize(14)
            .backgroundColor($r('app.color.surface'))
            .border({ width: '1px', color: $r('app.color.border') })
            .borderRadius(14)
            .onChange((val: string): void => {
              this.searchText = val;
            })
          if (this.searchText.length > 0) {
            Button('清除')
              .height(42)
              .padding({ left: 12, right: 12 })
              .fontSize(13)
              .fontColor($r('app.color.text_secondary'))
              .backgroundColor($r('app.color.surface'))
              .border({ width: '1px', color: $r('app.color.border') })
              .borderRadius(14)
              .onClick((): void => {
                this.searchText = '';
              })
          }
        }
        .width('100%')
      }

      if (this.loading) {
        Row({ space: 10 }) {
          LoadingProgress().width(22).height(22).color($r('app.color.accent'))
          Text('正在加载设置项…')
            .fontSize(14)
            .fontColor($r('app.color.text_secondary'))
        }
        .width('100%')
        .padding(18)
        .justifyContent(FlexAlign.Center)
      } else if (this.loadError.length > 0) {
        StatusBanner({ tone: 'error', title: '加载失败', message: this.loadError })
      } else if (this.activeSubpageName.length > 0) {
        // 二级子页头部返回条
        Row({ space: 10 }) {
          Button('‹ 返回上一级')
            .height(34)
            .padding({ left: 12, right: 12 })
            .fontSize(13)
            .fontWeight(FontWeight.Medium)
            .fontColor($r('app.color.accent_text'))
            .backgroundColor($r('app.color.accent_surface'))
            .borderRadius(17)
            .onClick((): void => this.exitSubpage())
          Text(this.activeSubpageLabel)
            .fontSize(16)
            .fontWeight(FontWeight.Bold)
            .fontColor($r('app.color.text_primary'))
            .layoutWeight(1)
            .maxLines(1)
            .textOverflow({ overflow: TextOverflow.Ellipsis })
        }
        .width('100%')
        .alignItems(VerticalAlign.Center)

        SectionCard() {
          ForEach(this.activeSubpageItems(), (item: SettingSchemaItem, idx: number) => {
            if (idx > 0) {
              Divider().color($r('app.color.border')).margin({ left: 16 })
            }
            this.SettingRow(item, false)
          }, (item: SettingSchemaItem) => item.key)
        }
      } else {
        if (this.buildFilteredSections().length === 0) {
          StatusBanner({
            tone: 'info',
            message: this.searchText.trim().length > 0 ? '没有找到匹配的设置项。' : '当前分类暂无可配置项。'
          })
        } else {
          ForEach(this.buildFilteredSections(), (sec: FilteredSectionEntry) => {
            Column({ space: 8 }) {
              Text(sec.label)
                .fontSize(13)
                .fontWeight(FontWeight.Bold)
                .fontColor($r('app.color.text_tertiary'))
                .width('100%')
                .padding({ left: 4 })

              SectionCard() {
                ForEach(sec.directItems, (item: SettingSchemaItem, idx: number) => {
                  if (idx > 0) {
                    Divider().color($r('app.color.border')).margin({ left: 16 })
                  }
                  this.SettingRow(item, this.searchText.trim().length > 0)
                }, (item: SettingSchemaItem, idx: number) => `${item.key}_${idx}_${this.searchText.trim().length > 0 ? 1 : 0}`)

                ForEach(sec.subpages, (grp: SubpageGroupEntry, idx: number) => {
                  if (sec.directItems.length > 0 || idx > 0) {
                    Divider().color($r('app.color.border')).margin({ left: 16 })
                  }
                  this.SubpageNavRow(grp)
                }, (grp: SubpageGroupEntry, idx: number) => `${grp.sectionName}_${grp.pageName}_${idx}_${grp.changedCount}`)
              }
            }
            .width('100%')
          }, (sec: FilteredSectionEntry) => this.filteredSectionKey(sec))

          // 底部恢复默认按钮
          if (this.categoryChangedCount() > 0) {
            Button(
              this.isGameScope
                ? `恢复本页 ${this.categoryChangedCount()} 项跟随全局`
                : `恢复本类 ${this.categoryChangedCount()} 项默认设置`
            )
              .width('100%')
              .height(44)
              .fontSize(14)
              .fontWeight(FontWeight.Medium)
              .fontColor($r('app.color.destructive'))
              .backgroundColor($r('app.color.surface'))
              .border({ width: '1px', color: $r('app.color.border') })
              .borderRadius(999)
              .margin({ top: 4 })
              .onClick((): void => this.confirmResetCurrentCategory())
          }
        }
      }
    }
    .width('100%')
    .bindSheet($$this.sheetVisible, this.EditorSheetBuilder(), {
      height: this.sheetMode === 'toggle' || this.sheetMode === 'slider' || this.sheetMode === 'input' ? SheetSize.MEDIUM : SheetSize.LARGE,
      radius: LengthMetrics.vp(28),
      dragBar: true,
      showClose: false,
      backgroundColor: $r('app.color.surface'),
      onDisappear: (): void => {
        this.sheetMode = 'none';
        this.editingItem = undefined;
        this.sliderPreviewKey = '';
      }
    })
  }
}
