// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
import { common, Want } from '@kit.AbilityKit';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { StatusBanner } from '../components/StatusBanner';
import { LibraryPage } from '../features/library/LibraryPage';
import { GameSurface } from '../features/session/GameSurface';
import { PerGameSettingsPage } from '../features/settings/PerGameSettingsPage';
import { SettingsDetailPage, SettingsHome } from '../features/settings/SettingsHome';
import { ensureNativeRuntimeInitialized } from '../entryability/EntryAbility';
import { WelcomePage } from '../features/welcome/WelcomePage';
import { FRONTEND_EVENTS } from '../native/FrontendEvents';
import {
  checkRenderAdmission,
  exportDiagnosticLogs,
  ExportLogsResult,
  GameEntry,
  prepareGameLaunch,
  PrepareLaunchOptions,
  PrepareLaunchResult,
  prepareLegacyLauncher,
  PrepareLegacyUiResult,
  RenderAdmissionResult,
  sendNativeBackKey
} from '../native/NativeBridge';
import {
  DialogButtonSpec,
  showActionDialog,
  showConfirmDialog,
  showInfoDialog,
  showToastMessage
} from '../services/DialogService';
import {
  APP_STORAGE_PRIVACY_ACCEPTED_KEY,
  consumePendingHandover,
  FrontendPreferences,
  loadFrontendPreferences,
  PendingHandoverTarget,
  saveExitHintShown,
  saveFirstRunDone,
  saveHeavy3dInterpNoticeDismissed,
  savePendingHandover,
  savePrivacyAccepted,
  saveRenderNoticeDismissed
} from '../services/PreferencesStore';
import { enterImmersiveLandscape } from '../services/WindowService';
import { fallbackGlassBlurStyle, LIQUID_GLASS_FLOATING_TABS, LIQUID_GLASS_HIDDEN_TABS } from '../theme/LiquidGlass';
import { CURVE_STANDARD, MOTION_SWITCH } from '../theme/Motion';

type AppMode = 'welcome' | 'home' | 'game' | 'legacy' | 'startupError';

@Entry
@Component
struct Index {
  @StorageLink('scarletStartupError') private startupError: string = '';
  @StorageLink('scarletImportDiagnostic') private importDiagnostic: string = '';
  @StorageLink('scarletVersion') private versionName: string = '';
  @StorageLink('scarletExecutionPolicyAtStart') private executionPolicyAtStart: string = '';

  @State private appMode: AppMode = 'home';
  @State private prefsLoaded: boolean = false;
  @State private privacyAccepted: boolean = false;
  @State private exitHintShown: boolean = false;
  @State private heavy3dInterpNoticeDismissed: boolean = false;
  @State private activeTabIndex: number = 0;
  @State private settingsSubpageActive: boolean = false;
  @State private settingsBackRequestSerial: number = 0;
  @State private settingsExternalRouteSerial: number = 0;
  @State private settingsExternalRouteTarget: SettingsDetailPage = 'main';
  @State private libraryRefreshSerial: number = 0;
  @State private perGameSettingsTarget: GameEntry | undefined = undefined;
  @State private perGameBackRequestSerial: number = 0;
  @State private activeGamePath: string = '';
  @State private activeGameTitle: string = '';
  @State private gameMenuToggleSerial: number = 0;

  @State private launchBusy: boolean = false;
  @State private launchMessage: string = '';
  @State private startupExportBusy: boolean = false;
  @State private startupExportMessage: string = '';
  @State private startupExportError: boolean = false;

  private readonly tabsController: TabsController = new TabsController();
  private alive: boolean = false;
  private renderNoticeDismissed: boolean = false;
  private renderAdmissionChecked: boolean = false;
  private restartingToLibrary: boolean = false;
  private restartFallbackTimer: number | undefined = undefined;
  private unsubscribeEvents: (() => void) | undefined = undefined;

  aboutToAppear(): void {
    this.alive = true;
    this.unsubscribeEvents = FRONTEND_EVENTS.subscribe({
      onGameExited: (exitCode: number, nextProgram: string, nextProgramIndex: number): void => {
        void this.handleGameExited(exitCode, nextProgram, nextProgramIndex);
      }
    });
    if (this.startupError.length > 0) {
      this.appMode = 'startupError';
      this.prefsLoaded = true;
      return;
    }
    void this.initPreferences();
  }

  aboutToDisappear(): void {
    this.alive = false;
    if (this.restartFallbackTimer !== undefined) {
      clearTimeout(this.restartFallbackTimer);
      this.restartFallbackTimer = undefined;
    }
    if (this.unsubscribeEvents !== undefined) {
      this.unsubscribeEvents();
      this.unsubscribeEvents = undefined;
    }
  }

  private promptTerminateAfterGameExit(context: common.UIAbilityContext): void {
    // Never fall back to this.appMode = 'home': snx_main and SDL window handoff are
    // single-session per process. In split-screen / freeform multi-window where
    // restartApp is rejected or ignored by the window manager, guide the user and
    // terminateSelf() cleanly.
    try {
      this.getUIContext().showAlertDialog({
        title: '游戏已安全退出',
        message: '当前分屏或自由多窗模式不支持自动重启返回游戏库。点击下方按钮将安全关闭本次会话，请从桌面重新打开 ZheNS 继续游玩。',
        autoCancel: false,
        alignment: DialogAlignment.Center,
        cancel: (): void => {
          void context.terminateSelf();
        },
        confirm: {
          value: '关闭应用',
          fontColor: $r('app.color.accent_text'),
          action: (): void => {
            void context.terminateSelf();
          }
        }
      });
    } catch (_dialogErr) {
      void context.terminateSelf();
    }
  }

  private async handleGameExited(exitCode: number, nextProgram: string, nextProgramIndex: number): Promise<void> {
    if (!this.alive || this.restartingToLibrary) {
      return;
    }
    this.restartingToLibrary = true;
    hilog.info(
      0x0000,
      'ScarletNX',
      'game exited exitCode=%{public}d nextProgram=%{public}s nextIdx=%{public}d, restarting',
      exitCode,
      nextProgram,
      nextProgramIndex
    );
    const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
    if (nextProgram.length > 0) {
      const handoverTarget: PendingHandoverTarget = {
        path: nextProgram,
        programIndex: nextProgramIndex,
        title: this.activeGameTitle,
        timestampMs: Date.now()
      };
      await savePendingHandover(context, handoverTarget);
    }
    try {
      const want: Want = {
        bundleName: context.abilityInfo.bundleName,
        abilityName: 'EntryAbility'
      };
      this.restartFallbackTimer = setTimeout((): void => {
        this.restartFallbackTimer = undefined;
        if (this.alive && this.restartingToLibrary) {
          this.restartingToLibrary = false;
          hilog.warn(0x0000, 'ScarletNX', 'restartApp timed out (multi-window/split-screen), prompting clean exit');
          this.promptTerminateAfterGameExit(context);
        }
      }, 1800);
      context.getApplicationContext().restartApp(want);
    } catch (error) {
      if (this.restartFallbackTimer !== undefined) {
        clearTimeout(this.restartFallbackTimer);
        this.restartFallbackTimer = undefined;
      }
      this.restartingToLibrary = false;
      hilog.warn(0x0000, 'ScarletNX', 'restartApp to library failed: %{public}s', String(error));
      this.promptTerminateAfterGameExit(context);
    }
  }

  onPageShow(): void {
    if (this.appMode === 'home') {
      this.libraryRefreshSerial++;
    }
  }

  private async initPreferences(): Promise<void> {
    let pendingHandover: PendingHandoverTarget | undefined = undefined;
    try {
      const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
      const prefs: FrontendPreferences = await loadFrontendPreferences(context);
      if (!this.alive) {
        return;
      }
      this.privacyAccepted = prefs.privacyAccepted;
      this.exitHintShown = prefs.exitHintShown;
      this.heavy3dInterpNoticeDismissed = prefs.heavy3dInterpNoticeDismissed;
      this.renderNoticeDismissed = prefs.renderNoticeDismissed;
      if (prefs.privacyAccepted) {
        const initErr: string = ensureNativeRuntimeInitialized();
        if (initErr.length > 0) {
          this.startupError = initErr;
          this.appMode = 'startupError';
          return;
        }
      }
      const enterHome: boolean = prefs.privacyAccepted && prefs.firstRunDone;
      this.appMode = enterHome ? 'home' : 'welcome';
      if (enterHome) {
        pendingHandover = await consumePendingHandover(context);
      }
    } finally {
      if (this.alive) {
        this.prefsLoaded = true;
      }
    }
    if (this.alive && pendingHandover !== undefined && pendingHandover.path.length > 0) {
      const handoverOpts: PrepareLaunchOptions = {
        programIndex: pendingHandover.programIndex,
        handover: true
      };
      const targetTitle: string = pendingHandover.title.length > 0 ? pendingHandover.title : '正在切换子程序';
      void this.executeGameLaunch(pendingHandover.path, targetTitle, handoverOpts);
    } else if (this.alive && this.appMode === 'home') {
      this.scheduleRenderAdmissionCheck();
    }
  }

  /** First-run / cold-start compatibility notice: tells unsupported devices why before keys or games are imported. */
  private scheduleRenderAdmissionCheck(): void {
    if (this.renderAdmissionChecked || this.renderNoticeDismissed) {
      return;
    }
    this.renderAdmissionChecked = true;
    setTimeout((): void => {
      if (!this.alive || this.appMode !== 'home') {
        return;
      }
      const result: RenderAdmissionResult = checkRenderAdmission();
      if (!result.checked || result.renderReady) {
        return;
      }
      const reason: string = result.message.length > 0
        ? result.message
        : '当前设备图形驱动未满足 Vulkan 1.3（或 1.2 全套 1.3 扩展）要求。';
      const buttons: DialogButtonSpec[] = [
        {
          value: '查看设备诊断',
          accent: true,
          action: (): void => {
            this.routeToSettings('diagnostics');
          }
        },
        {
          value: '知道了',
          action: (): void => {}
        },
        {
          value: '不再提醒',
          action: (): void => {
            this.renderNoticeDismissed = true;
            const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
            void saveRenderNoticeDismissed(context, true);
          }
        }
      ];
      showActionDialog(
        this.getUIContext(),
        '当前设备暂不支持运行游戏',
        `${reason}\n\n纯软件解释器只替代 CPU 执行，图形渲染仍需以上 Vulkan 能力，建议暂勿导入大型游戏文件。系统或驱动升级后可在「设置 → 设备全面诊断」重新检测。`,
        buttons
      );
    }, 400);
  }

  private async handleAcceptPrivacyConsent(): Promise<void> {
    const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
    // Persist privacyAccepted=true to disk and sync AppStorage BEFORE calling
    // ensureNativeRuntimeInitialized(), preventing SDL secondary loadContent race.
    await savePrivacyAccepted(context, true);
    AppStorage.setOrCreate<boolean>(APP_STORAGE_PRIVACY_ACCEPTED_KEY, true);
    if (!this.alive) {
      return;
    }
    this.privacyAccepted = true;
    const initErr: string = ensureNativeRuntimeInitialized();
    if (initErr.length > 0) {
      this.startupError = initErr;
      this.appMode = 'startupError';
      return;
    }
  }

  private handleDeclinePrivacyConsent(): void {
    const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
    void context.terminateSelf();
  }

  private async finishWelcome(openPrivacy: boolean): Promise<void> {
    const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
    await savePrivacyAccepted(context, true);
    await saveFirstRunDone(context, true);
    AppStorage.setOrCreate<boolean>(APP_STORAGE_PRIVACY_ACCEPTED_KEY, true);
    if (!this.alive) {
      return;
    }
    this.privacyAccepted = true;
    const initErr: string = ensureNativeRuntimeInitialized();
    if (initErr.length > 0) {
      this.startupError = initErr;
      this.appMode = 'startupError';
      return;
    }
    this.appMode = 'home';
    if (openPrivacy) {
      this.activeTabIndex = 1;
      this.settingsExternalRouteTarget = 'privacy';
      this.settingsExternalRouteSerial++;
      setTimeout((): void => {
        if (this.alive) {
          this.tabsController.changeIndex(1);
        }
      }, 0);
    } else {
      this.activeTabIndex = 0;
      this.libraryRefreshSerial++;
    }
    this.scheduleRenderAdmissionCheck();
  }

  private checkHeavy3dAndLaunch(path: string, title: string, options?: PrepareLaunchOptions): void {
    if (options !== undefined && options.heavy3dHint === true && !this.heavy3dInterpNoticeDismissed) {
      const buttons: DialogButtonSpec[] = [
        {
          value: '继续运行（不再提示）',
          accent: true,
          action: (): void => {
            this.heavy3dInterpNoticeDismissed = true;
            const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
            void saveHeavy3dInterpNoticeDismissed(context, true);
            void this.executeGameLaunch(path, title, options);
          }
        },
        {
          value: '本次继续运行',
          action: (): void => {
            void this.executeGameLaunch(path, title, options);
          }
        },
        {
          value: '取消',
          action: (): void => {}
        }
      ];
      showActionDialog(
        this.getUIContext(),
        '纯软件解释器性能提示',
        `《${title}》属于体积较大的 3D 游戏。当前将在纯软件解释器模式下免编译运行（零可执行代码页），重型 3D 场景可能出现帧率偏低或着色器加载较慢，该模式更适合 2D 及轻度游戏。是否继续运行？`,
        buttons
      );
      return;
    }
    void this.executeGameLaunch(path, title, options);
  }

  private handleLaunchGame(path: string, title: string, options?: PrepareLaunchOptions): void {
    if (this.launchBusy) {
      return;
    }
    if (!this.exitHintShown) {
      showConfirmDialog(
        this.getUIContext(),
        '提示',
        '退出游戏后将返回游戏库',
        '知道了，启动游戏',
        (): void => {
          this.exitHintShown = true;
          const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
          void saveExitHintShown(context, true);
          this.checkHeavy3dAndLaunch(path, title, options);
        }
      );
      return;
    }

    this.checkHeavy3dAndLaunch(path, title, options);
  }

  private routeToSettings(target: SettingsDetailPage): void {
    this.perGameSettingsTarget = undefined;
    this.activeTabIndex = 1;
    this.settingsExternalRouteTarget = target;
    this.settingsExternalRouteSerial++;
    setTimeout((): void => {
      if (this.alive) {
        this.tabsController.changeIndex(1);
      }
    }, 0);
  }

  private async executeGameLaunch(path: string, title: string, options?: PrepareLaunchOptions): Promise<void> {
    if (this.launchBusy) {
      return;
    }
    this.launchBusy = true;
    this.launchMessage = `正在准备启动《${title}》…`;
    try {
      const result: PrepareLaunchResult = await prepareGameLaunch(path, options);
      if (!this.alive) {
        return;
      }
      if (!result.ok) {
        this.launchBusy = false;
        this.launchMessage = '';
        const detail: string = result.message.length > 0 ? result.message : '无法启动该游戏，请查看日志。';
        if (result.reason === 'keysMissing') {
          showConfirmDialog(
            this.getUIContext(),
            '缺少主机密钥',
            detail,
            '前往导入密钥',
            (): void => {
              this.routeToSettings('keys');
            },
            false,
            '稍后'
          );
        } else if (result.reason === 'vulkanUnsupported') {
          showConfirmDialog(
            this.getUIContext(),
            '当前设备暂不支持运行游戏',
            detail,
            '查看设备诊断',
            (): void => {
              this.routeToSettings('diagnostics');
            },
            false,
            '知道了'
          );
        } else {
          showInfoDialog(this.getUIContext(), '启动失败', detail);
        }
        return;
      }

      if (result.cpuMode === 'interpreterFallback') {
        showToastMessage(this.getUIContext(), '当前设备或坚盾模式限制代码执行，已自动切至纯软件兼容模式');
      } else if (result.cpuMode === 'interpreter') {
        showToastMessage(this.getUIContext(), '已以纯软件解释器模式启动（适合 2D / 轻度游戏）');
      }

      this.launchMessage = '正在切换横屏沉浸视图…';
      const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
      await enterImmersiveLandscape(context);
      if (!this.alive) {
        return;
      }
      this.launchBusy = false;
      this.launchMessage = '';
      this.activeGamePath = result.launchedPath.length > 0 ? result.launchedPath : path;
      this.activeGameTitle = title;
      this.appMode = 'game';
    } catch (error) {
      if (!this.alive) {
        return;
      }
      this.launchBusy = false;
      this.launchMessage = '';
      showInfoDialog(this.getUIContext(), '启动失败', `窗口切换失败：${String(error)}`);
    }
  }

  private async executeEnterLegacyUi(): Promise<void> {
    if (this.launchBusy) {
      return;
    }
    this.launchBusy = true;
    this.launchMessage = '正在切换到传统调试启动器…';
    try {
      const result: PrepareLegacyUiResult = prepareLegacyLauncher();
      if (!result.ok) {
        this.launchBusy = false;
        this.launchMessage = '';
        showInfoDialog(
          this.getUIContext(),
          '无法切换',
          result.message.length > 0 ? result.message : '当前会话无法切换到传统调试启动器。'
        );
        return;
      }
      const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
      await enterImmersiveLandscape(context);
      if (!this.alive) {
        return;
      }
      this.launchBusy = false;
      this.launchMessage = '';
      this.appMode = 'legacy';
    } catch (error) {
      if (!this.alive) {
        return;
      }
      this.launchBusy = false;
      this.launchMessage = '';
      showInfoDialog(this.getUIContext(), '切换失败', `无法进入横屏模式：${String(error)}`);
    }
  }

  private async handleStartupErrorExport(): Promise<void> {
    if (this.startupExportBusy) {
      return;
    }
    this.startupExportBusy = true;
    this.startupExportMessage = '正在导出日志…';
    this.startupExportError = false;
    try {
      const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
      const result: ExportLogsResult = await exportDiagnosticLogs(
        context,
        this.versionName,
        this.executionPolicyAtStart,
        this.startupError,
        this.importDiagnostic
      );
      if (!this.alive) {
        return;
      }
      if (result.cancelled) {
        this.startupExportMessage = '';
        this.startupExportError = false;
      } else {
        this.startupExportMessage = result.message;
        this.startupExportError = !result.ok;
      }
    } finally {
      if (this.alive) {
        this.startupExportBusy = false;
      }
    }
  }

  onBackPress(): boolean {
    if (this.appMode === 'game') {
      this.gameMenuToggleSerial++;
      return true;
    }
    if (this.appMode === 'legacy') {
      sendNativeBackKey();
      return true;
    }
    if (this.perGameSettingsTarget !== undefined) {
      this.perGameBackRequestSerial++;
      return true;
    }
    if (this.appMode === 'home' && this.activeTabIndex === 1 && this.settingsSubpageActive) {
      this.settingsBackRequestSerial++;
      return true;
    }
    return false;
  }

  @Builder
  private HomeTabBarItem(index: number, icon: Resource, label: string) {
    Column({ space: 2 }) {
      Image(icon)
        .width(22)
        .height(22)
        .fillColor(this.activeTabIndex === index ? $r('app.color.accent_text') : $r('app.color.text_tertiary'))
      Column()
        .width(18)
        .height(3)
        .borderRadius(2)
        .backgroundColor($r('app.color.accent'))
        .opacity(this.activeTabIndex === index ? 1 : 0)
        .animation({ duration: 180, curve: CURVE_STANDARD })
      Text(label)
        .fontSize(11)
        .fontWeight(this.activeTabIndex === index ? FontWeight.Bold : FontWeight.Medium)
        .fontColor(this.activeTabIndex === index ? $r('app.color.accent_text') : $r('app.color.text_tertiary'))
        .maxLines(1)
    }
    .width('100%')
    .height('100%')
    .justifyContent(FlexAlign.Center)
    .alignItems(HorizontalAlign.Center)
    .borderRadius(24)
    .accessibilityText(label)
  }

  @Builder
  private StartupErrorView() {
    Column({ space: 16 }) {
      Text('ZheNS 启动失败')
        .fontSize(24)
        .fontWeight(FontWeight.Bold)
        .fontColor($r('app.color.text_primary'))
        .width('100%')

      StatusBanner({
        tone: 'error',
        title: '初始化错误',
        message: this.startupError
      })

      Text('请保留上述错误信息，并可先导出日志协助排查。')
        .fontSize(14)
        .fontColor($r('app.color.text_secondary'))
        .width('100%')

      Button(this.startupExportBusy ? '正在导出…' : '导出日志')
        .width('100%')
        .height(44)
        .fontSize(15)
        .fontWeight(FontWeight.Medium)
        .fontColor($r('app.color.on_accent'))
        .backgroundColor($r('app.color.accent'))
        .borderRadius(999)
        .enabled(!this.startupExportBusy)
        .onClick((): void => {
          void this.handleStartupErrorExport();
        })

      if (this.startupExportMessage.length > 0) {
        StatusBanner({
          tone: this.startupExportError ? 'error' : 'info',
          message: this.startupExportMessage
        })
      }
    }
    .width('100%')
    .height('100%')
    .padding(24)
    .justifyContent(FlexAlign.Center)
    .alignItems(HorizontalAlign.Start)
    .backgroundColor($r('app.color.page_background'))
  }

  build() {
    Stack({ alignContent: Alignment.Center }) {
      if (this.appMode === 'startupError') {
        this.StartupErrorView()
      } else if (this.appMode === 'game' || this.appMode === 'legacy') {
        GameSurface({
          isGameMode: this.appMode === 'game',
          gamePath: this.activeGamePath,
          gameTitle: this.activeGameTitle,
          menuToggleSerial: this.gameMenuToggleSerial
        })
          .width('100%')
          .height('100%')
      } else if (!this.prefsLoaded) {
        Column()
          .width('100%')
          .height('100%')
          .backgroundColor($r('app.color.page_background'))
      } else if (this.appMode === 'welcome') {
        WelcomePage({
          privacyAccepted: this.privacyAccepted,
          onAcceptPrivacy: (): void => {
            void this.handleAcceptPrivacyConsent();
          },
          onDeclinePrivacy: (): void => {
            this.handleDeclinePrivacyConsent();
          },
          onStart: (): void => {
            void this.finishWelcome(false);
          },
          onOpenPrivacy: (): void => {
            void this.finishWelcome(true);
          }
        })
          .width('100%')
          .height('100%')
      } else {
        Tabs({ barPosition: BarPosition.End, index: this.activeTabIndex, controller: this.tabsController }) {
          TabContent() {
            LibraryPage({
              busy: this.launchBusy,
              refreshSerial: this.libraryRefreshSerial,
              onLaunchGame: (path: string, title: string, options?: PrepareLaunchOptions): void => {
                this.handleLaunchGame(path, title, options);
              },
              onOpenGameSettings: (game: GameEntry): void => {
                this.perGameSettingsTarget = game;
              }
            })
              .width('100%')
              .height('100%')
          }
          .tabBar(this.HomeTabBarItem(0, $r('app.media.nav_gamepad'), '游戏'))

          TabContent() {
            SettingsHome({
              busy: this.launchBusy,
              backRequestSerial: this.settingsBackRequestSerial,
              externalRouteSerial: this.settingsExternalRouteSerial,
              externalRouteTarget: this.settingsExternalRouteTarget,
              onSubpageActiveChanged: (active: boolean): void => {
                if (this.settingsSubpageActive !== active) {
                  setTimeout((): void => {
                    if (this.alive) {
                      this.settingsSubpageActive = active;
                    }
                  }, 0);
                }
              },
              onRequestLegacyUi: (): void => {
                void this.executeEnterLegacyUi();
              },
              onLibraryInvalidated: (): void => {
                this.libraryRefreshSerial++;
              }
            })
              .width('100%')
              .height('100%')
          }
          .tabBar(this.HomeTabBarItem(1, $r('app.media.nav_settings'), '设置'))
        }
        .vertical(false)
        .barMode(BarMode.Fixed)
        .barOverlap(true)
        .barHeight(this.settingsSubpageActive ? 0 : 56)
        .animationDuration(240)
        .attributeModifier(this.settingsSubpageActive ? LIQUID_GLASS_HIDDEN_TABS : LIQUID_GLASS_FLOATING_TABS)
        .animation({ duration: MOTION_SWITCH, curve: CURVE_STANDARD })
        .scrollable(!this.launchBusy && !this.settingsSubpageActive)
        .onContentWillChange((_currentIndex: number, _comingIndex: number): boolean => {
          return !this.launchBusy;
        })
        .onChange((index: number): void => {
          if (this.activeTabIndex !== index) {
            this.activeTabIndex = index;
          }
          if (index === 0) {
            this.libraryRefreshSerial++;
          }
        })
        .width('100%')
        .height('100%')
      }

      // 单游戏设置全屏覆层模态
      if (this.perGameSettingsTarget !== undefined) {
        PerGameSettingsPage({
          game: this.perGameSettingsTarget,
          backRequestSerial: this.perGameBackRequestSerial,
          onClose: (): void => {
            this.perGameSettingsTarget = undefined;
            this.libraryRefreshSerial++;
          }
        })
          .width('100%')
          .height('100%')
      }

      // 启动游戏 / 切换调试器时的全屏加载遮罩
      if (this.launchBusy) {
        Column() {
          Row({ space: 12 }) {
            LoadingProgress()
              .width(24)
              .height(24)
              .color($r('app.color.accent'))
            Text(this.launchMessage.length > 0 ? this.launchMessage : '正在准备…')
              .fontSize(14)
              .fontWeight(FontWeight.Medium)
              .fontColor($r('app.color.text_primary'))
              .maxLines(2)
          }
          .padding({ left: 20, right: 20, top: 14, bottom: 14 })
          .backgroundColor($r('app.color.glass_dock_tint'))
          .backgroundBlurStyle(fallbackGlassBlurStyle())
          .border({ width: 1, color: $r('app.color.glass_border_tint') })
          .borderRadius(20)
          .shadow({ radius: 22, color: $r('app.color.elevation_2_shadow'), offsetY: 8 })
        }
        .width('100%')
        .height('100%')
        .justifyContent(FlexAlign.Center)
        .alignItems(HorizontalAlign.Center)
        .backgroundColor($r('app.color.overlay_scrim'))
      }
    }
    .width('100%')
    .height('100%')
    .backgroundColor($r('app.color.page_background'))
  }
}
