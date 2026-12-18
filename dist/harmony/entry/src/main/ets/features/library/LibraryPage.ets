// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
import { common } from '@kit.AbilityKit';
import { LengthMetrics } from '@kit.ArkUI';
import { fileUri } from '@kit.CoreFileKit';
import { StatusBanner } from '../../components/StatusBanner';
import { SwitchArtwork } from '../../components/SwitchArtwork';
import { FRONTEND_EVENTS, ImportProgressEvent, LibraryChangedReason } from '../../native/FrontendEvents';
import {
  checkGameLaunch,
  CompileJobEntry,
  emptyJobsSnapshot,
  enqueueGameRecompile,
  EnqueueJobResult,
  fetchGameList,
  fetchHiddenGames,
  formatByteSize,
  GameEntry,
  GameState,
  JobsSnapshot,
  LaunchCheckResult,
  ListGamesResult,
  ListHiddenGamesResult,
  PrepareLaunchOptions,
  queryStorageStatus,
  removeGameEntry,
  SimpleActionResult,
  StorageStatusResult,
  triggerDumpIconExtraction
} from '../../native/NativeBridge';
import {
  DialogButtonSpec,
  showActionDialog,
  showConfirmDialog,
  showInfoDialog,
  showToastMessage
} from '../../services/DialogService';
import {
  FileActionOutcome,
  OverwriteConfirmInfo,
  pickAndImportFirmware,
  pickAndImportGame,
  pickAndImportProdKeys,
  pickAndImportSave,
  pickAndImportTitleKeys,
  pickAndLocateSource
} from '../../services/FilePickerService';
import {
  APP_STORAGE_LIBRARY_SORT_MODE_KEY,
  APP_STORAGE_LIBRARY_VIEW_MODE_KEY,
  APP_STORAGE_SHOW_DUMPS_KEY,
  LibrarySortMode,
  LibraryViewMode,
  saveLibrarySortMode,
  saveLibraryViewMode,
  saveShowDumps
} from '../../services/PreferencesStore';
import { CompileQueueSheet } from './CompileQueueSheet';
import { CoverFlow } from './CoverFlow';
import { GameActionsSheet } from './GameActionsSheet';
import { HiddenGamesSheet } from './HiddenGamesSheet';

type LibrarySheetKind = 'none' | 'queue' | 'gameActions' | 'hidden';
type LibraryFilterMode = 'all' | 'ready';

@Component
export struct LibraryPage {
  @Prop busy: boolean = false;
  @Prop @Watch('onRefreshSignal') refreshSerial: number = 0;
  onLaunchGame: (path: string, title: string, options?: PrepareLaunchOptions) => void =
    (_path: string, _title: string, _options?: PrepareLaunchOptions): void => {};
  onOpenGameSettings: (game: GameEntry) => void = (_game: GameEntry): void => {};

  @StorageLink(APP_STORAGE_LIBRARY_VIEW_MODE_KEY) private viewMode: LibraryViewMode = 'shelf';
  @StorageLink(APP_STORAGE_LIBRARY_SORT_MODE_KEY) private sortMode: LibrarySortMode = 'recent';
  @StorageLink(APP_STORAGE_SHOW_DUMPS_KEY) private showDumps: boolean = true;

  @State private games: GameEntry[] = [];
  @State private filterMode: LibraryFilterMode = 'all';
  @State private gallerySelectedIndex: number = 0;
  @State private hiddenCount: number = 0;
  @State private keysInstalled: boolean = true;
  @State private loading: boolean = false;
  @State private refreshing: boolean = false;
  @State private importBusy: boolean = false;
  @State private importBusyText: string = '';
  @State private importProgressPercent: number = -1;
  @State private loadError: string = '';
  @State private panelWidth: number = 0;
  @State private panelHeight: number = 0;

  @State private jobsSnapshot: JobsSnapshot = emptyJobsSnapshot();
  @State private sheetVisible: boolean = false;
  @State private activeSheet: LibrarySheetKind = 'none';
  @State private selectedActionGame: GameEntry | undefined = undefined;
  @State private failedIconPaths: Record<string, boolean> = {};

  private alive: boolean = false;
  private iconExtractionRequested: boolean = false;
  private unsubscribeEvents: (() => void) | undefined = undefined;
  private reloadPending: boolean = false;
  private initialJobsSnapshotSeen: boolean = false;
  private activeJobStates: Map<number, string> = new Map<number, string>();

  aboutToAppear(): void {
    this.alive = true;
    this.initialJobsSnapshotSeen = false;
    this.unsubscribeEvents = FRONTEND_EVENTS.subscribe({
      onJobsChanged: (snap: JobsSnapshot): void => {
        if (this.alive) {
          this.jobsSnapshot = snap;
          const newlyFinished: boolean = this.detectNewlyFinishedJobs(snap);
          if (this.initialJobsSnapshotSeen && newlyFinished) {
            void this.reloadLibrary(false);
          }
          this.initialJobsSnapshotSeen = true;
        }
      },
      onLibraryChanged: (_reason: LibraryChangedReason): void => {
        if (this.alive) {
          void this.reloadLibrary(false);
        }
      },
      onImportProgress: (evt: ImportProgressEvent): void => {
        if (!this.alive || !this.importBusy) {
          return;
        }
        if (evt.done) {
          this.importProgressPercent = -1;
          return;
        }
        const pct: number = evt.percent >= 0 ? Math.min(100, Math.max(0, evt.percent)) : 0;
        this.importProgressPercent = pct;
        const namePart: string = evt.fileName.length > 0 ? ` ${evt.fileName}` : '';
        if (evt.totalBytes > 0) {
          this.importBusyText = `${evt.stage}${namePart}：${pct}%（${formatByteSize(evt.copiedBytes)} / ${formatByteSize(evt.totalBytes)}）`;
        } else if (evt.stage.length > 0) {
          this.importBusyText = `${evt.stage}${namePart}（${pct}%）`;
        }
      }
    });
    void this.reloadLibrary(false);
  }

  aboutToDisappear(): void {
    this.alive = false;
    if (this.unsubscribeEvents !== undefined) {
      this.unsubscribeEvents();
      this.unsubscribeEvents = undefined;
    }
  }

  private onRefreshSignal(): void {
    if (this.alive && this.refreshSerial > 0) {
      void this.reloadLibrary(false);
    }
  }

  private detectNewlyFinishedJobs(snap: JobsSnapshot): boolean {
    let newlyFinished: boolean = false;
    const next: Map<number, string> = new Map<number, string>();
    const jobs: CompileJobEntry[] = snap.jobs;
    for (let i: number = 0; i < jobs.length; i++) {
      const job: CompileJobEntry = jobs[i];
      const previous: string | undefined = this.activeJobStates.get(job.id);
      if (job.state === 'ok' && previous !== 'ok') {
        newlyFinished = true;
      }
      next.set(job.id, job.state);
    }
    this.activeJobStates = next;
    return newlyFinished;
  }

  private isLandscape(): boolean {
    return this.panelWidth > this.panelHeight && this.panelWidth >= 600;
  }

  private laneCount(): number {
    if (!this.isLandscape()) {
      return 1;
    }
    if (this.panelWidth >= 960) {
      return 3;
    }
    return 2;
  }

  private hasActiveFilter(): boolean {
    return this.filterMode === 'ready' || !this.showDumps;
  }

  private visibleGames(): GameEntry[] {
    const filtered: GameEntry[] = [];
    for (let i: number = 0; i < this.games.length; i++) {
      const g: GameEntry = this.games[i];
      if (this.filterMode === 'ready' && g.state !== 'ready') {
        continue;
      }
      if (!this.showDumps && g.kind === 'dump') {
        continue;
      }
      filtered.push(g);
    }
    return this.sortGames(filtered);
  }

  private sortGames(entries: GameEntry[]): GameEntry[] {
    const copy: GameEntry[] = entries.slice();
    const mode: LibrarySortMode = this.sortMode;
    copy.sort((a: GameEntry, b: GameEntry): number => {
      if (mode === 'title') {
        return a.title.localeCompare(b.title);
      }
      if (mode === 'size') {
        if (a.sizeBytes !== b.sizeBytes) {
          return b.sizeBytes - a.sizeBytes;
        }
        return a.title.localeCompare(b.title);
      }
      const aRecent: boolean = a.recentRank >= 0;
      const bRecent: boolean = b.recentRank >= 0;
      if (aRecent && bRecent && a.recentRank !== b.recentRank) {
        return a.recentRank - b.recentRank;
      }
      if (aRecent !== bRecent) {
        return aRecent ? -1 : 1;
      }
      return a.title.localeCompare(b.title);
    });
    return copy;
  }

  private setViewMode(mode: LibraryViewMode): void {
    if (this.viewMode === mode) {
      return;
    }
    this.viewMode = mode;
    const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
    void saveLibraryViewMode(context, mode);
  }

  private setSortMode(mode: LibrarySortMode): void {
    if (this.sortMode === mode) {
      return;
    }
    this.sortMode = mode;
    this.gallerySelectedIndex = 0;
    const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
    void saveLibrarySortMode(context, mode);
  }

  private toggleShowDumps(): void {
    const next: boolean = !this.showDumps;
    this.showDumps = next;
    this.gallerySelectedIndex = 0;
    const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
    void saveShowDumps(context, next);
  }

  private resetFilters(): void {
    this.filterMode = 'all';
    if (!this.showDumps) {
      this.showDumps = true;
      const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
      void saveShowDumps(context, true);
    }
    this.gallerySelectedIndex = 0;
  }

  private handleOpenGameSettings(game: GameEntry): void {
    if (game.kind !== 'recompiled') {
      showToastMessage(this.getUIContext(), '请先完成游戏编译后再配置单游戏设置。');
      return;
    }
    this.onOpenGameSettings(game);
  }

  private async reloadLibrary(fromPull: boolean): Promise<void> {
    if (this.loading) {
      this.reloadPending = true;
      return;
    }
    this.loading = true;
    if (fromPull) {
      this.refreshing = true;
    }
    try {
      const storage: StorageStatusResult = queryStorageStatus();
      if (this.alive && storage.ok) {
        this.keysInstalled = storage.keysInstalled;
      }
      const hiddenRes: ListHiddenGamesResult = fetchHiddenGames();
      if (this.alive && hiddenRes.ok) {
        this.hiddenCount = hiddenRes.games.length;
      }
      const result: ListGamesResult = await fetchGameList();
      if (!this.alive) {
        return;
      }
      if (result.ok) {
        this.games = result.games;
        this.failedIconPaths = {};
        const shownCount: number = this.visibleGames().length;
        if (this.gallerySelectedIndex >= shownCount) {
          this.gallerySelectedIndex = Math.max(0, shownCount - 1);
        }
        this.loadError = '';
        if (!this.iconExtractionRequested && this.hasGameWithoutIcon(this.games)) {
          this.iconExtractionRequested = true;
          triggerDumpIconExtraction();
        }
      } else {
        this.loadError = result.message.length > 0 ? result.message : '读取游戏列表失败。';
      }
    } finally {
      if (this.alive) {
        this.loading = false;
        this.refreshing = false;
        if (this.reloadPending) {
          this.reloadPending = false;
          void this.reloadLibrary(false);
        }
      }
    }
  }

  private hasGameWithoutIcon(entries: GameEntry[]): boolean {
    for (let i: number = 0; i < entries.length; i++) {
      if (entries[i].icon.length === 0) {
        return true;
      }
    }
    return false;
  }

  private markIconFailed(iconPath: string): void {
    if (iconPath.length === 0 || this.failedIconPaths[iconPath] === true) {
      return;
    }
    const next: Record<string, boolean> = {};
    const keys: string[] = Object.keys(this.failedIconPaths);
    for (let i: number = 0; i < keys.length; i++) {
      next[keys[i]] = this.failedIconPaths[keys[i]];
    }
    next[iconPath] = true;
    this.failedIconPaths = next;
  }

  private openSheet(kind: LibrarySheetKind, game?: GameEntry): void {
    this.activeSheet = kind;
    this.selectedActionGame = game;
    this.sheetVisible = true;
  }

  private closeSheet(): void {
    this.sheetVisible = false;
    this.activeSheet = 'none';
  }

  private activeOrLatestJob(): CompileJobEntry | undefined {
    const jobs: CompileJobEntry[] = this.jobsSnapshot.jobs;
    if (jobs.length === 0) {
      return undefined;
    }
    for (let i: number = 0; i < jobs.length; i++) {
      if (jobs[i].state === 'running') {
        return jobs[i];
      }
    }
    for (let i: number = 0; i < jobs.length; i++) {
      if (jobs[i].state === 'waiting') {
        return jobs[i];
      }
    }
    return jobs[jobs.length - 1];
  }

  private pendingJobCount(): number {
    let count: number = 0;
    const jobs: CompileJobEntry[] = this.jobsSnapshot.jobs;
    for (let i: number = 0; i < jobs.length; i++) {
      if (jobs[i].state === 'running' || jobs[i].state === 'waiting') {
        count++;
      }
    }
    return count;
  }

  private async handleImportGame(): Promise<void> {
    if (this.importBusy) {
      return;
    }
    this.importBusy = true;
    this.importBusyText = '正在导入游戏文件…';
    try {
      const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
      const outcome: FileActionOutcome = await pickAndImportGame(context);
      if (!this.alive) {
        return;
      }
      if (!outcome.cancelled) {
        showToastMessage(this.getUIContext(), outcome.message);
        if (outcome.ok) {
          this.iconExtractionRequested = false;
          void this.reloadLibrary(false);
        }
      }
    } finally {
      if (this.alive) {
        this.importBusy = false;
        this.importBusyText = '';
        this.importProgressPercent = -1;
      }
    }
  }

  private async handleImportKeys(): Promise<void> {
    if (this.importBusy) {
      return;
    }
    this.importBusy = true;
    this.importBusyText = '正在校验并安装 prod.keys…';
    try {
      const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
      const outcome: FileActionOutcome = await pickAndImportProdKeys(context);
      if (!this.alive) {
        return;
      }
      if (!outcome.cancelled) {
        showToastMessage(this.getUIContext(), outcome.message);
        if (outcome.ok) {
          void this.reloadLibrary(false);
        }
      }
    } finally {
      if (this.alive) {
        this.importBusy = false;
        this.importBusyText = '';
        this.importProgressPercent = -1;
      }
    }
  }

  private async handleImportTitleKeys(): Promise<void> {
    if (this.importBusy) {
      return;
    }
    this.importBusy = true;
    this.importBusyText = '正在校验并安装 title.keys…';
    try {
      const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
      const outcome: FileActionOutcome = await pickAndImportTitleKeys(context);
      if (!this.alive) {
        return;
      }
      if (!outcome.cancelled) {
        showToastMessage(this.getUIContext(), outcome.message);
        if (outcome.ok) {
          void this.reloadLibrary(false);
        }
      }
    } finally {
      if (this.alive) {
        this.importBusy = false;
        this.importBusyText = '';
        this.importProgressPercent = -1;
      }
    }
  }

  private async handleImportFirmware(): Promise<void> {
    if (this.importBusy) {
      return;
    }
    this.importBusy = true;
    this.importBusyText = '正在流式解压系统固件…';
    try {
      const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
      const outcome: FileActionOutcome = await pickAndImportFirmware(context);
      if (!this.alive) {
        return;
      }
      if (!outcome.cancelled) {
        showToastMessage(this.getUIContext(), outcome.message);
      }
    } finally {
      if (this.alive) {
        this.importBusy = false;
        this.importBusyText = '';
        this.importProgressPercent = -1;
      }
    }
  }

  private confirmOverwriteSave(info: OverwriteConfirmInfo): Promise<boolean> {
    return new Promise<boolean>((resolve: (value: boolean) => void): void => {
      const titlesHint: string = info.titles.length > 0 ? `\n涉及游戏：${info.titles.join('、')}` : '';
      const msg: string = info.message.length > 0
        ? `${info.message}${titlesHint}\n旧存档将自动备份到回收站。`
        : `已有 ${info.existingCount} 份存档，覆盖前旧存档将自动备份到回收站。确认继续？${titlesHint}`;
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
    if (this.importBusy) {
      return;
    }
    this.importBusy = true;
    this.importBusyText = '正在导入存档…';
    try {
      const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
      const outcome: FileActionOutcome = await pickAndImportSave(
        context,
        undefined,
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
        this.importBusy = false;
        this.importBusyText = '';
        this.importProgressPercent = -1;
      }
    }
  }

  private async handleLocateMissingSource(game: GameEntry): Promise<void> {
    if (this.importBusy) {
      return;
    }
    this.importBusy = true;
    this.importBusyText = '正在重新定位源文件…';
    try {
      const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
      const outcome: FileActionOutcome = await pickAndLocateSource(context, game.path);
      if (!this.alive) {
        return;
      }
      if (!outcome.cancelled) {
        showToastMessage(this.getUIContext(), outcome.message);
        if (outcome.ok) {
          void this.reloadLibrary(false);
        }
      }
    } finally {
      if (this.alive) {
        this.importBusy = false;
        this.importBusyText = '';
        this.importProgressPercent = -1;
      }
    }
  }

  private startEnqueueRecompile(game: GameEntry, withAddons: boolean, force: boolean): void {
    const res: EnqueueJobResult = enqueueGameRecompile(game.path, {
      withAddons: withAddons,
      force: force
    });
    if (!res.ok) {
      if (res.reason === 'keysMissing') {
        showConfirmDialog(
          this.getUIContext(),
          '缺少 prod.keys 密钥',
          '编译游戏前需要先安装 prod.keys 密钥文件。是否立即导入？',
          '导入密钥',
          (): void => {
            void this.handleImportKeys();
          }
        );
      } else {
        showInfoDialog(
          this.getUIContext(),
          '无法加入编译队列',
          res.message.length > 0 ? res.message : '加入编译队列失败，请稍后重试。'
        );
      }
      return;
    }
    FRONTEND_EVENTS.refreshSnapshot();
    showToastMessage(this.getUIContext(), res.added ? `已开始排队编译《${game.title}》` : '该游戏已在编译队列中');
    this.openSheet('queue');
  }

  private async handleCardTap(game: GameEntry): Promise<void> {
    if (this.busy || this.importBusy) {
      return;
    }
    const check: LaunchCheckResult = await checkGameLaunch(game.path);
    if (!this.alive) {
      return;
    }
    if (!check.ok) {
      showInfoDialog(
        this.getUIContext(),
        '无法检查游戏状态',
        check.message.length > 0 ? check.message : '请下拉刷新后重试。'
      );
      return;
    }

    if (check.action === 'unsupported32Bit') {
      showInfoDialog(
        this.getUIContext(),
        '暂不支持 32 位游戏',
        check.message.length > 0
          ? check.message
          : '检测到该游戏为 32 位（ARMv7/AArch32）Switch 游戏，当前纯软件解释器模式仅支持 64 位（AArch64）游戏。'
      );
      return;
    }

    if (check.action === 'keysMissing') {
      showConfirmDialog(
        this.getUIContext(),
        '需要先导入 prod.keys',
        check.message.length > 0
          ? check.message
          : '运行加密 Switch 游戏前需要先安装主机系统密钥（prod.keys）。是否立即导入？',
        '导入 prod.keys',
        (): void => {
          void this.handleImportKeys();
        }
      );
      return;
    }

    if (check.action === 'launch') {
      const targetPath: string = check.compiledPath.length > 0 ? check.compiledPath : game.path;
      const launchOpts: PrepareLaunchOptions = {
        heavy3dHint: check.heavy3dHint
      };
      this.onLaunchGame(targetPath, game.title, launchOpts);
      return;
    }

    if (check.action === 'jobRunning') {
      const runningLabel: string = check.runningJobName.length > 0
        ? `当前正在执行「${check.runningJobName}」`
        : '当前有编译任务正在运行';
      showConfirmDialog(
        this.getUIContext(),
        '编译任务进行中',
        `${runningLabel}，请等待完成或取消后再启动游戏。`,
        '查看队列',
        (): void => {
          this.openSheet('queue');
        }
      );
      return;
    }

    if (check.action === 'sourceMissing') {
      const missingDetail: string = check.missingSourcePath.length > 0
        ? `未找到原文件：\n${check.missingSourcePath}`
        : '该游戏的原始镜像文件已缺失，请重新定位源文件或移除条目。';
      const buttons: DialogButtonSpec[] = [
        {
          value: '重新定位源文件',
          accent: true,
          action: (): void => {
            void this.handleLocateMissingSource(game);
          }
        },
        {
          value: '移除游戏（保留存档）',
          destructive: true,
          action: (): void => {
            void this.quickRemoveGame(game);
          }
        },
        {
          value: '取消',
          action: (): void => {}
        }
      ];
      showActionDialog(this.getUIContext(), '源文件缺失', missingDetail, buttons);
      return;
    }

    if (check.action === 'chooseCompiledOrRecompile') {
      const targetCompiledPath: string = check.compiledPath.length > 0 ? check.compiledPath : game.path;
      const buttons: DialogButtonSpec[] = [
        {
          value: '直接游玩已编译版本',
          accent: true,
          action: (): void => {
            this.onLaunchGame(targetCompiledPath, game.title);
          }
        },
        {
          value: '重新编译',
          action: (): void => {
            this.promptCompileOptions(game, check, true);
          }
        },
        {
          value: '取消',
          action: (): void => {}
        }
      ];
      showActionDialog(
        this.getUIContext(),
        game.title,
        check.message.length > 0 ? check.message : '检测到该游戏已有编译版本，可直接游玩或重新编译。',
        buttons
      );
      return;
    }

    // needCompile / needRecompile
    this.promptCompileOptions(game, check, check.action === 'needRecompile');
  }

  private promptCompileOptions(game: GameEntry, check: LaunchCheckResult, isRecompile: boolean): void {
    if (!check.keysInstalled) {
      showConfirmDialog(
        this.getUIContext(),
        '需要先安装 prod.keys',
        '编译 Switch 游戏镜像需要 prod.keys 密钥文件。是否现在导入？',
        '导入密钥',
        (): void => {
          void this.handleImportKeys();
        }
      );
      return;
    }

    const title: string = isRecompile ? '需要重新编译' : '需要首次编译';
    let msg: string = isRecompile
      ? `《${game.title}》需要重新编译后才能运行。`
      : `《${game.title}》尚未编译，首次编译完成后即可直接启动。`;
    if (check.hasAddonDumps && check.addonSummary.length > 0) {
      msg += `\n检测到扩展内容：${check.addonSummary}。`;
    }
    if (check.roomWarning) {
      msg += `\n空间预警：预计需要 ${formatByteSize(check.needBytes)}，当前可用 ${formatByteSize(check.freeBytes)}。`;
    }

    if (check.hasAddonDumps) {
      const buttons: DialogButtonSpec[] = [
        {
          value: '连同更新/DLC 一起编译',
          accent: true,
          action: (): void => {
            this.startEnqueueRecompile(game, true, isRecompile);
          }
        },
        {
          value: '仅编译本体',
          action: (): void => {
            this.startEnqueueRecompile(game, false, isRecompile);
          }
        },
        {
          value: '取消',
          action: (): void => {}
        }
      ];
      showActionDialog(this.getUIContext(), title, msg, buttons);
    } else {
      showConfirmDialog(
        this.getUIContext(),
        title,
        msg,
        isRecompile ? '开始重编译' : '开始编译',
        (): void => {
          this.startEnqueueRecompile(game, false, isRecompile);
        }
      );
    }
  }

  private async quickRemoveGame(game: GameEntry): Promise<void> {
    const res: SimpleActionResult = await removeGameEntry(game.path, false);
    if (!this.alive) {
      return;
    }
    if (res.ok) {
      showToastMessage(this.getUIContext(), '游戏已移除（存档已保留）');
      void this.reloadLibrary(false);
    } else {
      showToastMessage(this.getUIContext(), res.message.length > 0 ? res.message : '移除失败');
    }
  }

  private stateBadgeText(game: GameEntry): string {
    if (game.activeJobId > 0) {
      return '编译中';
    }
    const state: GameState = game.state;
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

  private stateBadgeTextColor(game: GameEntry): Resource {
    if (game.activeJobId > 0 || game.state === 'ready') {
      return $r('app.color.accent_text');
    }
    if (game.state === 'sourceMissing') {
      return $r('app.color.error_text');
    }
    return $r('app.color.warning_text');
  }

  private stateBadgeBgColor(game: GameEntry): Resource {
    if (game.activeJobId > 0 || game.state === 'ready') {
      return $r('app.color.accent_surface');
    }
    if (game.state === 'sourceMissing') {
      return $r('app.color.error_surface');
    }
    return $r('app.color.warning_surface');
  }

  private iconUri(iconPath: string): string {
    try {
      return fileUri.getUriFromPath(iconPath);
    } catch (_error) {
      return '';
    }
  }

  @Builder
  private importMenu() {
    Menu() {
      MenuItem({ content: '导入游戏文件' })
        .onClick((): void => {
          void this.handleImportGame();
        })
      MenuItem({ content: '安装 prod.keys 主机密钥' })
        .onClick((): void => {
          void this.handleImportKeys();
        })
      MenuItem({ content: '安装 title.keys 产权密钥' })
        .onClick((): void => {
          void this.handleImportTitleKeys();
        })
      MenuItem({ content: '导入系统固件 (.zip)' })
        .onClick((): void => {
          void this.handleImportFirmware();
        })
      MenuItem({ content: '导入存档 (.zip)' })
        .onClick((): void => {
          void this.handleImportSave();
        })
    }
  }

  @Builder
  private filterMenu() {
    Menu() {
      MenuItemGroup({ header: '排序方式' }) {
        MenuItem({ content: this.sortMode === 'recent' ? '✓ 最近游玩' : '最近游玩' })
          .onClick((): void => {
            this.setSortMode('recent');
          })
        MenuItem({ content: this.sortMode === 'title' ? '✓ 按标题' : '按标题' })
          .onClick((): void => {
            this.setSortMode('title');
          })
        MenuItem({ content: this.sortMode === 'size' ? '✓ 按大小' : '按大小' })
          .onClick((): void => {
            this.setSortMode('size');
          })
      }

      MenuItemGroup({ header: '显示范围' }) {
        MenuItem({ content: this.showDumps ? '✓ 显示未重编译游戏 (Dumps)' : '显示未重编译游戏 (Dumps)' })
          .onClick((): void => {
            this.toggleShowDumps();
          })
        MenuItem({ content: this.filterMode === 'ready' ? '✓ 只看可游玩' : '只看可游玩' })
          .onClick((): void => {
            this.filterMode = this.filterMode === 'ready' ? 'all' : 'ready';
            this.gallerySelectedIndex = 0;
          })
      }

      MenuItemGroup({ header: '整理' }) {
        MenuItem({
          content: this.hiddenCount > 0 ? `已隐藏游戏 (${this.hiddenCount})` : '已隐藏游戏'
        })
          .onClick((): void => {
            this.openSheet('hidden');
          })
      }
    }
  }

  @Builder
  private compileProgressBanner(job: CompileJobEntry) {
    Column({ space: 8 }) {
      Row({ space: 8 }) {
        Column({ space: 2 }) {
          Row({ space: 6 }) {
            Text(job.state === 'running' ? '编译中' : (job.state === 'failed' ? '任务失败' : (job.state === 'ok' ? '编译完成' : '排队中')))
              .fontSize(10)
              .fontWeight(FontWeight.Bold)
              .fontColor(job.state === 'failed' ? $r('app.color.error_text') : $r('app.color.accent_text'))
              .padding({ left: 7, right: 7, top: 2, bottom: 2 })
              .backgroundColor(job.state === 'failed' ? $r('app.color.error_surface') : $r('app.color.accent_surface'))
              .borderRadius(7)

            Text(job.name)
              .fontSize(14)
              .fontWeight(FontWeight.Bold)
              .fontColor($r('app.color.text_primary'))
              .maxLines(1)
              .textOverflow({ overflow: TextOverflow.Ellipsis })
              .layoutWeight(1)
          }
          .width('100%')

          Text(
            job.state === 'running'
              ? (job.stepDetail.length > 0 ? job.stepDetail : (job.stepLabel.length > 0 ? job.stepLabel : '正在处理…'))
              : (job.said.length > 0 ? job.said : '点击查看队列详情与日志')
          )
            .fontSize(12)
            .fontColor($r('app.color.text_secondary'))
            .maxLines(1)
            .textOverflow({ overflow: TextOverflow.Ellipsis })
            .width('100%')
        }
        .layoutWeight(1)
        .alignItems(HorizontalAlign.Start)

        Column({ space: 2 }) {
          if (job.state === 'running' && job.percent >= 0) {
            Text(`${Math.round(job.percent)}%`)
              .fontSize(13)
              .fontWeight(FontWeight.Bold)
              .fontColor($r('app.color.accent_text'))
          }
          if (this.pendingJobCount() > 1) {
            Text(`队列 ${this.pendingJobCount()}`)
              .fontSize(11)
              .fontColor($r('app.color.text_tertiary'))
          } else {
            Text('队列 ›')
              .fontSize(11)
              .fontColor($r('app.color.text_tertiary'))
          }
        }
        .alignItems(HorizontalAlign.End)
      }
      .width('100%')

      if (job.state === 'running') {
        Progress({
          value: job.percent >= 0 ? Math.min(100, Math.max(0, job.percent)) : 0,
          total: 100,
          type: ProgressType.Linear
        })
          .width('100%')
          .height(5)
          .color($r('app.color.accent'))
          .backgroundColor($r('app.color.surface_subtle'))
      }
    }
    .width('100%')
    .padding({ left: 14, right: 14, top: 11, bottom: 11 })
    .backgroundColor($r('app.color.surface'))
    .borderRadius(18)
    .border({ width: 1, color: $r('app.color.border') })
    .shadow({ radius: 12, color: $r('app.color.elevation_1_shadow'), offsetY: 4 })
    .onClick((): void => {
      this.openSheet('queue');
    })
  }

  @Builder
  private sheetContent() {
    if (this.activeSheet === 'queue') {
      CompileQueueSheet({
        snapshot: this.jobsSnapshot,
        onClose: (): void => {
          this.closeSheet();
        }
      })
    } else if (this.activeSheet === 'gameActions' && this.selectedActionGame !== undefined) {
      GameActionsSheet({
        game: this.selectedActionGame,
        onClose: (): void => {
          this.closeSheet();
        },
        onLaunchGame: (path: string, title: string, options?: PrepareLaunchOptions): void => {
          this.onLaunchGame(path, title, options);
        },
        onOpenQueue: (): void => {
          setTimeout((): void => {
            if (this.alive) {
              this.openSheet('queue');
            }
          }, 120);
        },
        onLibraryModified: (): void => {
          void this.reloadLibrary(false);
        }
      })
    } else if (this.activeSheet === 'hidden') {
      HiddenGamesSheet({
        onClose: (): void => {
          this.closeSheet();
        },
        onRestored: (): void => {
          void this.reloadLibrary(false);
        }
      })
    } else {
      Column()
    }
  }

  @Builder
  private gameCard(game: GameEntry) {
    Row({ space: this.laneCount() > 1 ? 10 : 12 }) {
      Column() {
        if (game.icon.length > 0 && this.failedIconPaths[game.icon] !== true && this.iconUri(game.icon).length > 0) {
          Image(this.iconUri(game.icon))
            .width('100%')
            .height('100%')
            .objectFit(ImageFit.Cover)
            .syncLoad(true)
            .onError((): void => {
              this.markIconFailed(game.icon);
            })
        } else {
          SwitchArtwork({
            mode: 'cover',
            title: game.title,
            coverFontSize: this.laneCount() > 1 ? 22 : 26
          })
        }
      }
      .width(this.laneCount() > 1 ? 56 : 64)
      .height(this.laneCount() > 1 ? 56 : 64)
      .backgroundColor($r('app.color.accent_surface'))
      .borderRadius(14)
      .border({ width: '1px', color: $r('app.color.border') })
      .clip(true)

      Column({ space: 6 }) {
        Text(game.title)
          .fontSize(this.laneCount() > 1 ? 14 : 15)
          .fontWeight(FontWeight.Bold)
          .fontColor($r('app.color.text_primary'))
          .width('100%')
          .maxLines(2)
          .textOverflow({ overflow: TextOverflow.Ellipsis })

        Row({ space: 6 }) {
          Text(this.stateBadgeText(game))
            .fontSize(10)
            .fontWeight(FontWeight.Bold)
            .fontColor(this.stateBadgeTextColor(game))
            .padding({ left: 7, right: 7, top: 2, bottom: 2 })
            .backgroundColor(this.stateBadgeBgColor(game))
            .borderRadius(7)

          if (game.version.length > 0) {
            Text(`v${game.version}`)
              .fontSize(10)
              .fontColor($r('app.color.text_secondary'))
              .padding({ left: 6, right: 6, top: 2, bottom: 2 })
              .backgroundColor($r('app.color.surface_subtle'))
              .borderRadius(7)
          }

          if (game.addons > 0) {
            Text(`扩展 +${game.addons}`)
              .fontSize(10)
              .fontColor($r('app.color.text_secondary'))
              .padding({ left: 6, right: 6, top: 2, bottom: 2 })
              .backgroundColor($r('app.color.surface_subtle'))
              .borderRadius(7)
          }
        }
        .width('100%')
      }
      .layoutWeight(1)
      .alignItems(HorizontalAlign.Start)

      Row({ space: 6 }) {
        Button() {
          Image($r('app.media.ic_settings_gear'))
            .width(18)
            .height(18)
            .fillColor($r('app.color.text_secondary'))
        }
        .width(38)
        .height(38)
        .backgroundColor($r('app.color.surface_subtle'))
        .borderRadius(19)
        .accessibilityText('单游戏设置')
        .onClick((): void => {
          this.handleOpenGameSettings(game);
        })

        Button('⋯')
          .width(38)
          .height(38)
          .fontSize(18)
          .fontWeight(FontWeight.Bold)
          .fontColor($r('app.color.text_secondary'))
          .backgroundColor($r('app.color.surface_subtle'))
          .borderRadius(19)
          .accessibilityText('更多操作')
          .onClick((): void => {
            this.openSheet('gameActions', game);
          })
      }
    }
    .width('100%')
    .padding(this.laneCount() > 1 ? 11 : 14)
    .backgroundColor($r('app.color.surface'))
    .borderRadius(24)
    .border({ width: 1, color: $r('app.color.border') })
    .linearGradient({ angle: 180, colors: [[$r('app.color.sheen_top'), 0.0], [$r('app.color.sheen_bottom'), 1.0]] })
    .shadow({ radius: this.laneCount() > 1 ? 14 : 18, color: $r('app.color.elevation_1_shadow'), offsetX: 0, offsetY: 5 })
    .alignItems(VerticalAlign.Center)
    .onClick((): void => {
      void this.handleCardTap(game);
    })
  }

  @Builder
  private viewModeSwitch() {
    Row({ space: 2 }) {
      Button('书架')
        .height(34)
        .padding({ left: 10, right: 10 })
        .fontSize(12)
        .fontWeight(this.viewMode === 'shelf' ? FontWeight.Bold : FontWeight.Medium)
        .fontColor(this.viewMode === 'shelf' ? $r('app.color.accent_text') : $r('app.color.text_secondary'))
        .backgroundColor(this.viewMode === 'shelf' ? $r('app.color.accent_surface') : Color.Transparent)
        .border({ width: 1, color: this.viewMode === 'shelf' ? $r('app.color.hairline_highlight') : Color.Transparent })
        .borderRadius(16)
        .onClick((): void => {
          this.setViewMode('shelf');
        })

      Button('画廊')
        .height(34)
        .padding({ left: 10, right: 10 })
        .fontSize(12)
        .fontWeight(this.viewMode === 'gallery' ? FontWeight.Bold : FontWeight.Medium)
        .fontColor(this.viewMode === 'gallery' ? $r('app.color.accent_text') : $r('app.color.text_secondary'))
        .backgroundColor(this.viewMode === 'gallery' ? $r('app.color.accent_surface') : Color.Transparent)
        .border({ width: 1, color: this.viewMode === 'gallery' ? $r('app.color.hairline_highlight') : Color.Transparent })
        .borderRadius(16)
        .onClick((): void => {
          this.setViewMode('gallery');
        })
    }
    .height(38)
    .padding(2)
    .backgroundColor($r('app.color.surface'))
    .border({ width: 1, color: $r('app.color.border') })
    .borderRadius(19)
    .shadow({ radius: 10, color: $r('app.color.elevation_1_shadow'), offsetY: 3 })
    .alignItems(VerticalAlign.Center)
  }

  @Builder
  private emptyStateView() {
    Scroll() {
      Column({ space: 16 }) {
        SwitchArtwork({ mode: 'empty' })
          .constraintSize({ maxWidth: 320 })
        Text(this.games.length > 0 ? '当前筛选下没有游戏' : '还没有游戏')
          .fontSize(18)
          .fontWeight(FontWeight.Bold)
          .fontColor($r('app.color.text_primary'))
        Text(
          this.games.length > 0
            ? '可重置筛选以查看全部游戏，包括尚未重编译的镜像文件。'
            : '点击右上角「+」导入 Switch 游戏文件与 prod.keys 密钥。'
        )
          .fontSize(13)
          .lineHeight(20)
          .fontColor($r('app.color.text_tertiary'))
          .textAlign(TextAlign.Center)
          .constraintSize({ maxWidth: 320 })

        if (this.games.length > 0) {
          Button('重置筛选')
            .height(42)
            .padding({ left: 22, right: 22 })
            .fontSize(14)
            .fontWeight(FontWeight.Medium)
            .fontColor($r('app.color.on_accent'))
            .backgroundColor($r('app.color.accent'))
            .borderRadius(999)
            .shadow({ radius: 10, color: $r('app.color.artwork_red_glow'), offsetY: 3 })
            .onClick((): void => {
              this.resetFilters();
            })
        } else {
          Button('导入游戏文件')
            .height(42)
            .padding({ left: 22, right: 22 })
            .fontSize(14)
            .fontWeight(FontWeight.Medium)
            .fontColor($r('app.color.on_accent'))
            .backgroundColor($r('app.color.accent'))
            .borderRadius(999)
            .shadow({ radius: 10, color: $r('app.color.artwork_red_glow'), offsetY: 3 })
            .enabled(!this.importBusy)
            .onClick((): void => {
              void this.handleImportGame();
            })
        }
      }
      .width('100%')
      .padding({ top: 24, bottom: 116 })
      .alignItems(HorizontalAlign.Center)
    }
    .width('100%')
    .height('100%')
    .edgeEffect(EdgeEffect.Spring, { alwaysEnabled: true })
  }

  build() {
    Stack({ alignContent: Alignment.TopStart }) {
      Column()
        .width(360)
        .height(360)
        .borderRadius(999)
        .radialGradient({
          center: ['50%', '50%'],
          radius: 180,
          colors: [
            [$r('app.color.page_glow_red'), 0.0],
            [$r('app.color.page_glow_red_end'), 1.0]
          ]
        })
        .position({ x: -120, y: -140 })
        .hitTestBehavior(HitTestMode.None)

      Column()
        .width(340)
        .height(340)
        .borderRadius(999)
        .radialGradient({
          center: ['50%', '50%'],
          radius: 170,
          colors: [
            [$r('app.color.page_glow_white'), 0.0],
            [$r('app.color.page_glow_white_end'), 1.0]
          ]
        })
        .position({ x: '58%', y: '68%' })
        .hitTestBehavior(HitTestMode.None)

      Column({ space: 12 }) {
        // 顶部栏：ZheNS + 数量胶囊 + 书架/画廊切换 + 筛选 + 圆形 + 导入按钮
      Row({ space: 6 }) {
        Row({ space: 8 }) {
          Text('ZheNS')
            .fontSize(this.isLandscape() ? 22 : 24)
            .fontWeight(FontWeight.Bold)
            .fontColor($r('app.color.text_primary'))
            .maxLines(1)
            .textOverflow({ overflow: TextOverflow.Ellipsis })
          Text(`${this.visibleGames().length}`)
            .fontSize(11)
            .height(22)
            .textAlign(TextAlign.Center)
            .fontWeight(FontWeight.Bold)
            .fontColor($r('app.color.accent_text'))
            .padding({ left: 8, right: 8, top: 3, bottom: 3 })
            .backgroundColor($r('app.color.accent_surface'))
            .borderRadius(999)
        }
        .layoutWeight(1)
        .alignItems(VerticalAlign.Center)

        this.viewModeSwitch()

        // 筛选 / 排序 / 已隐藏游戏入口
        Button(this.hasActiveFilter() ? '筛选·已启' : (this.hiddenCount > 0 ? `筛选·${this.hiddenCount}` : '筛选'))
          .height(38)
          .padding({ left: 11, right: 11 })
          .fontSize(12)
          .fontWeight(FontWeight.Medium)
          .fontColor(this.hasActiveFilter() || this.hiddenCount > 0 ? $r('app.color.accent_text') : $r('app.color.text_secondary'))
          .backgroundColor(this.hasActiveFilter() ? $r('app.color.accent_surface') : $r('app.color.surface'))
          .border({ width: 1, color: $r('app.color.border') })
          .borderRadius(19)
          .shadow({ radius: 10, color: $r('app.color.elevation_1_shadow'), offsetY: 3 })
          .bindMenu(this.filterMenu())

        // 圆形 + 导入按钮
        Button('+')
          .width(38)
          .height(38)
          .fontSize(22)
          .fontWeight(FontWeight.Medium)
          .fontColor($r('app.color.on_accent'))
          .backgroundColor($r('app.color.accent'))
          .borderRadius(19)
          .shadow({ radius: 10, color: $r('app.color.artwork_red_glow'), offsetY: 3 })
          .border({ width: 1, color: $r('app.color.hairline_highlight') })
          .accessibilityText('导入游戏或密钥')
          .enabled(!this.importBusy)
          .bindMenu(this.importMenu())
      }
      .width('100%')
      .alignItems(VerticalAlign.Center)

      if (this.importBusy && this.importBusyText.length > 0) {
        Column({ space: 6 }) {
          Row({ space: 8 }) {
            LoadingProgress().width(18).height(18).color($r('app.color.accent'))
            Text(this.importBusyText)
              .fontSize(13)
              .fontColor($r('app.color.accent_text'))
              .layoutWeight(1)
          }
          .width('100%')
          if (this.importProgressPercent >= 0) {
            Progress({
              value: this.importProgressPercent,
              total: 100,
              type: ProgressType.Linear
            })
              .width('100%')
              .height(5)
              .color($r('app.color.accent'))
              .backgroundColor($r('app.color.surface_subtle'))
          }
        }
        .width('100%')
        .padding({ left: 14, right: 14, top: 10, bottom: 10 })
        .backgroundColor($r('app.color.accent_surface'))
        .borderRadius(14)
      }

      if (!this.keysInstalled) {
        Row({ space: 10 }) {
          Column({ space: 2 }) {
            Text('尚未安装 prod.keys')
              .fontSize(13)
              .fontWeight(FontWeight.Bold)
              .fontColor($r('app.color.warning_text'))
            Text('导入密钥后即可解包并编译游戏镜像')
              .fontSize(12)
              .fontColor($r('app.color.warning_text'))
          }
          .layoutWeight(1)
          .alignItems(HorizontalAlign.Start)

          Button('导入密钥')
            .height(38)
            .padding({ left: 14, right: 14 })
            .fontSize(12)
            .fontWeight(FontWeight.Medium)
            .fontColor($r('app.color.on_accent'))
            .backgroundColor($r('app.color.accent'))
            .borderRadius(999)
            .enabled(!this.importBusy)
            .onClick((): void => {
              void this.handleImportKeys();
            })
        }
        .width('100%')
        .padding({ left: 14, right: 14, top: 11, bottom: 11 })
        .backgroundColor($r('app.color.warning_surface'))
        .borderRadius(16)
      }

      if (this.activeOrLatestJob() !== undefined) {
        this.compileProgressBanner(this.activeOrLatestJob() as CompileJobEntry)
      }

      if (this.loadError.length > 0) {
        StatusBanner({
          tone: 'error',
          message: this.loadError
        })
      }

      if (this.viewMode === 'gallery' && this.visibleGames().length > 0) {
        CoverFlow({
          games: this.visibleGames(),
          selectedIndex: this.gallerySelectedIndex,
          busy: this.busy || this.importBusy,
          landscape: this.isLandscape(),
          viewportWidth: this.panelWidth > 0 ? this.panelWidth : 360,
          viewportHeight: this.panelHeight > 0 ? this.panelHeight : 640,
          onSelectIndex: (index: number): void => {
            this.gallerySelectedIndex = index;
          },
          onPrimaryAction: (game: GameEntry): void => {
            void this.handleCardTap(game);
          },
          onOpenSettings: (game: GameEntry): void => {
            this.handleOpenGameSettings(game);
          },
          onOpenMore: (game: GameEntry): void => {
            this.openSheet('gameActions', game);
          }
        })
      } else {
        Refresh({ refreshing: $$this.refreshing }) {
          if (this.visibleGames().length === 0 && !this.loading) {
            this.emptyStateView()
          } else {
            List({ space: this.laneCount() > 1 ? 10 : 12 }) {
              ForEach(this.visibleGames(), (game: GameEntry) => {
                ListItem() {
                  this.gameCard(game)
                }
              }, (game: GameEntry): string => `${game.id}:${game.state}:${game.kind}:${game.title}:${game.icon}:${game.recentRank}:${game.activeJobId}:${this.sortMode}`)
            }
            .lanes(this.laneCount(), 10)
            .contentEndOffset(116)
            .width('100%')
            .height('100%')
            .scrollBar(BarState.Auto)
            .edgeEffect(EdgeEffect.Spring, { alwaysEnabled: true })
          }
        }
        .onRefreshing((): void => {
          void this.reloadLibrary(true);
        })
        .width('100%')
        .layoutWeight(1)
      }
    }
    .padding({
      left: this.isLandscape() ? 16 : 18,
      right: this.isLandscape() ? 16 : 18,
      top: this.isLandscape() ? 10 : 18,
      bottom: 0
    })
    .width('100%')
    .height('100%')
    .alignItems(HorizontalAlign.Start)
    .backgroundColor(Color.Transparent)
    }
    .width('100%')
    .height('100%')
    .backgroundColor($r('app.color.page_background'))
    .clip(true)
    .bindSheet($$this.sheetVisible, this.sheetContent(), {
      height: SheetSize.LARGE,
      radius: LengthMetrics.vp(28),
      dragBar: true,
      showClose: false,
      backgroundColor: $r('app.color.page_background'),
      onDisappear: (): void => {
        this.activeSheet = 'none';
      }
    })
    .onAreaChange((_oldArea: Area, area: Area): void => {
      const w: number = Number.parseFloat(String(area.width));
      const h: number = Number.parseFloat(String(area.height));
      if (Number.isFinite(w) && w > 0) {
        this.panelWidth = w;
      }
      if (Number.isFinite(h) && h > 0) {
        this.panelHeight = h;
      }
    })
  }
}
