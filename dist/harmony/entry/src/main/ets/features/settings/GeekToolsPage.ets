// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
import { common } from '@kit.AbilityKit';
import { LengthMetrics } from '@kit.ArkUI';
import { BusinessError } from '@kit.BasicServicesKit';
import { fileIo, fileUri, picker } from '@kit.CoreFileKit';
import { NavRow } from '../../components/NavRow';
import {
  MaintenanceActionResult,
  NcaPackFormat,
  PackNcaResult,
  runCleanOldSettings,
  runMoveOldFiles,
  submitPackNcaFiles
} from '../../native/NativeBridge';
import {
  DialogButtonSpec,
  showActionDialog,
  showConfirmDialog,
  showInfoDialog,
  showToastMessage
} from '../../services/DialogService';
import { saveInGameExportLogButton } from '../../services/PreferencesStore';

@Component
export struct GeekToolsPage {
  @Prop busy: boolean = false;
  onOpenGeekSettings: () => void = (): void => {};
  onOpenStorageDetails: () => void = (): void => {};

  @StorageLink('zheInGameExportLogButton') private inGameExportLogButton: boolean = false;

  @State private toolBusy: boolean = false;
  @State private packSheetVisible: boolean = false;
  @State private selectedNcaUris: string[] = [];
  @State private selectedNcaNames: string[] = [];
  @State private packFormat: NcaPackFormat = 'dxci';
  @State private packOutputName: string = 'packed_game';
  @State private packError: string = '';

  private alive: boolean = false;

  aboutToAppear(): void {
    this.alive = true;
  }

  aboutToDisappear(): void {
    this.alive = false;
  }

  private extractNameFromUri(uri: string): string {
    try {
      return new fileUri.FileUri(uri).name;
    } catch (_err) {
      const idx: number = uri.lastIndexOf('/');
      return idx >= 0 && idx + 1 < uri.length ? uri.slice(idx + 1) : 'file.nca';
    }
  }

  private async handleCleanOldSettings(): Promise<void> {
    if (this.toolBusy) {
      return;
    }
    this.toolBusy = true;
    try {
      const preview: MaintenanceActionResult = await runCleanOldSettings(true, true);
      if (!this.alive) {
        return;
      }
      this.toolBusy = false;
      if (!preview.ok) {
        showInfoDialog(
          this.getUIContext(),
          '扫描失败',
          preview.message.length > 0 ? preview.message : '无法扫描旧设置文件。'
        );
        return;
      }
      if (preview.count <= 0) {
        showToastMessage(this.getUIContext(), preview.message.length > 0 ? preview.message : '未发现需要清理的旧设置。');
        return;
      }
      const summary: string = preview.message.length > 0
        ? preview.message
        : `检测到 ${preview.count} 项可清理的旧设置条目。`;
      const buttons: DialogButtonSpec[] = [
        {
          value: '同时清理全局与单游戏 .picks',
          accent: true,
          action: (): void => {
            void this.executeCleanOldSettings(true);
          }
        },
        {
          value: '仅清理全局旧设置',
          action: (): void => {
            void this.executeCleanOldSettings(false);
          }
        },
        {
          value: '取消',
          action: (): void => {}
        }
      ];
      showActionDialog(this.getUIContext(), '清理旧设置', summary, buttons);
    } catch (_err) {
      if (this.alive) {
        this.toolBusy = false;
      }
    }
  }

  private async executeCleanOldSettings(includePerGame: boolean): Promise<void> {
    if (this.toolBusy) {
      return;
    }
    this.toolBusy = true;
    try {
      const res: MaintenanceActionResult = await runCleanOldSettings(includePerGame, false);
      if (!this.alive) {
        return;
      }
      const summary: string = res.message.length > 0
        ? res.message
        : (res.ok ? `清理完成（共处理 ${res.done}/${res.count} 项）。` : '清理旧设置失败。');
      showInfoDialog(this.getUIContext(), res.ok ? '清理完成' : '清理失败', summary);
    } finally {
      if (this.alive) {
        this.toolBusy = false;
      }
    }
  }

  private async handleMoveOldFiles(): Promise<void> {
    if (this.toolBusy) {
      return;
    }
    this.toolBusy = true;
    try {
      const preview: MaintenanceActionResult = await runMoveOldFiles(false);
      if (!this.alive) {
        return;
      }
      this.toolBusy = false;
      if (!preview.ok) {
        showInfoDialog(
          this.getUIContext(),
          '检测失败',
          preview.message.length > 0 ? preview.message : '检测旧版本文件失败。'
        );
        return;
      }
      if (preview.count <= 0) {
        showToastMessage(this.getUIContext(), preview.message.length > 0 ? preview.message : '未发现需要迁移的旧版本文件。');
        return;
      }
      const lines: string[] = [];
      const limit: number = Math.min(preview.items.length, 6);
      for (let i: number = 0; i < limit; i++) {
        const it = preview.items[i];
        lines.push(`• ${it.file}${it.what.length > 0 ? `（${it.what}）` : ''}`);
      }
      if (preview.items.length > limit) {
        lines.push(`… 另有 ${preview.items.length - limit} 项`);
      }
      const msg: string = `${preview.message.length > 0 ? preview.message : `发现 ${preview.count} 项旧版本文件可迁移。`}${lines.length > 0 ? '\n\n' + lines.join('\n') : ''}`;
      showConfirmDialog(
        this.getUIContext(),
        '迁移旧文件',
        msg,
        '开始迁移',
        (): void => {
          void this.executeMoveOldFiles();
        }
      );
    } catch (_err) {
      if (this.alive) {
        this.toolBusy = false;
      }
    }
  }

  private async executeMoveOldFiles(): Promise<void> {
    if (this.toolBusy) {
      return;
    }
    this.toolBusy = true;
    try {
      const res: MaintenanceActionResult = await runMoveOldFiles(true);
      if (!this.alive) {
        return;
      }
      const msg: string = res.message.length > 0
        ? res.message
        : (res.ok ? `迁移完成（已处理 ${res.done}/${res.count} 项）。` : '迁移旧文件失败。');
      showInfoDialog(this.getUIContext(), res.ok ? '迁移完成' : '迁移失败', msg);
    } finally {
      if (this.alive) {
        this.toolBusy = false;
      }
    }
  }

  private async handlePickNcaFiles(): Promise<void> {
    if (this.toolBusy) {
      return;
    }
    try {
      const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
      const options = new picker.DocumentSelectOptions();
      options.maxSelectNumber = 64;
      options.selectMode = picker.DocumentSelectMode.FILE;
      options.fileSuffixFilters = ['NCA 与票据文件|.nca,.tik,.cert,.xml'];
      const documentPicker = new picker.DocumentViewPicker(context);
      const uris: string[] = await documentPicker.select(options);
      if (!this.alive || uris.length === 0) {
        return;
      }
      const names: string[] = [];
      for (let i: number = 0; i < uris.length; i++) {
        names.push(this.extractNameFromUri(uris[i]));
      }
      this.selectedNcaUris = uris;
      this.selectedNcaNames = names;
      this.packFormat = 'dxci';
      this.packOutputName = 'packed_game';
      this.packError = '';
      this.packSheetVisible = true;
    } catch (error) {
      const err = error as BusinessError;
      showToastMessage(this.getUIContext(), `选择文件失败：${err.message || String(error)}`);
    }
  }

  private async executePackNcaFiles(): Promise<void> {
    if (this.toolBusy || this.selectedNcaUris.length === 0) {
      return;
    }
    const cleanName: string = this.packOutputName.trim().replace(/[\\/:*?"<>|\r\n]/g, '_');
    if (cleanName.length === 0) {
      this.packError = '请输入有效的输出文件名。';
      return;
    }
    this.toolBusy = true;
    this.packError = '';
    const openedFiles: fileIo.File[] = [];
    try {
      const fds: number[] = [];
      for (let i: number = 0; i < this.selectedNcaUris.length; i++) {
        const f: fileIo.File = await fileIo.open(this.selectedNcaUris[i], fileIo.OpenMode.READ_ONLY);
        openedFiles.push(f);
        fds.push(f.fd);
      }
      const res: PackNcaResult = await submitPackNcaFiles(
        fds,
        this.selectedNcaNames,
        this.packFormat,
        cleanName
      );
      if (!this.alive) {
        return;
      }
      if (!res.ok) {
        this.packError = res.message.length > 0 ? res.message : '提交打包任务失败。';
        return;
      }
      this.packSheetVisible = false;
      this.selectedNcaUris = [];
      this.selectedNcaNames = [];
      showToastMessage(
        this.getUIContext(),
        res.message.length > 0 ? res.message : '已加入打包队列，请前往「游戏」页进度卡查看。',
        3000
      );
    } catch (error) {
      const err = error as BusinessError;
      if (this.alive) {
        this.packError = `打开文件失败：${err.message || String(error)}`;
      }
    } finally {
      for (let i: number = 0; i < openedFiles.length; i++) {
        try {
          await fileIo.close(openedFiles[i]);
        } catch (_closeErr) {
          // 忽略关闭异常
        }
      }
      if (this.alive) {
        this.toolBusy = false;
      }
    }
  }

  private handleToggleInGameLogButton(enabled: boolean): void {
    const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
    void saveInGameExportLogButton(context, enabled);
  }

  @Builder
  private PackNcaSheetBuilder() {
    Column({ space: 14 }) {
      Row() {
        Text('打包 NCA 文件')
          .fontSize(18)
          .fontWeight(FontWeight.Bold)
          .fontColor($r('app.color.text_primary'))
          .layoutWeight(1)
        Button('取消')
          .height(32)
          .fontSize(13)
          .fontColor($r('app.color.text_secondary'))
          .backgroundColor($r('app.color.surface_subtle'))
          .borderRadius(16)
          .enabled(!this.toolBusy)
          .onClick((): void => {
            this.packSheetVisible = false;
          })
      }
      .width('100%')

      Text(`已选择 ${this.selectedNcaUris.length} 个文件`)
        .fontSize(13)
        .fontColor($r('app.color.text_secondary'))
        .width('100%')

      // 格式选择：dXCI / dNSP
      Row({ space: 8 }) {
        Button('dXCI')
          .layoutWeight(1)
          .height(40)
          .fontSize(14)
          .fontWeight(this.packFormat === 'dxci' ? FontWeight.Bold : FontWeight.Medium)
          .fontColor(this.packFormat === 'dxci' ? $r('app.color.on_accent') : $r('app.color.text_secondary'))
          .backgroundColor(this.packFormat === 'dxci' ? $r('app.color.accent') : $r('app.color.surface_subtle'))
          .borderRadius(999)
          .enabled(!this.toolBusy)
          .onClick((): void => {
            this.packFormat = 'dxci';
          })

        Button('dNSP')
          .layoutWeight(1)
          .height(40)
          .fontSize(14)
          .fontWeight(this.packFormat === 'dnsp' ? FontWeight.Bold : FontWeight.Medium)
          .fontColor(this.packFormat === 'dnsp' ? $r('app.color.on_accent') : $r('app.color.text_secondary'))
          .backgroundColor(this.packFormat === 'dnsp' ? $r('app.color.accent') : $r('app.color.surface_subtle'))
          .borderRadius(999)
          .enabled(!this.toolBusy)
          .onClick((): void => {
            this.packFormat = 'dnsp';
          })
      }
      .width('100%')

      Column({ space: 6 }) {
        Text('输出文件名（不含扩展名）')
          .fontSize(13)
          .fontColor($r('app.color.text_secondary'))
          .width('100%')
        TextInput({ text: this.packOutputName, placeholder: '输入输出文件名' })
          .width('100%')
          .height(44)
          .fontSize(15)
          .backgroundColor($r('app.color.surface_subtle'))
          .borderRadius(12)
          .enabled(!this.toolBusy)
          .onChange((val: string): void => {
            this.packOutputName = val;
            this.packError = '';
          })
      }
      .width('100%')

      if (this.packError.length > 0) {
        Text(this.packError)
          .fontSize(12)
          .fontColor($r('app.color.destructive'))
          .width('100%')
      }

      Button(this.toolBusy ? '正在复制文件并入队…' : `打包为 .${this.packFormat}`)
        .width('100%')
        .height(44)
        .fontSize(15)
        .fontWeight(FontWeight.Medium)
        .fontColor($r('app.color.on_accent'))
        .backgroundColor($r('app.color.accent'))
        .borderRadius(999)
        .enabled(!this.toolBusy)
        .onClick((): void => {
          void this.executePackNcaFiles();
        })
    }
    .width('100%')
    .height('100%')
    .padding({ left: 20, right: 20, top: 16, bottom: 20 })
    .backgroundColor($r('app.color.surface'))
  }

  build() {
    Column() {
      NavRow({
        icon: $r('app.media.ic_settings_gear'),
        title: '全部极客设置',
        subtitle: '搜索与调整全部底层图形、JIT 与调试选项',
        rowEnabled: !this.busy && !this.toolBusy,
        onRowClick: (): void => this.onOpenGeekSettings()
      })
      Divider().color($r('app.color.border')).margin({ left: 68 })

      NavRow({
        icon: $r('app.media.fm_folder'),
        title: '存储位置与占用',
        subtitle: '查看数据目录占用与清理旧 LLVM 缓存',
        rowEnabled: !this.busy && !this.toolBusy,
        onRowClick: (): void => this.onOpenStorageDetails()
      })
      Divider().color($r('app.color.border')).margin({ left: 68 })

      NavRow({
        icon: $r('app.media.ic_packs'),
        title: '清理旧设置',
        subtitle: '扫描并移除已废弃的设置键与旧配置',
        rowEnabled: !this.busy && !this.toolBusy,
        onRowClick: (): void => {
          void this.handleCleanOldSettings();
        }
      })
      Divider().color($r('app.color.border')).margin({ left: 68 })

      NavRow({
        icon: $r('app.media.fm_file'),
        title: '迁移旧文件',
        subtitle: '检测并迁移旧版本遗留目录与存档文件',
        rowEnabled: !this.busy && !this.toolBusy,
        onRowClick: (): void => {
          void this.handleMoveOldFiles();
        }
      })
      Divider().color($r('app.color.border')).margin({ left: 68 })

      NavRow({
        icon: $r('app.media.ic_packs'),
        title: '打包 NCA 文件为 dXCI / dNSP',
        subtitle: '多选 .nca/.tik/.cert/.xml 打包入队',
        rowEnabled: !this.busy && !this.toolBusy,
        onRowClick: (): void => {
          void this.handlePickNcaFiles();
        }
      })
      Divider().color($r('app.color.border')).margin({ left: 68 })

      // 游戏中显示「导出日志」悬浮按钮开关（默认关闭）
      Row({ space: 14 }) {
        Image($r('app.media.info_log_export'))
          .width(38)
          .height(38)
          .padding(7)
          .fillColor($r('app.color.accent_text'))
          .backgroundColor($r('app.color.accent_surface'))
          .borderRadius(12)
        Column({ space: 2 }) {
          Text('游戏中显示「导出日志」按钮')
            .fontSize(15)
            .fontWeight(FontWeight.Medium)
            .fontColor($r('app.color.text_primary'))
          Text('仅在排查问题时开启，默认关闭保持画面无遮挡')
            .fontSize(12)
            .fontColor($r('app.color.text_tertiary'))
            .maxLines(2)
        }
        .layoutWeight(1)
        .alignItems(HorizontalAlign.Start)

        Toggle({ type: ToggleType.Switch, isOn: this.inGameExportLogButton })
          .selectedColor($r('app.color.accent'))
          .onChange((isOn: boolean): void => {
            this.handleToggleInGameLogButton(isOn);
          })
      }
      .width('100%')
      .padding({ left: 16, right: 16, top: 12, bottom: 12 })
      .alignItems(VerticalAlign.Center)
    }
    .width('100%')
    .bindSheet($$this.packSheetVisible, this.PackNcaSheetBuilder(), {
      height: SheetSize.MEDIUM,
      radius: LengthMetrics.vp(28),
      dragBar: true,
      showClose: false,
      backgroundColor: $r('app.color.surface')
    })
  }
}
