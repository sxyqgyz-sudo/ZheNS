// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
import { common } from '@kit.AbilityKit';
import { fileUri } from '@kit.CoreFileKit';
import { SwitchArtwork } from '../../components/SwitchArtwork';
import { FRONTEND_EVENTS } from '../../native/FrontendEvents';
import {
  CleanCacheResult,
  cleanGameCache,
  enqueueGameAotPack,
  enqueueGameRecompile,
  EnqueueJobResult,
  fetchGameDetails,
  formatByteSize,
  GameDetailsResult,
  GameEntry,
  GameProgramEntry,
  GameState,
  hideGameEntry,
  PrepareLaunchOptions,
  removeGameEntry,
  SimpleActionResult
} from '../../native/NativeBridge';
import { showConfirmDialog, showToastMessage } from '../../services/DialogService';
import {
  exportGameSave,
  FileActionOutcome,
  OverwriteConfirmInfo,
  pickAndImportSave,
  pickAndLocateSource
} from '../../services/FilePickerService';
import { AddonsSheet } from './AddonsSheet';
import { SaveStatesSheet } from './SaveStatesSheet';

type SheetSubView = 'main' | 'addons' | 'saveStates' | 'removeConfirm';

@Component
export struct GameActionsSheet {
  @Prop game: GameEntry = {
    id: '',
    path: '',
    title: '',
    titleId: '',
    version: '',
    kind: 'dump',
    state: 'notRecompiled',
    icon: '',
    recentRank: -1,
    addons: 0,
    hidden: false,
    sizeBytes: 0,
    sourcePath: '',
    activeJobId: 0
  };
  onClose: () => void = (): void => {};
  onLaunchGame: (path: string, title: string, options?: PrepareLaunchOptions) => void =
    (_path: string, _title: string, _options?: PrepareLaunchOptions): void => {};
  onOpenQueue: () => void = (): void => {};
  onLibraryModified: () => void = (): void => {};

  @State private subView: SheetSubView = 'main';
  @State private loading: boolean = true;
  @State private busyAction: string = '';
  @State private loadError: string = '';
  @State private details: GameDetailsResult | undefined = undefined;
  @State private deleteSavesChecked: boolean = false;
  private alive: boolean = false;

  aboutToAppear(): void {
    this.alive = true;
    void this.reloadDetails();
  }

  aboutToDisappear(): void {
    this.alive = false;
  }

  private async reloadDetails(): Promise<void> {
    this.loading = true;
    try {
      const res: GameDetailsResult = await fetchGameDetails(this.game.path);
      if (!this.alive) {
        return;
      }
      if (res.ok) {
        this.details = res;
        this.loadError = '';
      } else {
        this.loadError = res.message.length > 0 ? res.message : '读取游戏详情失败。';
      }
    } finally {
      if (this.alive) {
        this.loading = false;
      }
    }
  }

  private effectiveTitle(): string {
    if (this.details !== undefined && this.details.title.length > 0) {
      return this.details.title;
    }
    return this.game.title;
  }

  private effectiveState(): GameState {
    if (this.details !== undefined) {
      return this.details.state;
    }
    return this.game.state;
  }

  private effectiveIcon(): string {
    if (this.details !== undefined && this.details.icon.length > 0) {
      return this.details.icon;
    }
    return this.game.icon;
  }

  private iconUri(path: string): string {
    if (path.length === 0) {
      return '';
    }
    try {
      return fileUri.getUriFromPath(path);
    } catch (_error) {
      return '';
    }
  }

  private stateText(state: GameState): string {
    if (state === 'ready') {
      return '可游玩';
    }
    if (state === 'needsRecompile') {
      return '需重编译';
    }
    if (state === 'sourceMissing') {
      return '源文件缺失';
    }
    return '未重编译';
  }

  private aotSubtitle(): string {
    if (this.details === undefined) {
      return '读取中…';
    }
    if (this.details.aot.available && this.details.aot.compatible) {
      const sizeText: string = this.details.aot.cacheBytes > 0
        ? `缓存 ${formatByteSize(this.details.aot.cacheBytes)}，可打包加速`
        : '可构建 AOT 加速包';
      return sizeText;
    }
    if (this.details.aot.reason.length > 0) {
      return this.details.aot.reason;
    }
    if (!this.details.aot.available) {
      return '尚未生成可用的 JIT 缓存';
    }
    return '当前缓存优化等级与游戏配置不兼容';
  }

  private handleRecompile(): void {
    const isDump: boolean = (this.details !== undefined ? this.details.kind : this.game.kind) === 'dump';
    const res: EnqueueJobResult = enqueueGameRecompile(this.game.path, {
      withAddons: true,
      force: !isDump
    });
    if (!res.ok) {
      showToastMessage(this.getUIContext(), res.message.length > 0 ? res.message : '无法加入编译队列');
      return;
    }
    FRONTEND_EVENTS.refreshSnapshot();
    showToastMessage(this.getUIContext(), res.added ? '已加入编译队列' : '该任务已在队列中');
    this.onClose();
    this.onOpenQueue();
  }

  private handleAotPack(): void {
    if (this.details === undefined || !this.details.aot.available || !this.details.aot.compatible) {
      showToastMessage(this.getUIContext(), this.aotSubtitle());
      return;
    }
    const res: EnqueueJobResult = enqueueGameAotPack(this.game.path);
    if (!res.ok) {
      showToastMessage(this.getUIContext(), res.message.length > 0 ? res.message : '无法构建 AOT Pack');
      return;
    }
    FRONTEND_EVENTS.refreshSnapshot();
    showToastMessage(this.getUIContext(), res.added ? '已加入 AOT Pack 构建队列' : '该任务已在队列中');
    this.onClose();
    this.onOpenQueue();
  }

  private async handleExportSave(): Promise<void> {
    if (this.busyAction.length > 0) {
      return;
    }
    this.busyAction = '正在导出存档…';
    try {
      const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
      const outcome: FileActionOutcome = await exportGameSave(context, this.game.path, this.effectiveTitle());
      if (!this.alive) {
        return;
      }
      if (!outcome.cancelled) {
        showToastMessage(this.getUIContext(), outcome.message);
      }
    } finally {
      if (this.alive) {
        this.busyAction = '';
      }
    }
  }

  private confirmOverwriteSave(info: OverwriteConfirmInfo): Promise<boolean> {
    return new Promise<boolean>((resolve: (value: boolean) => void): void => {
      const titlesHint: string = info.titles.length > 0 ? `\n涉及游戏：${info.titles.join('、')}` : '';
      const msg: string = info.message.length > 0
        ? `${info.message}${titlesHint}\n旧存档将自动备份到回收站。`
        : `目标位置已有 ${info.existingCount} 份存档，覆盖前旧存档将自动备份到回收站。确认继续？${titlesHint}`;
      showConfirmDialog(
        this.getUIContext(),
        '覆盖已有存档',
        msg,
        '确认覆盖',
        (): void => resolve(true),
        true,
        '取消',
        (): void => resolve(false)
      );
    });
  }

  private async handleImportSave(): Promise<void> {
    if (this.busyAction.length > 0) {
      return;
    }
    this.busyAction = '正在导入存档…';
    try {
      const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
      const outcome: FileActionOutcome = await pickAndImportSave(
        context,
        this.game.path,
        (info: OverwriteConfirmInfo): Promise<boolean> => this.confirmOverwriteSave(info)
      );
      if (!this.alive) {
        return;
      }
      if (!outcome.cancelled) {
        showToastMessage(this.getUIContext(), outcome.message);
      }
    } finally {
      if (this.alive) {
        this.busyAction = '';
      }
    }
  }

  private handleCleanCache(): void {
    const cacheText: string = this.details !== undefined && this.details.cacheBytes > 0
      ? `预计可释放约 ${formatByteSize(this.details.cacheBytes)}。`
      : '';
    showConfirmDialog(
      this.getUIContext(),
      '清理着色器与代码缓存',
      `将清理《${this.effectiveTitle()}》的着色器缓存与代码缓存，不会影响存档与游戏本体。${cacheText}`,
      '确认清理',
      (): void => {
        void this.executeCleanCache();
      }
    );
  }

  private async executeCleanCache(): Promise<void> {
    if (this.busyAction.length > 0) {
      return;
    }
    this.busyAction = '正在清理缓存…';
    try {
      const res: CleanCacheResult = await cleanGameCache(this.game.path);
      if (!this.alive) {
        return;
      }
      if (res.ok) {
        const freed: string = res.freedBytes > 0 ? `，释放 ${formatByteSize(res.freedBytes)}` : '';
        showToastMessage(this.getUIContext(), `缓存已清理${freed}`);
        void this.reloadDetails();
      } else {
        showToastMessage(this.getUIContext(), res.message.length > 0 ? res.message : '清理缓存失败');
      }
    } finally {
      if (this.alive) {
        this.busyAction = '';
      }
    }
  }

  private async handleLocateSource(): Promise<void> {
    if (this.busyAction.length > 0) {
      return;
    }
    this.busyAction = '正在重新定位源文件…';
    try {
      const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
      const outcome: FileActionOutcome = await pickAndLocateSource(context, this.game.path);
      if (!this.alive) {
        return;
      }
      if (!outcome.cancelled) {
        showToastMessage(this.getUIContext(), outcome.message);
        if (outcome.ok) {
          this.onLibraryModified();
          void this.reloadDetails();
        }
      }
    } finally {
      if (this.alive) {
        this.busyAction = '';
      }
    }
  }

  private handleHideGame(): void {
    const res: SimpleActionResult = hideGameEntry(this.game.path);
    if (res.ok) {
      showToastMessage(this.getUIContext(), '已隐藏，可在右上角筛选中找回');
      this.onLibraryModified();
      this.onClose();
    } else {
      showToastMessage(this.getUIContext(), res.message.length > 0 ? res.message : '隐藏失败');
    }
  }

  private async executeRemoveGame(): Promise<void> {
    if (this.busyAction.length > 0) {
      return;
    }
    this.busyAction = '正在移除游戏…';
    try {
      const res: SimpleActionResult = await removeGameEntry(this.game.path, this.deleteSavesChecked);
      if (!this.alive) {
        return;
      }
      if (res.ok) {
        showToastMessage(this.getUIContext(), res.message.length > 0 ? res.message : '游戏已移除');
        this.onLibraryModified();
        this.onClose();
      } else {
        showToastMessage(this.getUIContext(), res.message.length > 0 ? res.message : '移除游戏失败');
      }
    } finally {
      if (this.alive) {
        this.busyAction = '';
      }
    }
  }

  @Builder
  private actionRow(
    title: string,
    subtitle: string,
    onTap: () => void,
    destructive: boolean = false,
    enabled: boolean = true
  ) {
    Row({ space: 10 }) {
      Column({ space: 2 }) {
        Text(title)
          .fontSize(15)
          .fontWeight(FontWeight.Medium)
          .fontColor(destructive ? $r('app.color.destructive') : $r('app.color.text_primary'))
        if (subtitle.length > 0) {
          Text(subtitle)
            .fontSize(12)
            .fontColor($r('app.color.text_tertiary'))
            .maxLines(2)
            .textOverflow({ overflow: TextOverflow.Ellipsis })
        }
      }
      .layoutWeight(1)
      .alignItems(HorizontalAlign.Start)

      Text('›')
        .fontSize(18)
        .fontColor($r('app.color.text_tertiary'))
    }
    .width('100%')
    .padding({ left: 16, right: 16, top: 12, bottom: 12 })
    .opacity(enabled ? 1.0 : 0.5)
    .onClick((): void => {
      if (enabled && this.busyAction.length === 0) {
        onTap();
      }
    })
  }

  @Builder
  private removeConfirmView() {
    Column({ space: 16 }) {
      Row({ space: 10 }) {
        Button('返回')
          .height(38)
          .padding({ left: 14, right: 14 })
          .fontSize(13)
          .fontColor($r('app.color.text_secondary'))
          .backgroundColor($r('app.color.surface_subtle'))
          .borderRadius(999)
          .onClick((): void => {
            this.subView = 'main';
          })

        Text('移除游戏')
          .fontSize(18)
          .fontWeight(FontWeight.Bold)
          .fontColor($r('app.color.destructive'))
          .layoutWeight(1)
      }
      .width('100%')

      Column({ space: 12 }) {
        Text(`确定要移除《${this.effectiveTitle()}》吗？`)
          .fontSize(16)
          .fontWeight(FontWeight.Bold)
          .fontColor($r('app.color.text_primary'))
          .width('100%')

        Text('将删除该游戏在应用沙箱中的重编译文件或镜像文件，此操作不可撤销。')
          .fontSize(13)
          .lineHeight(20)
          .fontColor($r('app.color.text_secondary'))
          .width('100%')

        Row({ space: 10 }) {
          Checkbox({ name: 'deleteSaves' })
            .select(this.deleteSavesChecked)
            .selectedColor($r('app.color.destructive'))
            .onChange((checked: boolean): void => {
              this.deleteSavesChecked = checked;
            })
          Column({ space: 2 }) {
            Text('同时删除此游戏的存档')
              .fontSize(14)
              .fontWeight(FontWeight.Medium)
              .fontColor($r('app.color.text_primary'))
            Text('默认不勾选，保留存档便于以后重装继续游玩')
              .fontSize(12)
              .fontColor($r('app.color.text_tertiary'))
          }
          .layoutWeight(1)
          .alignItems(HorizontalAlign.Start)
        }
        .width('100%')
        .padding({ top: 4 })
      }
      .width('100%')
      .padding(16)
      .backgroundColor($r('app.color.surface'))
      .borderRadius(18)
      .border({ width: 1, color: $r('app.color.border') })

      Row({ space: 10 }) {
        Button('取消')
          .layoutWeight(1)
          .height(44)
          .fontSize(15)
          .fontColor($r('app.color.text_secondary'))
          .backgroundColor($r('app.color.surface'))
          .border({ width: 1, color: $r('app.color.border') })
          .borderRadius(999)
          .enabled(this.busyAction.length === 0)
          .onClick((): void => {
            this.subView = 'main';
          })

        Button(this.busyAction.length > 0 ? '移除中…' : '确认移除')
          .layoutWeight(1)
          .height(44)
          .fontSize(15)
          .fontWeight(FontWeight.Medium)
          .fontColor($r('app.color.on_accent'))
          .backgroundColor($r('app.color.destructive'))
          .borderRadius(999)
          .enabled(this.busyAction.length === 0)
          .onClick((): void => {
            void this.executeRemoveGame();
          })
      }
      .width('100%')
    }
    .width('100%')
    .height('100%')
    .padding({ left: 18, right: 18, top: 16, bottom: 20 })
    .backgroundColor($r('app.color.page_background'))
  }

  build() {
    if (this.subView === 'addons' && this.details !== undefined) {
      AddonsSheet({
        gamePath: this.game.path,
        gameTitle: this.effectiveTitle(),
        addons: this.details.addons,
        mods: this.details.mods,
        cheats: this.details.cheats,
        onBack: (): void => {
          this.subView = 'main';
        },
        onReloadDetails: (): void => {
          void this.reloadDetails();
        }
      })
    } else if (this.subView === 'saveStates' && this.details !== undefined) {
      SaveStatesSheet({
        gamePath: this.game.path,
        gameTitle: this.effectiveTitle(),
        saveStates: this.details.saveStates,
        onBack: (): void => {
          this.subView = 'main';
        },
        onLaunchFromState: (statePath: string): void => {
          const title: string = this.effectiveTitle();
          this.onClose();
          this.onLaunchGame(this.game.path, title, { loadSaveState: statePath });
        },
        onReloadDetails: (): void => {
          void this.reloadDetails();
        }
      })
    } else if (this.subView === 'removeConfirm') {
      this.removeConfirmView()
    } else {
      Column({ space: 12 }) {
        // 顶部元信息头
        Row({ space: 12 }) {
          Column() {
            if (this.effectiveIcon().length > 0 && this.iconUri(this.effectiveIcon()).length > 0) {
              Image(this.iconUri(this.effectiveIcon()))
                .width('100%')
                .height('100%')
                .objectFit(ImageFit.Cover)
                .syncLoad(true)
            } else {
              SwitchArtwork({ mode: 'cover', title: this.effectiveTitle(), coverFontSize: 22 })
            }
          }
          .width(56)
          .height(56)
          .borderRadius(14)
          .clip(true)

          Column({ space: 4 }) {
            Text(this.effectiveTitle())
              .fontSize(16)
              .fontWeight(FontWeight.Bold)
              .fontColor($r('app.color.text_primary'))
              .maxLines(2)
              .textOverflow({ overflow: TextOverflow.Ellipsis })

            Row({ space: 6 }) {
              Text(this.stateText(this.effectiveState()))
                .fontSize(10)
                .fontWeight(FontWeight.Bold)
                .fontColor($r('app.color.accent_text'))
                .padding({ left: 7, right: 7, top: 2, bottom: 2 })
                .backgroundColor($r('app.color.accent_surface'))
                .borderRadius(7)

              if ((this.details !== undefined ? this.details.version : this.game.version).length > 0) {
                Text(`v${this.details !== undefined ? this.details.version : this.game.version}`)
                  .fontSize(10)
                  .fontColor($r('app.color.text_secondary'))
              }
              if ((this.details !== undefined ? this.details.titleId : this.game.titleId).length > 0) {
                Text(this.details !== undefined ? this.details.titleId : this.game.titleId)
                  .fontSize(10)
                  .fontFamily('monospace')
                  .fontColor($r('app.color.text_tertiary'))
              }
            }

            if (this.details !== undefined && this.details.cacheBytes > 0) {
              Text(`缓存占用：${formatByteSize(this.details.cacheBytes)}`)
                .fontSize(11)
                .fontColor($r('app.color.text_tertiary'))
            }
          }
          .layoutWeight(1)
          .alignItems(HorizontalAlign.Start)

          Button('关闭')
            .height(32)
            .padding({ left: 12, right: 12 })
            .fontSize(12)
            .fontColor($r('app.color.text_secondary'))
            .backgroundColor($r('app.color.surface_subtle'))
            .borderRadius(999)
            .onClick((): void => {
              this.onClose();
            })
        }
        .width('100%')

        if (this.busyAction.length > 0) {
          Row({ space: 8 }) {
            LoadingProgress().width(18).height(18).color($r('app.color.accent'))
            Text(this.busyAction)
              .fontSize(13)
              .fontColor($r('app.color.accent_text'))
          }
          .width('100%')
          .padding({ left: 12, right: 12, top: 8, bottom: 8 })
          .backgroundColor($r('app.color.accent_surface'))
          .borderRadius(12)
        }

        if (this.loadError.length > 0) {
          Text(this.loadError)
            .fontSize(12)
            .fontColor($r('app.color.error_text'))
            .width('100%')
            .padding(10)
            .backgroundColor($r('app.color.error_surface'))
            .borderRadius(12)
        }

        Scroll() {
          Column({ space: 12 }) {
            // 主操作组
            Column() {
              if (this.effectiveState() === 'ready') {
                this.actionRow('开始游玩', '直接进入游戏', (): void => {
                  const title: string = this.effectiveTitle();
                  this.onClose();
                  this.onLaunchGame(this.game.path, title);
                })
                Divider().color($r('app.color.border')).margin({ left: 16, right: 16 })
              }

              this.actionRow(
                this.game.kind === 'dump' ? '编译此游戏' : '重新编译',
                this.game.kind === 'dump' ? '解包并编译为可运行模块' : '应用最新的更新/DLC 与编译器改进',
                (): void => {
                  this.handleRecompile();
                }
              )

              if (this.game.kind === 'recompiled') {
                Divider().color($r('app.color.border')).margin({ left: 16, right: 16 })
                this.actionRow(
                  '构建 AOT Pack',
                  this.aotSubtitle(),
                  (): void => {
                    this.handleAotPack();
                  },
                  false,
                  this.details !== undefined && this.details.aot.available && this.details.aot.compatible
                )
              }
            }
            .width('100%')
            .backgroundColor($r('app.color.surface'))
            .borderRadius(18)
            .border({ width: 1, color: $r('app.color.border') })

            // 多 Program 切换（若有）
            if (this.details !== undefined && this.details.programs.length > 0) {
              Column() {
                Text('多程序启动')
                  .fontSize(12)
                  .fontWeight(FontWeight.Bold)
                  .fontColor($r('app.color.text_tertiary'))
                  .width('100%')
                  .padding({ left: 16, right: 16, top: 12, bottom: 4 })

                ForEach(this.details.programs, (prog: GameProgramEntry, idx: number) => {
                  Column() {
                    if (idx > 0) {
                      Divider().color($r('app.color.border')).margin({ left: 16, right: 16 })
                    }
                    this.actionRow(
                      prog.name,
                      `Program #${prog.index}`,
                      (): void => {
                        const title: string = this.effectiveTitle();
                        this.onClose();
                        this.onLaunchGame(this.game.path, title, { programIndex: prog.index });
                      }
                    )
                  }
                }, (prog: GameProgramEntry): string => `prog:${prog.index}:${prog.name}`)
              }
              .width('100%')
              .backgroundColor($r('app.color.surface'))
              .borderRadius(18)
              .border({ width: 1, color: $r('app.color.border') })
            }

            // 内容与存档管理组
            Column() {
              if (this.details !== undefined) {
                this.actionRow(
                  '附加内容（更新 / DLC / Mod / 金手指）',
                  `更新与DLC ${this.details.addons.length} · Mod ${this.details.mods.length} · 金手指 ${this.details.cheats.length}`,
                  (): void => {
                    this.subView = 'addons';
                  }
                )
                Divider().color($r('app.color.border')).margin({ left: 16, right: 16 })
              }

              this.actionRow('导出此游戏存档 (.zip)', '导出 Eden 兼容格式存档压缩包', (): void => {
                void this.handleExportSave();
              })
              Divider().color($r('app.color.border')).margin({ left: 16, right: 16 })
              this.actionRow('导入存档 (.zip)', '覆盖前自动将旧存档备份至回收站', (): void => {
                void this.handleImportSave();
              })

              if (this.details !== undefined) {
                Divider().color($r('app.color.border')).margin({ left: 16, right: 16 })
                this.actionRow(
                  '存档状态',
                  this.details.saveStates.length > 0
                    ? `共 ${this.details.saveStates.length} 个即时存档状态`
                    : '暂无即时存档状态',
                  (): void => {
                    this.subView = 'saveStates';
                  }
                )
              }
            }
            .width('100%')
            .backgroundColor($r('app.color.surface'))
            .borderRadius(18)
            .border({ width: 1, color: $r('app.color.border') })

            // 维护与危险操作组
            Column() {
              if (this.game.kind === 'recompiled') {
                this.actionRow(
                  '清理缓存',
                  this.details !== undefined && this.details.cacheBytes > 0
                    ? `着色器与代码缓存约 ${formatByteSize(this.details.cacheBytes)}`
                    : '清理着色器与代码缓存（保留存档）',
                  (): void => {
                    this.handleCleanCache();
                  }
                )
                Divider().color($r('app.color.border')).margin({ left: 16, right: 16 })
              }

              if (this.effectiveState() === 'sourceMissing' || this.game.kind === 'recompiled') {
                this.actionRow(
                  '重新定位源文件',
                  this.details !== undefined && this.details.missingSourcePath.length > 0
                    ? `缺失：${this.details.missingSourcePath}`
                    : '重新导入并关联 Switch 游戏镜像文件',
                  (): void => {
                    void this.handleLocateSource();
                  }
                )
                Divider().color($r('app.color.border')).margin({ left: 16, right: 16 })
              }

              this.actionRow('隐藏游戏', '从主页列表中隐藏，可随时找回', (): void => {
                this.handleHideGame();
              })
              Divider().color($r('app.color.border')).margin({ left: 16, right: 16 })
              this.actionRow('移除游戏', '从本机删除游戏文件', (): void => {
                this.deleteSavesChecked = false;
                this.subView = 'removeConfirm';
              }, true)
            }
            .width('100%')
            .backgroundColor($r('app.color.surface'))
            .borderRadius(18)
            .border({ width: 1, color: $r('app.color.border') })
          }
          .width('100%')
          .padding({ bottom: 16 })
        }
        .width('100%')
        .layoutWeight(1)
        .scrollBar(BarState.Auto)
        .edgeEffect(EdgeEffect.Spring)
      }
      .width('100%')
      .height('100%')
      .padding({ left: 18, right: 18, top: 16, bottom: 12 })
      .backgroundColor($r('app.color.page_background'))
    }
  }
}
