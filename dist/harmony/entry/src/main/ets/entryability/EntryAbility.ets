// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// Adapted from SDL's openharmony-project. See UPSTREAM.md and LICENSE-SDL.txt.
import { abilityAccessCtrl, AbilityConstant, bundleManager, UIAbility, Want } from '@kit.AbilityKit';
import { BusinessError } from '@kit.BasicServicesKit';
import { fileIo, fileUri, picker } from '@kit.CoreFileKit';
import { inputMethod } from '@kit.IMEKit';
import { i18n } from '@kit.LocalizationKit';
import { hilog } from '@kit.PerformanceAnalysisKit';
import { window } from '@kit.ArkUI';
import pointer from '@ohos.multimodalInput.pointer';
import sdl from 'libSDL3.so';
import native from 'libmain.so';
import { collectExecutionPolicy } from '../diagnostics/ExecutionPolicy';
import { FRONTEND_EVENTS } from '../native/FrontendEvents';
import { initFrontend } from '../native/NativeBridge';
import {
  APP_ICON_STORAGE_KEY,
  DEFAULT_APP_ICON_VARIANT,
  loadAppIconVariant
} from '../services/AppIconService';
import {
  APP_STORAGE_NATIVE_READY_KEY,
  APP_STORAGE_PRIVACY_ACCEPTED_KEY,
  readPrivacyAcceptedSync
} from '../services/PreferencesStore';

const DOMAIN = 0x0000;
const TAG = 'ScarletNX';

function errorText(error: BusinessError): string {
  return `${error.code === undefined ? '' : error.code + ': '}${error.message || '未知错误'}`;
}

function cancelRequest(requestId: number, message: string): void {
  // The NAPI error buffer is 512 UTF-8 bytes. At most 120 UTF-16 code units
  // plus an ellipsis fit even for non-ASCII text, so reporting an unusually
  // long provider error cannot itself reject cancellation and strand a request.
  native.cancelPicker(requestId, message.length > 120 ? message.slice(0, 120) + '…' : message);
}

let activeEntryAbility: EntryAbility | undefined = undefined;

export function ensureNativeRuntimeInitialized(): string {
  if (activeEntryAbility === undefined) {
    return '应用入口尚未就绪';
  }
  return activeEntryAbility.completeDeferredNativeInit();
}

export default class EntryAbility extends UIAbility {
  private pickerBusy: boolean = false;
  private nativeRuntimeReady: boolean = false;
  private deferredWindowStage: window.WindowStage | undefined = undefined;

  onCreate(_want: Want, _launchParam: AbilityConstant.LaunchParam): void {
    activeEntryAbility = this;
    this.nativeRuntimeReady = false;
    AppStorage.setOrCreate<string>('scarletStartupError', '');
    AppStorage.setOrCreate<string>('scarletImportState', '');
    AppStorage.setOrCreate<string>('scarletImportDiagnostic', '本次启动尚未选择文件；已安装文件的状态见 native 会话日志');
    AppStorage.setOrCreate<string>('scarletVersion', '');
    AppStorage.setOrCreate<string>('scarletExecutionPolicyAtStart', 'deferred (awaiting privacy consent)');
    AppStorage.setOrCreate<boolean>('zheInGameExportLogButton', true);
    AppStorage.setOrCreate<boolean>(APP_STORAGE_NATIVE_READY_KEY, false);
    AppStorage.setOrCreate<string>(APP_ICON_STORAGE_KEY, DEFAULT_APP_ICON_VARIANT);
    void loadAppIconVariant(this.context);

    try {
      const appInfo = bundleManager.getBundleInfoForSelfSync(bundleManager.BundleFlag.GET_BUNDLE_INFO_DEFAULT);
      AppStorage.set<string>('scarletVersion', appInfo.versionName);
    } catch (error) {
      hilog.warn(DOMAIN, TAG, '无法读取应用版本：%{public}s', errorText(error as BusinessError));
    }

    const privacyAccepted: boolean = readPrivacyAcceptedSync(this.context);
    AppStorage.setOrCreate<boolean>(APP_STORAGE_PRIVACY_ACCEPTED_KEY, privacyAccepted);
    if (privacyAccepted) {
      this.initializeNativeSubsystems(false);
    } else {
      hilog.info(DOMAIN, TAG, '首次启动尚未同意隐私声明，已延迟原生子系统与传感器管理器初始化。');
    }
  }

  public completeDeferredNativeInit(): string {
    return this.initializeNativeSubsystems(true);
  }

  private initializeNativeSubsystems(fromConsentGate: boolean): string {
    if (this.nativeRuntimeReady) {
      return '';
    }
    const prevWindowStageHandler = this.onWindowStageCreate;
    try {
      // This is a read-only snapshot for this process. A permission query cannot
      // substitute for the native RW -> RX -> publication -> execution probe.
      AppStorage.setOrCreate<string>('scarletExecutionPolicyAtStart', collectExecutionPolicy());

      // Native code derives its installed library directory through dladdr.
      // Configure before SDL starts SDL_main on its native application thread.
      native.configure(this.context.filesDir, '');
      const initResult = initFrontend();
      if (!initResult.ok) {
        const initMsg: string = initResult.message.length > 0 ? initResult.message : '前端原生初始化失败';
        AppStorage.set<string>('scarletStartupError', initMsg);
        hilog.error(DOMAIN, TAG, 'frontendInit 失败：%{public}s', initMsg);
        return initMsg;
      }
      native.setFilePicker((requestId: number, kind: string, title: string): void => {
        this.pickFile(requestId, kind, title).catch((error: BusinessError): void => {
          // pickFile handles operation errors itself; this also covers a bridge
          // exception while reporting one of those errors.
          hilog.error(DOMAIN, TAG, '文件选择器回调失败：%{public}s', errorText(error));
        });
      });

      // Exactly five objects, matching the pinned SDL native implementation.
      // SDL installs its own UIAbility lifecycle methods and drives the native
      // XComponent. Do not override its foreground/background/destroy handlers.
      sdl.provideArkTSObjects(this, abilityAccessCtrl.createAtManager(), i18n.System,
        pointer.setPointerVisibleSync, inputMethod.getController());
      this.nativeRuntimeReady = true;
      AppStorage.setOrCreate<boolean>(APP_STORAGE_NATIVE_READY_KEY, true);
      FRONTEND_EVENTS.activateNativeBridge();

      // If onWindowStageCreate already fired while waiting on the first-launch
      // privacy consent gate, forward the captured WindowStage to SDL's newly
      // installed handler once so SDL binds window controls cleanly.
      if (fromConsentGate && this.deferredWindowStage !== undefined &&
        this.onWindowStageCreate !== prevWindowStageHandler) {
        const stage: window.WindowStage = this.deferredWindowStage;
        this.deferredWindowStage = undefined;
        this.onWindowStageCreate(stage);
      }
      hilog.info(DOMAIN, TAG, '原生启动器已配置完成（fromConsentGate=%{public}s）。', String(fromConsentGate));
      return '';
    } catch (error) {
      const message: string = errorText(error as BusinessError);
      AppStorage.set<string>('scarletStartupError', message);
      hilog.error(DOMAIN, TAG, '启动失败：%{public}s', message);
      return message;
    }
  }

  // SDL replaces this prototype method on successful initialization. It also
  // hosts the pre-consent privacy gate on first launch before SDL is initialized.
  onWindowStageCreate(windowStage: window.WindowStage): void {
    this.deferredWindowStage = windowStage;
    windowStage.loadContent('pages/Index', (error: BusinessError): void => {
      if (error.code) {
        hilog.error(DOMAIN, TAG, '无法显示启动页面：%{public}s', errorText(error));
      }
    });
  }

  private async pickFile(requestId: number, kind: string, title: string): Promise<void> {
    if (this.pickerBusy) {
      cancelRequest(requestId, '已有文件正在导入，请稍后重试。');
      return;
    }
    if (kind !== 'game' && kind !== 'keys') {
      cancelRequest(requestId, '不支持的文件选择类型。');
      return;
    }

    this.pickerBusy = true;
    let file: fileIo.File | undefined = undefined;
    let phase: string = '选择文件';
    AppStorage.set<string>('scarletImportDiagnostic', `请求 ${requestId}，类型 ${kind}：等待文件选择器`);
    try {
      const options = new picker.DocumentSelectOptions();
      options.maxSelectNumber = 1;
      options.selectMode = picker.DocumentSelectMode.FILE;
      options.fileSuffixFilters = kind === 'game'
        ? ['Switch 文件|.nsp,.xci,.nsz,.xcz,.nro,.dnsp,.dxci']
        : ['密钥文件|.keys,.txt'];
      const documentPicker = new picker.DocumentViewPicker(this.context);
      const uris: string[] = await documentPicker.select(options);
      hilog.info(DOMAIN, TAG, '文件选择请求 %{public}d：返回 %{public}d 个文件。', requestId, uris.length);
      if (uris.length === 0) {
        AppStorage.set<string>('scarletImportDiagnostic', `请求 ${requestId}，类型 ${kind}：用户取消选择`);
        cancelRequest(requestId, '');
        return;
      }

      phase = '打开文件';
      // A document URI is not a POSIX pathname. Open it through CoreFileKit and
      // pass only the descriptor and display name to the native bounded copier.
      const name: string = new fileUri.FileUri(uris[0]).name;
      file = await fileIo.open(uris[0], fileIo.OpenMode.READ_ONLY);
      let size: number = -1;
      try {
        const stat = await fileIo.stat(file.fd);
        if (Number.isSafeInteger(stat.size) && stat.size >= 0) {
          size = stat.size;
        }
      } catch (error) {
        // A provider may not report its size through this API. Native fstat
        // still requires a regular file and checks its size and available space.
        size = -1;
      }

      phase = '导入文件';
      AppStorage.set<string>('scarletImportDiagnostic', `请求 ${requestId}，类型 ${kind}：文件已打开，大小 ${size}，正在复制`);
      AppStorage.set<string>('scarletImportState', `正在导入 ${name}，请保持应用打开…`);
      await native.importFd(requestId, file.fd, name, size, kind);
      // The native bridge also completes the waiting SDL picker callback with
      // this private path; no second launch or game-content parsing happens here.
      hilog.info(DOMAIN, TAG, '%{public}s：导入完成。', title);
      AppStorage.set<string>('scarletImportDiagnostic', `请求 ${requestId}，类型 ${kind}：复制完成，已交给启动器处理`);
    } catch (error) {
      const message: string = `${phase}失败：${errorText(error as BusinessError)}`;
      AppStorage.set<string>('scarletImportDiagnostic', `请求 ${requestId}，类型 ${kind}：${message}`);
      hilog.error(DOMAIN, TAG, '文件选择请求 %{public}d：%{public}s', requestId, message);
      cancelRequest(requestId, message);
    } finally {
      // Native importFd owns a dup(), never this ArkTS File object's descriptor.
      if (file !== undefined) {
        try {
          await fileIo.close(file);
        } catch (error) {
          hilog.warn(DOMAIN, TAG, '关闭导入文件失败：%{public}s', errorText(error as BusinessError));
        }
      }
      this.pickerBusy = false;
      AppStorage.set<string>('scarletImportState', '');
    }
  }
}
