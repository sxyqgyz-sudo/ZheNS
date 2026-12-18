// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
import { common } from '@kit.AbilityKit';
import { displaySync } from '@kit.ArkGraphics2D';
import { display, LengthMetrics, window } from '@kit.ArkUI';
import { hilog } from '@kit.PerformanceAnalysisKit';
import {
  ControllerAppletRequestEvent,
  FRONTEND_EVENTS,
  RuntimeFatalEvent,
  RuntimeLoadingEvent,
  RuntimeToastEvent,
  RuntimeUiAction,
  SwkbdRequestEvent
} from '../../native/FrontendEvents';
import {
  controlVpadLiveEdit,
  exportDiagnosticLogs,
  ExportLogsResult,
  fetchSettingsValues,
  pollRuntimeHudSnapshot,
  quitRunningGame,
  ReadSettingsResult,
  reloadGameSettings,
  resolveControllerApplet,
  RuntimeHudSnapshot,
  setDisplayRotation,
  setGamePaused,
  submitSwkbdResult,
  updateSettingValue,
  WriteSettingResult
} from '../../native/NativeBridge';
import { showToastMessage } from '../../services/DialogService';
import { APP_STORAGE_IN_GAME_EXPORT_LOG_KEY } from '../../services/PreferencesStore';
import { fallbackGlassBlurStyle } from '../../theme/LiquidGlass';
import { GamepadMapperSheet } from '../settings/GamepadMapperSheet';
import { GameSessionDrawer } from './GameSessionDrawer';
import { VpadLayoutOverlay } from './VpadLayoutOverlay';

interface HudButtonBitSpec {
  bit: number;
  label: string;
}

const HUD_BUTTON_SPECS: HudButtonBitSpec[] = [
  { bit: 0, label: 'A' },
  { bit: 1, label: 'B' },
  { bit: 2, label: 'X' },
  { bit: 3, label: 'Y' },
  { bit: 6, label: 'L' },
  { bit: 7, label: 'R' },
  { bit: 8, label: 'ZL' },
  { bit: 9, label: 'ZR' },
  { bit: 10, label: '+' },
  { bit: 11, label: '−' },
  { bit: 4, label: 'L3' },
  { bit: 5, label: 'R3' },
  { bit: 13, label: '↑' },
  { bit: 15, label: '↓' },
  { bit: 12, label: '←' },
  { bit: 14, label: '→' }
];

@Component
export struct GameSurface {
  @Prop isGameMode: boolean = true;
  @Prop gamePath: string = '';
  @Prop gameTitle: string = '';
  @Prop @Watch('onMenuToggleSerial') menuToggleSerial: number = 0;
  @StorageLink('scarletImportState') private importState: string = '';
  @StorageLink('scarletVersion') private versionName: string = '';
  @StorageLink('scarletExecutionPolicyAtStart') private executionPolicyAtStart: string = '';
  @StorageLink('scarletStartupError') private startupError: string = '';
  @StorageLink('scarletImportDiagnostic') private importDiagnostic: string = '';
  @StorageProp(APP_STORAGE_IN_GAME_EXPORT_LOG_KEY) private showInGameExportLogButton: boolean = false;

  @State private exporting: boolean = false;
  @State private drawerVisible: boolean = false;
  @State private vpadEditActive: boolean = false;
  @State private viewportWidth: number = 0;
  @State private viewportHeight: number = 0;
  @State private topSafeInsetVp: number = 6;

  // 现代运行态浮层状态（替代原版像素风 notice / wait_screen / fatal / swkbd / controller applet / HUD）
  @State private toastText: string = '';
  @State private toastCategory: string = 'info';
  @State private loadingActive: boolean = false;
  @State private loadingPhase: string = '';
  @State private loadingTitle: string = '';
  @State private loadingDetail: string = '';
  @State private loadingValue: number = 0;
  @State private loadingTotal: number = 0;

  @State private fatalActive: boolean = false;
  @State private fatalTitle: string = '';
  @State private fatalMessage: string = '';
  @State private fatalLogPath: string = '';

  @State private swkbdActive: boolean = false;
  @State private swkbdTicket: number = 0;
  @State private swkbdHeader: string = '';
  @State private swkbdSub: string = '';
  @State private swkbdGuide: string = '';
  @State private swkbdOkLabel: string = '确定';
  @State private swkbdDraft: string = '';
  @State private swkbdMinLen: number = 0;
  @State private swkbdMaxLen: number = 500;
  @State private swkbdPassword: boolean = false;
  @State private swkbdNumbers: boolean = false;
  @State private swkbdError: string = '';

  @State private ctrlAppletActive: boolean = false;
  @State private ctrlAppletTicket: number = 0;
  @State private ctrlAppletHead: string = '';
  @State private ctrlAppletEach: string = '';
  @State private ctrlAppletLost: string = '';
  @State private ctrlAppletMinPlayers: number = 1;
  @State private ctrlAppletMaxPlayers: number = 1;
  @State private ctrlAppletConnected: number = 0;
  @State private ctrlMapperSheetVisible: boolean = false;

  @State private statsHudEnabled: boolean = false;
  @State private statsHudCorner: string = 'tl';
  @State private statsHudLine1: string = '';
  @State private statsHudLine2: string = '';
  @State private showcaseHudEnabled: boolean = false;
  @State private showcaseHudCorner: string = 'tr';
  @State private showcaseHudText: string = '';

  private alive: boolean = false;
  private frameSync: displaySync.DisplaySync | undefined = undefined;
  private displayListenerActive: boolean = false;
  private lastPublishedRotation: number = -1;
  private unsubscribeFrontendEvents: (() => void) | undefined = undefined;
  private toastClearTimer: number | undefined = undefined;
  private hudPollTimer: number | undefined = undefined;

  private readonly onDisplaySyncFrame: (info: displaySync.IntervalInfo) => void =
    (_info: displaySync.IntervalInfo): void => {};
  private readonly onDisplayChange: (displayId: number) => void = (_displayId: number): void => {
    this.syncDisplayRotation();
    void this.refreshTopSafeInset();
  };

  private syncDisplayRotation(): void {
    try {
      const rot: number = display.getDefaultDisplaySync().rotation;
      if (typeof rot === 'number' && Number.isFinite(rot)) {
        const norm: number = Math.trunc(rot) & 3;
        if (norm !== this.lastPublishedRotation) {
          this.lastPublishedRotation = norm;
          setDisplayRotation(norm);
        }
      }
    } catch (_error) {
      // 忽略异常
    }
  }

  private async refreshTopSafeInset(): Promise<void> {
    try {
      const uiCtx = this.getUIContext();
      const context = uiCtx.getHostContext() as common.UIAbilityContext;
      const win: window.Window = await window.getLastWindow(context);
      let maxTopPx: number = 0;
      const sysAvoid: window.AvoidArea = win.getWindowAvoidArea(window.AvoidAreaType.TYPE_SYSTEM);
      if (sysAvoid.topRect.height > 0) {
        const sysBottomPx: number = sysAvoid.topRect.top + sysAvoid.topRect.height;
        if (sysBottomPx > maxTopPx) {
          maxTopPx = sysBottomPx;
        }
      }
      const cutoutAvoid: window.AvoidArea = win.getWindowAvoidArea(window.AvoidAreaType.TYPE_CUTOUT);
      if (cutoutAvoid.topRect.height > 0) {
        const cutBottomPx: number = cutoutAvoid.topRect.top + cutoutAvoid.topRect.height;
        if (cutBottomPx > maxTopPx) {
          maxTopPx = cutBottomPx;
        }
      }
      const computedVp: number = maxTopPx > 0 ? Math.ceil(uiCtx.px2vp(maxTopPx)) + 2 : 6;
      const clampedVp: number = Math.max(6, Math.min(56, computedVp));
      if (this.alive && clampedVp !== this.topSafeInsetVp) {
        this.topSafeInsetVp = clampedVp;
      }
    } catch (_error) {
      // 无法读取避让区时保留默认 6vp 顶部安全边距
    }
  }

  aboutToAppear(): void {
    this.alive = true;
    this.lastPublishedRotation = -1;
    this.syncDisplayRotation();
    void this.refreshTopSafeInset();
    if (!this.displayListenerActive) {
      try {
        display.on('change', this.onDisplayChange);
        this.displayListenerActive = true;
      } catch (_error) {
        this.displayListenerActive = false;
      }
    }
    if (this.isGameMode) {
      this.subscribeRuntimeEvents();
      this.startHudPolling();
      if (this.frameSync === undefined) {
        try {
          const sync: displaySync.DisplaySync = displaySync.create();
          sync.setExpectedFrameRateRange({ min: 60, max: 120, expected: 60 });
          sync.on('frame', this.onDisplaySyncFrame);
          sync.start();
          this.frameSync = sync;
          hilog.info(0x0000, 'ScarletNX', 'OHOS_DISPLAY_SYNC active=1 min=60 max=120 expected=60');
        } catch (error) {
          hilog.warn(0x0000, 'ScarletNX', 'OHOS_DISPLAY_SYNC failed: %{public}s', String(error));
        }
      }
    }
  }

  aboutToDisappear(): void {
    this.alive = false;
    if (this.toastClearTimer !== undefined) {
      clearTimeout(this.toastClearTimer);
      this.toastClearTimer = undefined;
    }
    if (this.hudPollTimer !== undefined) {
      clearInterval(this.hudPollTimer);
      this.hudPollTimer = undefined;
    }
    if (this.unsubscribeFrontendEvents !== undefined) {
      this.unsubscribeFrontendEvents();
      this.unsubscribeFrontendEvents = undefined;
    }
    if (this.vpadEditActive) {
      this.vpadEditActive = false;
      controlVpadLiveEdit('exit', -1, 0);
    }
    if (this.drawerVisible) {
      this.drawerVisible = false;
      setGamePaused(false);
    }
    if (this.displayListenerActive) {
      try {
        display.off('change', this.onDisplayChange);
      } catch (_error) {
        // 忽略注销异常
      }
      this.displayListenerActive = false;
    }
    const sync: displaySync.DisplaySync | undefined = this.frameSync;
    if (sync !== undefined) {
      try {
        sync.stop();
        sync.off('frame', this.onDisplaySyncFrame);
      } catch (error) {
        hilog.warn(0x0000, 'ScarletNX', 'OHOS_DISPLAY_SYNC stop failed: %{public}s', String(error));
      }
      this.frameSync = undefined;
    }
  }

  private subscribeRuntimeEvents(): void {
    if (this.unsubscribeFrontendEvents !== undefined) {
      this.unsubscribeFrontendEvents();
    }
    this.unsubscribeFrontendEvents = FRONTEND_EVENTS.subscribe({
      onRuntimeUi: (action: RuntimeUiAction): void => {
        if (!this.alive || !this.isGameMode) {
          return;
        }
        if (action === 'vpadEditEnded') {
          this.vpadEditActive = false;
          return;
        }
        if (action === 'toggleDrawer') {
          if (this.fatalActive) {
            return;
          }
          if (this.vpadEditActive) {
            controlVpadLiveEdit('exit', -1, 0);
            this.vpadEditActive = false;
            return;
          }
          if (this.drawerVisible) {
            this.closeDrawer();
          } else {
            this.openDrawer();
          }
        }
      },
      onRuntimeToast: (toast: RuntimeToastEvent): void => {
        if (!this.alive || !this.isGameMode || toast.message.length === 0) {
          return;
        }
        this.toastText = toast.message;
        this.toastCategory = toast.category;
        if (this.toastClearTimer !== undefined) {
          clearTimeout(this.toastClearTimer);
        }
        this.toastClearTimer = setTimeout((): void => {
          this.toastClearTimer = undefined;
          if (this.alive) {
            this.toastText = '';
          }
        }, 2600);
      },
      onRuntimeLoading: (loading: RuntimeLoadingEvent): void => {
        if (!this.alive || !this.isGameMode) {
          return;
        }
        this.loadingActive = loading.active;
        this.loadingPhase = loading.phase;
        this.loadingTitle = loading.title;
        this.loadingDetail = loading.detail;
        this.loadingValue = loading.value;
        this.loadingTotal = loading.total;
      },
      onRuntimeFatal: (fatal: RuntimeFatalEvent): void => {
        if (!this.alive || !this.isGameMode) {
          return;
        }
        this.vpadEditActive = false;
        this.drawerVisible = false;
        this.swkbdActive = false;
        this.ctrlAppletActive = false;
        this.loadingActive = false;
        this.fatalTitle = fatal.title;
        this.fatalMessage = fatal.message;
        this.fatalLogPath = fatal.logPath;
        this.fatalActive = true;
        setGamePaused(true);
      },
      onSwkbdRequest: (req: SwkbdRequestEvent): void => {
        if (!this.alive || !this.isGameMode) {
          return;
        }
        if (!req.active) {
          this.swkbdActive = false;
          return;
        }
        this.drawerVisible = false;
        this.swkbdTicket = req.ticket;
        this.swkbdHeader = req.header;
        this.swkbdSub = req.sub;
        this.swkbdGuide = req.guide;
        this.swkbdOkLabel = req.okLabel.length > 0 ? req.okLabel : '确定';
        this.swkbdDraft = req.initialText;
        this.swkbdMinLen = Math.max(0, req.minLen);
        this.swkbdMaxLen = req.maxLen > 0 ? req.maxLen : 500;
        this.swkbdPassword = req.password;
        this.swkbdNumbers = req.numbers;
        this.swkbdError = '';
        this.swkbdActive = true;
      },
      onControllerAppletRequest: (req: ControllerAppletRequestEvent): void => {
        if (!this.alive || !this.isGameMode) {
          return;
        }
        if (!req.active) {
          this.ctrlAppletActive = false;
          return;
        }
        this.drawerVisible = false;
        this.ctrlAppletTicket = req.ticket;
        this.ctrlAppletHead = req.head;
        this.ctrlAppletEach = req.each;
        this.ctrlAppletLost = req.lost;
        this.ctrlAppletMinPlayers = req.minPlayers;
        this.ctrlAppletMaxPlayers = req.maxPlayers;
        this.ctrlAppletConnected = req.connectedCount;
        this.ctrlAppletActive = true;
      }
    });
  }

  private startHudPolling(): void {
    if (this.hudPollTimer !== undefined) {
      clearInterval(this.hudPollTimer);
    }
    this.hudPollTimer = setInterval((): void => {
      if (!this.alive || !this.isGameMode || this.drawerVisible || this.fatalActive) {
        return;
      }
      const snap: RuntimeHudSnapshot = pollRuntimeHudSnapshot();
      if (!snap.ok || !snap.running) {
        this.statsHudEnabled = false;
        this.showcaseHudEnabled = false;
        return;
      }
      this.statsHudEnabled = snap.statsEnabled;
      this.statsHudCorner = snap.statsCorner.length > 0 ? snap.statsCorner : 'tl';
      if (snap.statsEnabled) {
        this.statsHudLine1 = `${snap.fps.toFixed(1)} FPS · ${snap.frameMs.toFixed(1)} ms · CPU ${snap.cpuPercent}%`;
        this.statsHudLine2 = `RAM ${snap.rssMiB} MiB · VRAM ${snap.gpuMiB} MiB`;
      }
      this.showcaseHudEnabled = snap.showcaseEnabled;
      this.showcaseHudCorner = snap.showcaseCorner.length > 0 ? snap.showcaseCorner : 'tr';
      if (snap.showcaseEnabled) {
        this.showcaseHudText = this.formatInputShowcase(snap);
      }
    }, 280);
  }

  private formatInputShowcase(snap: RuntimeHudSnapshot): string {
    const pressed: string[] = [];
    const maskLo: number = snap.buttonsLo >>> 0;
    for (let i: number = 0; i < HUD_BUTTON_SPECS.length; i++) {
      const spec: HudButtonBitSpec = HUD_BUTTON_SPECS[i];
      if ((maskLo & (1 << spec.bit)) !== 0) {
        pressed.push(spec.label);
      }
    }
    const lxPct: number = Math.round((snap.lx / 32767) * 100);
    const lyPct: number = Math.round((snap.ly / 32767) * 100);
    const rxPct: number = Math.round((snap.rx / 32767) * 100);
    const ryPct: number = Math.round((snap.ry / 32767) * 100);
    const btnPart: string = pressed.length > 0 ? pressed.join(' ') : '无按键';
    return `${btnPart}  |  L(${lxPct},${lyPct}) R(${rxPct},${ryPct})`;
  }

  private async handleExportLogs(): Promise<void> {
    if (this.exporting) {
      return;
    }
    this.exporting = true;
    try {
      const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
      const result: ExportLogsResult = await exportDiagnosticLogs(
        context,
        this.versionName,
        this.executionPolicyAtStart,
        this.startupError,
        this.importDiagnostic
      );
      if (this.alive && !result.cancelled && result.message.length > 0) {
        showToastMessage(this.getUIContext(), result.message);
      }
    } finally {
      if (this.alive) {
        this.exporting = false;
      }
    }
  }

  private openDrawer(): void {
    if (!this.drawerVisible && this.isGameMode && !this.fatalActive) {
      if (this.vpadEditActive) {
        controlVpadLiveEdit('exit', -1, 0);
        this.vpadEditActive = false;
      }
      this.drawerVisible = true;
      setGamePaused(true);
    }
  }

  private closeDrawer(): void {
    if (this.drawerVisible) {
      this.drawerVisible = false;
      setGamePaused(false);
    }
  }

  private onMenuToggleSerial(): void {
    if (!this.isGameMode || this.fatalActive) {
      return;
    }
    if (this.vpadEditActive) {
      controlVpadLiveEdit('exit', -1, 0);
      this.vpadEditActive = false;
      return;
    }
    if (this.drawerVisible) {
      this.closeDrawer();
    } else {
      this.openDrawer();
    }
  }

  private handleQuitGame(): void {
    this.fatalActive = false;
    this.swkbdActive = false;
    this.ctrlAppletActive = false;
    this.closeDrawer();
    quitRunningGame();
  }

  private handleSubmitSwkbd(cancelled: boolean): void {
    if (!cancelled) {
      if (this.swkbdDraft.length < this.swkbdMinLen) {
        this.swkbdError = `至少需要输入 ${this.swkbdMinLen} 个字符`;
        return;
      }
      if (this.swkbdMaxLen > 0 && this.swkbdDraft.length > this.swkbdMaxLen) {
        this.swkbdError = `最多允许输入 ${this.swkbdMaxLen} 个字符`;
        return;
      }
    }
    submitSwkbdResult(this.swkbdTicket, cancelled, cancelled ? '' : this.swkbdDraft);
    this.swkbdActive = false;
    this.swkbdError = '';
  }

  private handleResolveControllerApplet(cancelled: boolean): void {
    resolveControllerApplet(this.ctrlAppletTicket, cancelled);
    this.ctrlAppletActive = false;
  }

  private currentGamepadMapRaw(): string {
    const read: ReadSettingsResult = fetchSettingsValues(this.gamePath);
    const entry = read.values['gamepad_map'];
    return entry !== undefined ? entry.raw : '';
  }

  private hudCornerAlignment(corner: string): Alignment {
    if (corner === 'tr') {
      return Alignment.TopEnd;
    }
    if (corner === 'bl') {
      return Alignment.BottomStart;
    }
    if (corner === 'br') {
      return Alignment.BottomEnd;
    }
    return Alignment.TopStart;
  }

  @Builder
  private ControllerAppletMapperSheetBuilder() {
    GamepadMapperSheet({
      settingKey: 'gamepad_map',
      title: '手柄按键映射',
      currentRaw: this.currentGamepadMapRaw(),
      isGameScope: true,
      onSave: (newVal: string | null): void => {
        const res: WriteSettingResult = updateSettingValue(this.gamePath, 'gamepad_map', newVal);
        if (res.ok) {
          reloadGameSettings();
        }
        this.ctrlMapperSheetVisible = false;
      },
      onClose: (): void => {
        this.ctrlMapperSheetVisible = false;
      }
    })
  }

  @Builder
  private HudOverlays() {
    if (this.isGameMode && !this.drawerVisible && !this.fatalActive) {
      if (this.statsHudEnabled && this.statsHudLine1.length > 0) {
        Stack({ alignContent: this.hudCornerAlignment(this.statsHudCorner) }) {
          Column({ space: 2 }) {
            Text(this.statsHudLine1)
              .fontSize(11)
              .fontWeight(FontWeight.Bold)
              .fontColor('#E6FFFFFF')
            Text(this.statsHudLine2)
              .fontSize(10)
              .fontColor('#B3FFFFFF')
          }
          .alignItems(HorizontalAlign.Start)
          .padding({ left: 10, right: 10, top: 6, bottom: 6 })
          .backgroundColor('#A612151E')
          .border({ width: '1px', color: '#33FFFFFF' })
          .borderRadius(12)
          .margin({
            top: Math.max(8, this.topSafeInsetVp + 2),
            bottom: 12,
            left: 14,
            right: 14
          })
        }
        .width('100%')
        .height('100%')
        .hitTestBehavior(HitTestMode.None)
        .zIndex(3)
      }

      if (this.showcaseHudEnabled && this.showcaseHudText.length > 0) {
        Stack({
          alignContent: this.hudCornerAlignment(
            this.statsHudEnabled && this.showcaseHudCorner === this.statsHudCorner
              ? (this.showcaseHudCorner === 'tl' ? 'tr' : 'tl')
              : this.showcaseHudCorner
          )
        }) {
          Text(this.showcaseHudText)
            .fontSize(11)
            .fontWeight(FontWeight.Medium)
            .fontColor('#E6FFFFFF')
            .padding({ left: 10, right: 10, top: 6, bottom: 6 })
            .backgroundColor('#A612151E')
            .border({ width: '1px', color: '#33FFFFFF' })
            .borderRadius(12)
            .margin({
              top: Math.max(8, this.topSafeInsetVp + 2),
              bottom: 12,
              left: 14,
              right: 14
            })
        }
        .width('100%')
        .height('100%')
        .hitTestBehavior(HitTestMode.None)
        .zIndex(3)
      }
    }
  }

  @Builder
  private RuntimeLoadingOverlay() {
    if (this.isGameMode && this.loadingActive && !this.fatalActive) {
      Stack({ alignContent: this.loadingPhase === 'closing' ? Alignment.Center : Alignment.BottomEnd }) {
        Column({ space: 6 }) {
          Row({ space: 10 }) {
            LoadingProgress()
              .width(20)
              .height(20)
              .color($r('app.color.accent'))
            Column({ space: 2 }) {
              Text(this.loadingTitle.length > 0 ? this.loadingTitle : '正在处理…')
                .fontSize(13)
                .fontWeight(FontWeight.Bold)
                .fontColor('#FFFFFF')
                .maxLines(1)
              if (this.loadingDetail.length > 0) {
                Text(this.loadingDetail)
                  .fontSize(11)
                  .fontColor('#CCFFFFFF')
                  .maxLines(1)
              }
            }
            .alignItems(HorizontalAlign.Start)
          }
          if (this.loadingTotal > 0) {
            Progress({
              value: Math.min(this.loadingValue, this.loadingTotal),
              total: this.loadingTotal,
              type: ProgressType.Linear
            })
              .width(200)
              .color($r('app.color.accent'))
          }
        }
        .padding({ left: 16, right: 16, top: 12, bottom: 12 })
        .backgroundColor('#D9161922')
        .backgroundBlurStyle(fallbackGlassBlurStyle())
        .border({ width: 1, color: '#33FFFFFF' })
        .borderRadius(18)
        .margin({ right: 18, bottom: 18 })
      }
      .width('100%')
      .height('100%')
      .backgroundColor(this.loadingPhase === 'closing' ? '#66000000' : Color.Transparent)
      .hitTestBehavior(this.loadingPhase === 'closing' ? HitTestMode.Block : HitTestMode.None)
      .zIndex(11)
    }
  }

  @Builder
  private SwkbdModalOverlay() {
    if (this.isGameMode && this.swkbdActive && !this.fatalActive) {
      Column() {
        Column({ space: 12 }) {
          Text(this.swkbdHeader.length > 0 ? this.swkbdHeader : '游戏请求输入文本')
            .fontSize(18)
            .fontWeight(FontWeight.Bold)
            .fontColor($r('app.color.text_primary'))
            .width('100%')

          if (this.swkbdSub.length > 0) {
            Text(this.swkbdSub)
              .fontSize(13)
              .fontColor($r('app.color.text_secondary'))
              .width('100%')
          }

          TextInput({
            text: this.swkbdDraft,
            placeholder: this.swkbdGuide.length > 0 ? this.swkbdGuide : '请输入内容…'
          })
            .width('100%')
            .height(46)
            .fontSize(15)
            .maxLength(this.swkbdMaxLen > 0 ? this.swkbdMaxLen : 500)
            .type(
              this.swkbdPassword
                ? InputType.Password
                : (this.swkbdNumbers ? InputType.Number : InputType.Normal)
            )
            .backgroundColor($r('app.color.surface_subtle'))
            .borderRadius(14)
            .onChange((val: string): void => {
              this.swkbdDraft = val;
              this.swkbdError = '';
            })

          Row() {
            Text(this.swkbdError.length > 0 ? this.swkbdError : `字符长度：${this.swkbdDraft.length} / ${this.swkbdMaxLen}`)
              .fontSize(12)
              .fontColor(this.swkbdError.length > 0 ? $r('app.color.destructive') : $r('app.color.text_tertiary'))
          }
          .width('100%')

          Row({ space: 10 }) {
            Button('取消')
              .layoutWeight(1)
              .height(42)
              .fontSize(14)
              .fontColor($r('app.color.text_secondary'))
              .backgroundColor($r('app.color.surface_subtle'))
              .borderRadius(999)
              .onClick((): void => {
                this.handleSubmitSwkbd(true);
              })
            Button(this.swkbdOkLabel)
              .layoutWeight(1)
              .height(42)
              .fontSize(14)
              .fontWeight(FontWeight.Bold)
              .fontColor($r('app.color.on_accent'))
              .backgroundColor($r('app.color.accent'))
              .borderRadius(999)
              .onClick((): void => {
                this.handleSubmitSwkbd(false);
              })
          }
          .width('100%')
        }
        .width('86%')
        .constraintSize({ maxWidth: 440 })
        .padding(20)
        .backgroundColor($r('app.color.surface'))
        .borderRadius(24)
        .shadow({ radius: 28, color: '#55000000', offsetY: 8 })
      }
      .width('100%')
      .height('100%')
      .justifyContent(FlexAlign.Center)
      .alignItems(HorizontalAlign.Center)
      .backgroundColor('#73000000')
      .zIndex(13)
    }
  }

  @Builder
  private ControllerAppletOverlay() {
    if (this.isGameMode && this.ctrlAppletActive && !this.fatalActive) {
      Column() {
        Column({ space: 12 }) {
          Text(this.ctrlAppletHead.length > 0 ? this.ctrlAppletHead : '控制器连接确认')
            .fontSize(18)
            .fontWeight(FontWeight.Bold)
            .fontColor($r('app.color.text_primary'))
            .width('100%')

          if (this.ctrlAppletEach.length > 0) {
            Text(this.ctrlAppletEach)
              .fontSize(13)
              .fontColor($r('app.color.text_secondary'))
              .width('100%')
          }

          if (this.ctrlAppletLost.length > 0) {
            Text(`已断开控制器：${this.ctrlAppletLost}`)
              .fontSize(12)
              .fontColor($r('app.color.destructive'))
              .width('100%')
          }

          Text(`要求玩家数：${this.ctrlAppletMinPlayers} ~ ${this.ctrlAppletMaxPlayers} 人 · 当前已就绪控制器：${Math.max(1, this.ctrlAppletConnected)}`)
            .fontSize(12)
            .fontColor($r('app.color.accent_text'))
            .width('100%')
            .padding(10)
            .backgroundColor($r('app.color.accent_surface'))
            .borderRadius(12)

          Button('调整手柄按键映射')
            .width('100%')
            .height(38)
            .fontSize(13)
            .fontColor($r('app.color.text_primary'))
            .backgroundColor($r('app.color.surface_subtle'))
            .borderRadius(999)
            .onClick((): void => {
              this.ctrlMapperSheetVisible = true;
            })

          Row({ space: 10 }) {
            Button('取消')
              .layoutWeight(1)
              .height(42)
              .fontSize(14)
              .fontColor($r('app.color.text_secondary'))
              .backgroundColor($r('app.color.surface_subtle'))
              .borderRadius(999)
              .onClick((): void => {
                this.handleResolveControllerApplet(true);
              })
            Button('继续游戏')
              .layoutWeight(1)
              .height(42)
              .fontSize(14)
              .fontWeight(FontWeight.Bold)
              .fontColor($r('app.color.on_accent'))
              .backgroundColor($r('app.color.accent'))
              .borderRadius(999)
              .onClick((): void => {
                this.handleResolveControllerApplet(false);
              })
          }
          .width('100%')
        }
        .width('86%')
        .constraintSize({ maxWidth: 440 })
        .padding(20)
        .backgroundColor($r('app.color.surface'))
        .borderRadius(24)
        .shadow({ radius: 28, color: '#55000000', offsetY: 8 })
      }
      .width('100%')
      .height('100%')
      .justifyContent(FlexAlign.Center)
      .alignItems(HorizontalAlign.Center)
      .backgroundColor('#73000000')
      .zIndex(14)
    }
  }

  @Builder
  private FatalErrorOverlay() {
    if (this.fatalActive) {
      Column() {
        Column({ space: 14 }) {
          Text(this.fatalTitle.length > 0 ? this.fatalTitle : '游戏运行遇到不可恢复错误')
            .fontSize(18)
            .fontWeight(FontWeight.Bold)
            .fontColor($r('app.color.text_primary'))
            .width('100%')

          Scroll() {
            Text(this.fatalMessage)
              .fontSize(13)
              .lineHeight(20)
              .fontColor($r('app.color.text_secondary'))
              .width('100%')
          }
          .width('100%')
          .constraintSize({ maxHeight: 180 })
          .padding(12)
          .backgroundColor($r('app.color.surface_subtle'))
          .borderRadius(14)

          Row({ space: 10 }) {
            Button(this.exporting ? '正在导出…' : '导出诊断日志')
              .layoutWeight(1)
              .height(42)
              .fontSize(14)
              .fontColor($r('app.color.text_primary'))
              .backgroundColor($r('app.color.surface_subtle'))
              .borderRadius(999)
              .enabled(!this.exporting)
              .onClick((): void => {
                void this.handleExportLogs();
              })

            Button('返回游戏库')
              .layoutWeight(1)
              .height(42)
              .fontSize(14)
              .fontWeight(FontWeight.Bold)
              .fontColor($r('app.color.on_accent'))
              .backgroundColor($r('app.color.accent'))
              .borderRadius(999)
              .onClick((): void => {
                this.handleQuitGame();
              })
          }
          .width('100%')
        }
        .width('88%')
        .constraintSize({ maxWidth: 460 })
        .padding(20)
        .backgroundColor($r('app.color.surface'))
        .borderRadius(24)
        .shadow({ radius: 28, color: '#66000000', offsetY: 8 })
      }
      .width('100%')
      .height('100%')
      .justifyContent(FlexAlign.Center)
      .alignItems(HorizontalAlign.Center)
      .backgroundColor('#8C000000')
      .zIndex(20)
    }
  }

  build() {
    Stack({ alignContent: Alignment.Top }) {
      Stack({ alignContent: Alignment.Bottom }) {
        XComponent({ id: 'SDL_XComponent', type: XComponentType.SURFACE, libraryname: 'SDL3' })
          .id('SDL_XComponent')
          .width('100%')
          .height('100%')
          .onAreaChange((_oldValue: Area, newValue: Area): void => {
            const nextW: number = Number(newValue.width);
            const nextH: number = Number(newValue.height);
            if (Number.isFinite(nextW) && nextW > 0 && nextW !== this.viewportWidth) {
              this.viewportWidth = nextW;
            }
            if (Number.isFinite(nextH) && nextH > 0 && nextH !== this.viewportHeight) {
              this.viewportHeight = nextH;
            }
            this.syncDisplayRotation();
            void this.refreshTopSafeInset();
          })

        if (this.importState.length > 0) {
          Text(this.importState)
            .fontSize(14)
            .fontColor(Color.White)
            .padding({ left: 16, right: 16, top: 10, bottom: 10 })
            .backgroundColor('#DD24242C')
            .borderRadius(12)
            .margin({ left: 20, right: 20, bottom: 58 })
            .hitTestBehavior(HitTestMode.None)
        }
      }
      .width('100%')
      .height('100%')

      // 四角无遮挡现代性能统计与输入展示胶囊
      this.HudOverlays()

      // 顶部极简毛玻璃「菜单」胶囊（及可选「导出日志」排查胶囊）
      if (this.isGameMode && !this.drawerVisible && !this.vpadEditActive && !this.fatalActive) {
        Row({ space: 6 }) {
          Stack({ alignContent: Alignment.Top }) {
            Row() {
              Text('菜单')
                .fontSize(10)
                .fontWeight(FontWeight.Medium)
                .fontColor('#66FFFFFF')
            }
            .width(68)
            .height(20)
            .justifyContent(FlexAlign.Center)
            .alignItems(VerticalAlign.Center)
            .backgroundColor('#4414161D')
            .border({ width: '1px', color: '#33FFFFFF' })
            .borderRadius(999)
            .margin({ top: 4 })
          }
          .width(96)
          .height(44)
          .backgroundColor(Color.Transparent)
          .accessibilityText('打开游戏内菜单')
          .onClick((): void => {
            this.openDrawer();
          })

          if (this.showInGameExportLogButton) {
            Stack({ alignContent: Alignment.Top }) {
              Row() {
                Text(this.exporting ? '导出中' : '导出日志')
                  .fontSize(10)
                  .fontWeight(FontWeight.Medium)
                  .fontColor('#80FFFFFF')
              }
              .width(68)
              .height(20)
              .justifyContent(FlexAlign.Center)
              .alignItems(VerticalAlign.Center)
              .backgroundColor('#4414161D')
              .border({ width: '1px', color: '#33FFFFFF' })
              .borderRadius(999)
              .margin({ top: 4 })
            }
            .width(84)
            .height(44)
            .backgroundColor(Color.Transparent)
            .accessibilityText('导出诊断日志')
            .onClick((): void => {
              void this.handleExportLogs();
            })
          }
        }
        .margin({ top: Math.max(2, this.topSafeInsetVp - 4) })
        .zIndex(4)
      }

      // 现代非阻塞吐司通知（替代原版 Vulkan notice 像素框）
      if (this.isGameMode && this.toastText.length > 0 && !this.fatalActive) {
        Text(this.toastText)
          .fontSize(12)
          .fontWeight(FontWeight.Medium)
          .fontColor('#FFFFFF')
          .padding({ left: 14, right: 14, top: 7, bottom: 7 })
          .backgroundColor(this.toastCategory === 'error' ? '#D98E1A32' : '#CC181C26')
          .border({ width: '1px', color: '#40FFFFFF' })
          .borderRadius(999)
          .margin({ top: Math.max(34, this.topSafeInsetVp + 28) })
          .hitTestBehavior(HitTestMode.None)
          .zIndex(15)
      }

      // 游戏内虚拟触控按键实时可视化拖拽浮层
      if (this.isGameMode && this.vpadEditActive && !this.drawerVisible && !this.fatalActive) {
        VpadLayoutOverlay({
          liveInGame: true,
          scope: this.gamePath,
          topSafeInsetVp: this.topSafeInsetVp,
          onExit: (): void => {
            this.vpadEditActive = false;
          }
        })
          .width('100%')
          .height('100%')
          .zIndex(8)
      }

      // 现代鸿蒙毛玻璃侧边栏
      if (this.isGameMode && this.drawerVisible && !this.fatalActive) {
        GameSessionDrawer({
          gamePath: this.gamePath,
          gameTitle: this.gameTitle,
          viewportWidth: this.viewportWidth,
          viewportHeight: this.viewportHeight,
          exportingLogs: this.exporting,
          onClose: (): void => {
            this.closeDrawer();
          },
          onQuitGame: (): void => {
            this.handleQuitGame();
          },
          onExportLogs: (): void => {
            void this.handleExportLogs();
          },
          onStartVpadLiveEdit: (): void => {
            this.closeDrawer();
            this.vpadEditActive = true;
          }
        })
          .width('100%')
          .height('100%')
          .zIndex(10)
      }

      this.RuntimeLoadingOverlay()
      this.SwkbdModalOverlay()
      this.ControllerAppletOverlay()
      this.FatalErrorOverlay()
    }
    .width('100%')
    .height('100%')
    .backgroundColor(Color.Black)
    .onAreaChange((_oldArea: Area, newArea: Area): void => {
      const nextW: number = Number(newArea.width);
      const nextH: number = Number(newArea.height);
      if (Number.isFinite(nextW) && nextW > 0 && nextW !== this.viewportWidth) {
        this.viewportWidth = nextW;
      }
      if (Number.isFinite(nextH) && nextH > 0 && nextH !== this.viewportHeight) {
        this.viewportHeight = nextH;
      }
      void this.refreshTopSafeInset();
    })
    .bindSheet($$this.ctrlMapperSheetVisible, this.ControllerAppletMapperSheetBuilder(), {
      height: SheetSize.LARGE,
      radius: LengthMetrics.vp(28),
      dragBar: true,
      showClose: false,
      backgroundColor: $r('app.color.surface')
    })
  }
}
