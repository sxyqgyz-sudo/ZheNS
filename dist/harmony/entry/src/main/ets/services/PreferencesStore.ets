// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
import { common } from '@kit.AbilityKit';
import { preferences } from '@kit.ArkData';

const PREFS_NAME: string = 'zheswitch_frontend_prefs';
const KEY_PRIVACY_ACCEPTED: string = 'privacyAccepted';
const KEY_FIRST_RUN_DONE: string = 'firstRunDone';
const KEY_EXIT_HINT_SHOWN: string = 'exitHintShown';
const KEY_HEAVY_3D_INTERP_DISMISSED: string = 'heavy3dInterpNoticeDismissed';
const KEY_RENDER_NOTICE_DISMISSED: string = 'renderAdmissionNoticeDismissed';
const KEY_IN_GAME_EXPORT_LOG_BUTTON: string = 'inGameExportLogButton';
const KEY_LIBRARY_VIEW_MODE: string = 'libraryViewMode';
const KEY_LIBRARY_SORT_MODE: string = 'librarySortMode';
const KEY_SHOW_DUMPS: string = 'showDumps';
const KEY_PENDING_HANDOVER_JSON: string = 'pendingHandoverJson';

export type LibraryViewMode = 'shelf' | 'gallery';
export type LibrarySortMode = 'recent' | 'title' | 'size';

export const APP_STORAGE_PRIVACY_ACCEPTED_KEY: string = 'zhePrivacyAccepted';
export const APP_STORAGE_NATIVE_READY_KEY: string = 'zheNativeReady';
export const APP_STORAGE_IN_GAME_EXPORT_LOG_KEY: string = 'zheInGameExportLogButton';
export const APP_STORAGE_LIBRARY_VIEW_MODE_KEY: string = 'zheLibraryViewMode';
export const APP_STORAGE_LIBRARY_SORT_MODE_KEY: string = 'zheLibrarySortMode';
export const APP_STORAGE_SHOW_DUMPS_KEY: string = 'zheShowDumps';

export interface FrontendPreferences {
  privacyAccepted: boolean;
  firstRunDone: boolean;
  exitHintShown: boolean;
  heavy3dInterpNoticeDismissed: boolean;
  renderNoticeDismissed: boolean;
  inGameExportLogButton: boolean;
  libraryViewMode: LibraryViewMode;
  librarySortMode: LibrarySortMode;
  showDumps: boolean;
}

export interface PendingHandoverTarget {
  path: string;
  programIndex: number;
  title: string;
  timestampMs: number;
}

interface RawPendingHandoverJson {
  path?: string;
  programIndex?: number;
  title?: string;
  timestampMs?: number;
}

function normalizeViewMode(raw: preferences.ValueType): LibraryViewMode {
  return raw === 'gallery' ? 'gallery' : 'shelf';
}

function normalizeSortMode(raw: preferences.ValueType): LibrarySortMode {
  if (raw === 'title') {
    return 'title';
  }
  if (raw === 'size') {
    return 'size';
  }
  return 'recent';
}

async function openStore(context: common.UIAbilityContext): Promise<preferences.Preferences> {
  return preferences.getPreferences(context, PREFS_NAME);
}

export function readPrivacyAcceptedSync(context: common.UIAbilityContext): boolean {
  try {
    const options: preferences.Options = { name: PREFS_NAME };
    const store: preferences.Preferences = preferences.getPreferencesSync(context, options);
    const rawPrivacy: boolean = (store.getSync(KEY_PRIVACY_ACCEPTED, false) as boolean) === true;
    const rawFirstRun: boolean = (store.getSync(KEY_FIRST_RUN_DONE, false) as boolean) === true;
    const accepted: boolean = rawPrivacy || rawFirstRun;
    if (rawFirstRun && !rawPrivacy) {
      store.putSync(KEY_PRIVACY_ACCEPTED, true);
      void store.flush();
    }
    return accepted;
  } catch (_error) {
    return false;
  }
}

export async function loadFrontendPreferences(context: common.UIAbilityContext): Promise<FrontendPreferences> {
  try {
    const store: preferences.Preferences = await openStore(context);
    const firstRunDone: boolean = ((await store.get(KEY_FIRST_RUN_DONE, false)) as boolean) === true;
    const rawPrivacy: boolean = ((await store.get(KEY_PRIVACY_ACCEPTED, false)) as boolean) === true;
    const privacyAccepted: boolean = rawPrivacy || firstRunDone;
    if (firstRunDone && !rawPrivacy) {
      await store.put(KEY_PRIVACY_ACCEPTED, true);
      await store.flush();
    }
    const exitHintShown: boolean = (await store.get(KEY_EXIT_HINT_SHOWN, false)) as boolean;
    const heavy3dDismissed: boolean = (await store.get(KEY_HEAVY_3D_INTERP_DISMISSED, false)) as boolean;
    const renderNoticeDismissed: boolean = (await store.get(KEY_RENDER_NOTICE_DISMISSED, false)) as boolean;
    const inGameExportLogButton: boolean = (await store.get(KEY_IN_GAME_EXPORT_LOG_BUTTON, false)) as boolean;
    const rawViewMode: preferences.ValueType = await store.get(KEY_LIBRARY_VIEW_MODE, 'shelf');
    const rawSortMode: preferences.ValueType = await store.get(KEY_LIBRARY_SORT_MODE, 'recent');
    const rawShowDumps: boolean = (await store.get(KEY_SHOW_DUMPS, true)) as boolean;

    const normalizedExportBtn: boolean = inGameExportLogButton === true;
    const libraryViewMode: LibraryViewMode = normalizeViewMode(rawViewMode);
    const librarySortMode: LibrarySortMode = normalizeSortMode(rawSortMode);
    const showDumps: boolean = rawShowDumps !== false;

    AppStorage.setOrCreate<boolean>(APP_STORAGE_PRIVACY_ACCEPTED_KEY, privacyAccepted);
    AppStorage.setOrCreate<boolean>(APP_STORAGE_IN_GAME_EXPORT_LOG_KEY, normalizedExportBtn);
    AppStorage.setOrCreate<LibraryViewMode>(APP_STORAGE_LIBRARY_VIEW_MODE_KEY, libraryViewMode);
    AppStorage.setOrCreate<LibrarySortMode>(APP_STORAGE_LIBRARY_SORT_MODE_KEY, librarySortMode);
    AppStorage.setOrCreate<boolean>(APP_STORAGE_SHOW_DUMPS_KEY, showDumps);
    return {
      privacyAccepted: privacyAccepted,
      firstRunDone: firstRunDone,
      exitHintShown: exitHintShown === true,
      heavy3dInterpNoticeDismissed: heavy3dDismissed === true,
      renderNoticeDismissed: renderNoticeDismissed === true,
      inGameExportLogButton: normalizedExportBtn,
      libraryViewMode: libraryViewMode,
      librarySortMode: librarySortMode,
      showDumps: showDumps
    };
  } catch (_error) {
    AppStorage.setOrCreate<boolean>(APP_STORAGE_PRIVACY_ACCEPTED_KEY, false);
    AppStorage.setOrCreate<boolean>(APP_STORAGE_IN_GAME_EXPORT_LOG_KEY, false);
    AppStorage.setOrCreate<LibraryViewMode>(APP_STORAGE_LIBRARY_VIEW_MODE_KEY, 'shelf');
    AppStorage.setOrCreate<LibrarySortMode>(APP_STORAGE_LIBRARY_SORT_MODE_KEY, 'recent');
    AppStorage.setOrCreate<boolean>(APP_STORAGE_SHOW_DUMPS_KEY, true);
    return {
      privacyAccepted: false,
      firstRunDone: false,
      exitHintShown: false,
      heavy3dInterpNoticeDismissed: false,
      renderNoticeDismissed: false,
      inGameExportLogButton: false,
      libraryViewMode: 'shelf',
      librarySortMode: 'recent',
      showDumps: true
    };
  }
}

export async function savePrivacyAccepted(context: common.UIAbilityContext, accepted: boolean): Promise<void> {
  AppStorage.setOrCreate<boolean>(APP_STORAGE_PRIVACY_ACCEPTED_KEY, accepted);
  try {
    const store: preferences.Preferences = await openStore(context);
    await store.put(KEY_PRIVACY_ACCEPTED, accepted);
    await store.flush();
  } catch (_error) {
    // 忽略持久化异常，当前进程内已同步 AppStorage
  }
}

export async function saveFirstRunDone(context: common.UIAbilityContext, done: boolean): Promise<void> {
  if (done) {
    AppStorage.setOrCreate<boolean>(APP_STORAGE_PRIVACY_ACCEPTED_KEY, true);
  }
  try {
    const store: preferences.Preferences = await openStore(context);
    await store.put(KEY_FIRST_RUN_DONE, done);
    if (done) {
      await store.put(KEY_PRIVACY_ACCEPTED, true);
    }
    await store.flush();
  } catch (_error) {
    // 偏好写入失败不阻断用户继续进入主界面
  }
}

export async function saveExitHintShown(context: common.UIAbilityContext, shown: boolean): Promise<void> {
  try {
    const store: preferences.Preferences = await openStore(context);
    await store.put(KEY_EXIT_HINT_SHOWN, shown);
    await store.flush();
  } catch (_error) {
    // 忽略持久化失败，会话内仍记住已提示
  }
}

export async function saveHeavy3dInterpNoticeDismissed(
  context: common.UIAbilityContext,
  dismissed: boolean
): Promise<void> {
  try {
    const store: preferences.Preferences = await openStore(context);
    await store.put(KEY_HEAVY_3D_INTERP_DISMISSED, dismissed);
    await store.flush();
  } catch (_error) {
    // 忽略持久化失败
  }
}

export async function saveRenderNoticeDismissed(
  context: common.UIAbilityContext,
  dismissed: boolean
): Promise<void> {
  try {
    const store: preferences.Preferences = await openStore(context);
    await store.put(KEY_RENDER_NOTICE_DISMISSED, dismissed);
    await store.flush();
  } catch (_error) {
    // 忽略持久化失败
  }
}

export async function saveInGameExportLogButton(
  context: common.UIAbilityContext,
  enabled: boolean
): Promise<void> {
  AppStorage.setOrCreate<boolean>(APP_STORAGE_IN_GAME_EXPORT_LOG_KEY, enabled);
  try {
    const store: preferences.Preferences = await openStore(context);
    await store.put(KEY_IN_GAME_EXPORT_LOG_BUTTON, enabled);
    await store.flush();
  } catch (_error) {
    // 忽略持久化失败，当前会话仍保持 AppStorage 同步
  }
}

export async function saveLibraryViewMode(
  context: common.UIAbilityContext,
  mode: LibraryViewMode
): Promise<void> {
  AppStorage.setOrCreate<LibraryViewMode>(APP_STORAGE_LIBRARY_VIEW_MODE_KEY, mode);
  try {
    const store: preferences.Preferences = await openStore(context);
    await store.put(KEY_LIBRARY_VIEW_MODE, mode);
    await store.flush();
  } catch (_error) {
    // 忽略持久化失败，当前会话仍保持 AppStorage 同步
  }
}

export async function saveLibrarySortMode(
  context: common.UIAbilityContext,
  mode: LibrarySortMode
): Promise<void> {
  AppStorage.setOrCreate<LibrarySortMode>(APP_STORAGE_LIBRARY_SORT_MODE_KEY, mode);
  try {
    const store: preferences.Preferences = await openStore(context);
    await store.put(KEY_LIBRARY_SORT_MODE, mode);
    await store.flush();
  } catch (_error) {
    // 忽略持久化失败，当前会话仍保持 AppStorage 同步
  }
}

export async function saveShowDumps(
  context: common.UIAbilityContext,
  show: boolean
): Promise<void> {
  AppStorage.setOrCreate<boolean>(APP_STORAGE_SHOW_DUMPS_KEY, show);
  try {
    const store: preferences.Preferences = await openStore(context);
    await store.put(KEY_SHOW_DUMPS, show);
    await store.flush();
  } catch (_error) {
    // 忽略持久化失败，当前会话仍保持 AppStorage 同步
  }
}

export async function savePendingHandover(
  context: common.UIAbilityContext,
  target: PendingHandoverTarget
): Promise<void> {
  try {
    const store: preferences.Preferences = await openStore(context);
    await store.put(KEY_PENDING_HANDOVER_JSON, JSON.stringify(target));
    await store.flush();
  } catch (_error) {
    // 忽略续启目标持久化失败
  }
}

export async function consumePendingHandover(
  context: common.UIAbilityContext
): Promise<PendingHandoverTarget | undefined> {
  try {
    const store: preferences.Preferences = await openStore(context);
    const raw: preferences.ValueType = await store.get(KEY_PENDING_HANDOVER_JSON, '');
    if (typeof raw !== 'string' || raw.length === 0) {
      return undefined;
    }
    await store.put(KEY_PENDING_HANDOVER_JSON, '');
    await store.flush();
    const parsed: RawPendingHandoverJson = JSON.parse(raw) as RawPendingHandoverJson;
    const path: string = typeof parsed.path === 'string' ? parsed.path : '';
    const programIndex: number = typeof parsed.programIndex === 'number' && Number.isFinite(parsed.programIndex)
      ? Math.max(0, Math.trunc(parsed.programIndex))
      : 0;
    const title: string = typeof parsed.title === 'string' ? parsed.title : '';
    const ts: number = typeof parsed.timestampMs === 'number' && Number.isFinite(parsed.timestampMs)
      ? parsed.timestampMs
      : 0;
    if (path.length === 0 || (ts > 0 && Math.abs(Date.now() - ts) > 30000)) {
      return undefined;
    }
    return {
      path: path,
      programIndex: programIndex,
      title: title,
      timestampMs: ts
    };
  } catch (_error) {
    return undefined;
  }
}
