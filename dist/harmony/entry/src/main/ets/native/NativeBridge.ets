// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
import { common } from '@kit.AbilityKit';
import { BusinessError, deviceInfo } from '@kit.BasicServicesKit';
import { fileIo, picker } from '@kit.CoreFileKit';
import native from 'libmain.so';
import { collectExecutionPolicy } from '../diagnostics/ExecutionPolicy';
import { diagnosticLine, limitDiagnosticUtf8 } from '../diagnostics/DiagnosticText';

export type GameKind = 'recompiled' | 'dump';
export type GameState = 'ready' | 'needsRecompile' | 'notRecompiled' | 'sourceMissing';
export type PrepareLaunchReason =
  'needsRecompile' | 'notRecompiled' | 'sourceMissing' | 'notFound' | 'probeFailed' | 'vulkanUnsupported' |
  'unsupported32Bit' | 'keysMissing' | 'alreadyPrepared' | 'jobRunning' | 'error' | '';
export type CompileJobKind = 'compile' | 'recompile' | 'aot';
export type CompileJobState = 'waiting' | 'running' | 'ok' | 'failed';
export type LaunchCheckAction =
  'launch' | 'needCompile' | 'needRecompile' | 'chooseCompiledOrRecompile' | 'sourceMissing' | 'jobRunning' |
  'unsupported32Bit' | 'keysMissing' | 'error';
export type GameStateOp = 'save' | 'load' | 'delete' | 'unknown';

export interface GameStateActionResult {
  op: GameStateOp;
  slot: number;
  ok: boolean;
  why: string;
}
export type AddonKind = 'update' | 'dlc';

export interface SimpleActionResult {
  ok: boolean;
  reason: string;
  message: string;
}

export interface FrontendInitResult {
  ok: boolean;
  root: string;
  language: string;
  message: string;
}

export interface StorageStatusResult {
  ok: boolean;
  keysInstalled: boolean;
  keysPath: string;
  titleKeysInstalled: boolean;
  titleKeysPath: string;
  firmwareInstalled: boolean;
  firmwareNcaCount: number;
  firmwareDir: string;
  dataDir: string;
  recompiledDir: string;
  dumpsDir: string;
  freeBytes: number;
  message: string;
}

export interface GameEntry {
  id: string;
  path: string;
  title: string;
  titleId: string;
  version: string;
  kind: GameKind;
  state: GameState;
  icon: string;
  recentRank: number;
  addons: number;
  hidden: boolean;
  sizeBytes: number;
  sourcePath: string;
  activeJobId: number;
}

export interface AddonSetEntry {
  titleId: string;
  name: string;
  program: string;
  dump: string;
  updateVersion: string;
  count: number;
  files: string[];
}

export interface ListGamesResult {
  ok: boolean;
  games: GameEntry[];
  addonSets: AddonSetEntry[];
  message: string;
}

export interface PrepareLaunchOptions {
  programIndex?: number;
  loadSaveState?: string;
  heavy3dHint?: boolean;
  handover?: boolean;
}

export interface PrepareLaunchResult {
  ok: boolean;
  argc: number;
  reason: PrepareLaunchReason;
  message: string;
  cpuMode: string;
  launchedPath: string;
  is64Bit: boolean;
}

export interface PrepareLegacyUiResult {
  ok: boolean;
  reason: string;
  message: string;
}

export interface ExportLogsResult {
  ok: boolean;
  cancelled: boolean;
  bytes: number;
  message: string;
}

export interface CompileJobEntry {
  id: number;
  kind: CompileJobKind;
  state: CompileJobState;
  path: string;
  name: string;
  percent: number;
  stepLabel: string;
  stepDetail: string;
  progressText: string;
  said: string;
  place: number;
}

export interface JobsSnapshot {
  ok: boolean;
  runningJobId: number;
  overallPercent: number;
  jobs: CompileJobEntry[];
  message: string;
}

export interface EnqueueJobOptions {
  withAddons?: boolean;
  force?: boolean;
}

export interface EnqueueJobResult {
  ok: boolean;
  jobId: number;
  added: boolean;
  reason: string;
  message: string;
}

export interface JobLogResult {
  ok: boolean;
  jobId: number;
  text: string;
  truncated: boolean;
  message: string;
}

export interface RequestDumpIconsResult {
  ok: boolean;
  queued: number;
  message: string;
}

export interface LaunchCheckResult {
  ok: boolean;
  action: LaunchCheckAction;
  runningJobId: number;
  runningJobName: string;
  compiledPath: string;
  hasAddonDumps: boolean;
  addonSummary: string;
  roomWarning: boolean;
  needBytes: number;
  freeBytes: number;
  missingSourcePath: string;
  keysInstalled: boolean;
  is64Bit: boolean;
  archBits: number;
  willUseInterpreter: boolean;
  heavy3dHint: boolean;
  message: string;
}

export interface GameAddonEntry {
  entry: string;
  name: string;
  shown: string;
  kind: AddonKind;
  enabled: boolean;
}

export interface GameModEntry {
  name: string;
  enabled: boolean;
}

export interface GameCheatEntry {
  name: string;
  enabled: boolean;
}

export interface GameSaveStateEntry {
  id: string;
  path: string;
  name: string;
  mtimeMs: number;
  sizeBytes: number;
  thumbPath: string;
}

export interface GameProgramEntry {
  index: number;
  name: string;
}

export interface GameAotInfo {
  available: boolean;
  compatible: boolean;
  cacheBytes: number;
  cacheOpt: string;
  gameOpt: string;
  reason: string;
}

export interface GameDetailsResult {
  ok: boolean;
  path: string;
  title: string;
  titleId: string;
  version: string;
  kind: GameKind;
  state: GameState;
  sourcePath: string;
  missingSourcePath: string;
  icon: string;
  hasPerGameSettings: boolean;
  perGameSummary: string;
  addons: GameAddonEntry[];
  mods: GameModEntry[];
  cheats: GameCheatEntry[];
  saveStates: GameSaveStateEntry[];
  programs: GameProgramEntry[];
  aot: GameAotInfo;
  cacheBytes: number;
  supportsDynamicFps: boolean;
  dynamicFpsNeedsPatch: boolean;
  dynamicFpsSupportedVer: string;
  supportsNativeRes: boolean;
  nativeResSupportedVer: string;
  message: string;
}

export interface CleanCacheResult {
  ok: boolean;
  freedBytes: number;
  removedFiles: number;
  reason: string;
  message: string;
}

export interface HiddenGameEntry {
  path: string;
  title: string;
  kind: GameKind;
}

export interface ListHiddenGamesResult {
  ok: boolean;
  games: HiddenGameEntry[];
  message: string;
}

export interface ImportFileResult {
  ok: boolean;
  reason: string;
  path: string;
  installedAs: string;
  files: number;
  bytes: number;
  existingCount: number;
  titles: string[];
  message: string;
}

export interface ExportFileResult {
  ok: boolean;
  reason: string;
  bytes: number;
  files: number;
  message: string;
}

// Wave 2 types: schema settings, maintenance, storage, users, saves, NCA pack.
export type SettingKind = 'words' | 'slider' | 'number' | 'text' | 'boxes' | 'secret';
export type SettingBasicCategory = 'general' | 'graphics' | 'controls' | 'geek';
export type SettingNumberType = '' | 'int' | 'float';
export type StorageFolderKey = 'recompiled' | 'dumps' | 'saves' | 'cache' | 'logs';
export type UserPictureMode = 'mii' | 'file';
export type NcaPackFormat = 'dxci' | 'dnsp';

export interface SettingWordOption {
  value: string;
  label: string;
}

export interface SettingBoxOption {
  value: string;
  label: string;
  about: string;
}

export interface SettingSchemaItem {
  key: string;
  section: string;
  page: string;
  pageLabel: string;
  label: string;
  help: string;
  kind: SettingKind;
  basicCategory: SettingBasicCategory;
  defaultValue: string;
  defaultLabel: string;
  inheritedLabel: string;
  words: SettingWordOption[];
  numberType: SettingNumberType;
  min: number;
  max: number;
  open: boolean;
  disabled: boolean;
  disabledReason: string;
  boxes: SettingBoxOption[];
}

export interface SettingSchemaSection {
  name: string;
  label: string;
  items: SettingSchemaItem[];
}

export interface SettingsSchemaResult {
  ok: boolean;
  scope: string;
  isGame: boolean;
  sections: SettingSchemaSection[];
  message: string;
}

export interface SettingValueEntry {
  raw: string;
  effectiveRaw: string;
  shown: string;
  isDefault: boolean;
  inherited: boolean;
}

export interface ReadSettingsResult {
  ok: boolean;
  scope: string;
  changedCount: number;
  values: Record<string, SettingValueEntry>;
  message: string;
}

export interface WriteSettingResult {
  ok: boolean;
  key: string;
  raw: string;
  effectiveRaw: string;
  shown: string;
  isDefault: boolean;
  changedCount: number;
  needsRecompile: boolean;
  recompileHint: string;
  reason: string;
  message: string;
}

export interface ResetSettingsResult {
  ok: boolean;
  changedCount: number;
  reason: string;
  message: string;
}

export interface MaintenanceActionItem {
  ok: boolean;
  file: string;
  what: string;
}

export interface MaintenanceActionResult {
  ok: boolean;
  count: number;
  done: number;
  items: MaintenanceActionItem[];
  reason: string;
  message: string;
}

export interface StorageFolderEntry {
  key: StorageFolderKey;
  label: string;
  path: string;
  bytes: number;
}

export interface LlvmCacheEntry {
  name: string;
  path: string;
  files: number;
  bytes: number;
}

export interface StorageDetailsResult {
  ok: boolean;
  root: string;
  freeBytes: number;
  totalBytes: number;
  folders: StorageFolderEntry[];
  llvmCaches: LlvmCacheEntry[];
  message: string;
}

export interface CleanLlvmFolderEntry {
  name: string;
  files: number;
  bytes: number;
}

export interface CleanLlvmCachesResult {
  ok: boolean;
  totalFiles: number;
  totalBytes: number;
  folders: CleanLlvmFolderEntry[];
  reason: string;
  message: string;
}

export interface SwitchUserEntry {
  number: number;
  uid: string;
  nickname: string;
  selected: boolean;
  miiName: string;
  pictureMode: UserPictureMode;
  picturePath: string;
}

export interface ListUsersResult {
  ok: boolean;
  selectedNumber: number;
  miiNames: string[];
  users: SwitchUserEntry[];
  message: string;
}

export interface GameSaveEntry {
  titleId: string;
  gameTitle: string;
  gamePath: string;
  folder: string;
  exists: boolean;
  bytes: number;
  icon: string;
}

export interface ListSavesResult {
  ok: boolean;
  userNumber: number;
  userNickname: string;
  userUid: string;
  saves: GameSaveEntry[];
  message: string;
}

export interface PackNcaResult {
  ok: boolean;
  jobId: number;
  reason: string;
  message: string;
}

// Raw JSON shapes for strict ArkTS parsing.
interface RawSimpleJson {
  ok?: boolean;
  reason?: string;
  message?: string;
}

interface RawFrontendInitJson {
  ok?: boolean;
  root?: string;
  language?: string;
  message?: string;
}

interface RawStorageStatusJson {
  ok?: boolean;
  keysInstalled?: boolean;
  keysPath?: string;
  titleKeysInstalled?: boolean;
  titleKeysPath?: string;
  firmwareInstalled?: boolean;
  firmwareNcaCount?: number;
  firmwareDir?: string;
  dataDir?: string;
  recompiledDir?: string;
  dumpsDir?: string;
  freeBytes?: number;
  message?: string;
}

interface RawGameEntryJson {
  id?: string;
  path?: string;
  title?: string;
  titleId?: string;
  version?: string;
  kind?: string;
  state?: string;
  icon?: string;
  recentRank?: number;
  addons?: number;
  hidden?: boolean;
  sizeBytes?: number;
  sourcePath?: string;
  activeJobId?: number;
}

interface RawAddonSetJson {
  titleId?: string;
  name?: string;
  program?: string;
  dump?: string;
  updateVersion?: string;
  count?: number;
  files?: string[];
}

interface RawListGamesJson {
  ok?: boolean;
  games?: RawGameEntryJson[];
  addonSets?: RawAddonSetJson[];
  message?: string;
}

interface RawPrepareLaunchJson {
  ok?: boolean;
  argc?: number;
  reason?: string;
  message?: string;
  cpuMode?: string;
  launchedPath?: string;
  is64Bit?: boolean;
}

interface RawPrepareLegacyUiJson {
  ok?: boolean;
  reason?: string;
  message?: string;
}

export interface RawCompileJobJson {
  id?: number;
  kind?: string;
  state?: string;
  path?: string;
  name?: string;
  percent?: number;
  stepLabel?: string;
  stepDetail?: string;
  progressText?: string;
  said?: string;
  place?: number;
}

export interface RawJobsSnapshotJson {
  ok?: boolean;
  runningJobId?: number;
  overallPercent?: number;
  jobs?: RawCompileJobJson[];
  message?: string;
}

interface RawEnqueueJobJson {
  ok?: boolean;
  jobId?: number;
  added?: boolean;
  reason?: string;
  message?: string;
}

interface RawJobLogJson {
  ok?: boolean;
  jobId?: number;
  text?: string;
  truncated?: boolean;
  message?: string;
}

interface RawRequestDumpIconsJson {
  ok?: boolean;
  queued?: number;
  message?: string;
}

interface RawLaunchCheckJson {
  ok?: boolean;
  action?: string;
  runningJobId?: number;
  runningJobName?: string;
  compiledPath?: string;
  hasAddonDumps?: boolean;
  addonSummary?: string;
  roomWarning?: boolean;
  needBytes?: number;
  freeBytes?: number;
  missingSourcePath?: string;
  keysInstalled?: boolean;
  is64Bit?: boolean;
  archBits?: number;
  willUseInterpreter?: boolean;
  heavy3dHint?: boolean;
  message?: string;
}

interface RawGameAddonJson {
  entry?: string;
  name?: string;
  shown?: string;
  kind?: string;
  enabled?: boolean;
}

interface RawGameModJson {
  name?: string;
  enabled?: boolean;
}

interface RawGameCheatJson {
  name?: string;
  enabled?: boolean;
}

interface RawGameSaveStateJson {
  id?: string;
  path?: string;
  name?: string;
  mtimeMs?: number;
  sizeBytes?: number;
  thumbPath?: string;
}

interface RawGameProgramJson {
  index?: number;
  name?: string;
}

interface RawGameAotJson {
  available?: boolean;
  compatible?: boolean;
  cacheBytes?: number;
  cacheOpt?: string;
  gameOpt?: string;
  reason?: string;
}

interface RawGameDetailsJson {
  ok?: boolean;
  path?: string;
  title?: string;
  titleId?: string;
  version?: string;
  kind?: string;
  state?: string;
  sourcePath?: string;
  missingSourcePath?: string;
  icon?: string;
  hasPerGameSettings?: boolean;
  perGameSummary?: string;
  addons?: RawGameAddonJson[];
  mods?: RawGameModJson[];
  cheats?: RawGameCheatJson[];
  saveStates?: RawGameSaveStateJson[];
  programs?: RawGameProgramJson[];
  aot?: RawGameAotJson;
  cacheBytes?: number;
  supportsDynamicFps?: boolean;
  dynamicFpsNeedsPatch?: boolean;
  dynamicFpsSupportedVer?: string;
  supportsNativeRes?: boolean;
  nativeResSupportedVer?: string;
  message?: string;
}

interface RawCleanCacheJson {
  ok?: boolean;
  freedBytes?: number;
  removedFiles?: number;
  reason?: string;
  message?: string;
}

interface RawHiddenGameJson {
  path?: string;
  title?: string;
  kind?: string;
}

interface RawListHiddenGamesJson {
  ok?: boolean;
  games?: RawHiddenGameJson[];
  message?: string;
}

interface RawImportFileJson {
  ok?: boolean;
  reason?: string;
  path?: string;
  installedAs?: string;
  files?: number;
  bytes?: number;
  existingCount?: number;
  titles?: string[];
  message?: string;
}

interface RawNativePopGameStateResult {
  op?: string;
  slot?: number;
  ok?: boolean;
  why?: string;
}

interface NativePopStateBridge {
  popGameStateResult?: () => RawNativePopGameStateResult | undefined;
}

interface RawExportFileJson {
  ok?: boolean;
  reason?: string;
  bytes?: number;
  files?: number;
  message?: string;
}

interface RawSettingWordJson {
  value?: string;
  label?: string;
}

interface RawSettingBoxJson {
  value?: string;
  label?: string;
  about?: string;
}

interface RawSettingSchemaItemJson {
  key?: string;
  section?: string;
  page?: string;
  pageLabel?: string;
  label?: string;
  help?: string;
  kind?: string;
  basicCategory?: string;
  defaultValue?: string;
  defaultLabel?: string;
  inheritedLabel?: string;
  words?: RawSettingWordJson[];
  numberType?: string;
  min?: number;
  max?: number;
  open?: boolean;
  disabled?: boolean;
  disabledReason?: string;
  boxes?: RawSettingBoxJson[];
}

interface RawSettingSchemaSectionJson {
  name?: string;
  label?: string;
  items?: RawSettingSchemaItemJson[];
}

interface RawSettingsSchemaJson {
  ok?: boolean;
  scope?: string;
  isGame?: boolean;
  sections?: RawSettingSchemaSectionJson[];
  message?: string;
}

interface RawSettingValueJson {
  raw?: string;
  effectiveRaw?: string;
  shown?: string;
  isDefault?: boolean;
  inherited?: boolean;
}

interface RawReadSettingsJson {
  ok?: boolean;
  scope?: string;
  changedCount?: number;
  values?: Record<string, RawSettingValueJson>;
  message?: string;
}

interface RawWriteSettingJson {
  ok?: boolean;
  key?: string;
  raw?: string;
  effectiveRaw?: string;
  shown?: string;
  isDefault?: boolean;
  changedCount?: number;
  needsRecompile?: boolean;
  recompileHint?: string;
  reason?: string;
  message?: string;
}

interface RawResetSettingsJson {
  ok?: boolean;
  changedCount?: number;
  reason?: string;
  message?: string;
}

interface RawMaintenanceItemJson {
  ok?: boolean;
  file?: string;
  what?: string;
}

interface RawMaintenanceActionJson {
  ok?: boolean;
  count?: number;
  done?: number;
  items?: RawMaintenanceItemJson[];
  reason?: string;
  message?: string;
}

interface RawStorageFolderJson {
  key?: string;
  label?: string;
  path?: string;
  bytes?: number;
}

interface RawLlvmCacheJson {
  name?: string;
  path?: string;
  files?: number;
  bytes?: number;
}

interface RawStorageDetailsJson {
  ok?: boolean;
  root?: string;
  freeBytes?: number;
  totalBytes?: number;
  folders?: RawStorageFolderJson[];
  llvmCaches?: RawLlvmCacheJson[];
  message?: string;
}

interface RawCleanLlvmFolderJson {
  name?: string;
  files?: number;
  bytes?: number;
}

interface RawCleanLlvmCachesJson {
  ok?: boolean;
  totalFiles?: number;
  totalBytes?: number;
  folders?: RawCleanLlvmFolderJson[];
  reason?: string;
  message?: string;
}

interface RawSwitchUserJson {
  number?: number;
  uid?: string;
  nickname?: string;
  selected?: boolean;
  miiName?: string;
  pictureMode?: string;
  picturePath?: string;
}

interface RawListUsersJson {
  ok?: boolean;
  selectedNumber?: number;
  miiNames?: string[];
  users?: RawSwitchUserJson[];
  message?: string;
}

interface RawGameSaveJson {
  titleId?: string;
  gameTitle?: string;
  gamePath?: string;
  folder?: string;
  exists?: boolean;
  bytes?: number;
  icon?: string;
}

interface RawListSavesJson {
  ok?: boolean;
  userNumber?: number;
  userNickname?: string;
  userUid?: string;
  saves?: RawGameSaveJson[];
  message?: string;
}

interface RawPackNcaJson {
  ok?: boolean;
  jobId?: number;
  reason?: string;
  message?: string;
}

function asString(value: string | undefined, fallback: string = ''): string {
  return typeof value === 'string' ? value : fallback;
}

function asNumber(value: number | undefined, fallback: number = 0): number {
  return typeof value === 'number' && Number.isFinite(value) ? value : fallback;
}

function normalizeGameKind(raw: string | undefined): GameKind {
  return raw === 'recompiled' ? 'recompiled' : 'dump';
}

function normalizeGameState(raw: string | undefined): GameState {
  if (raw === 'ready' || raw === 'needsRecompile' || raw === 'notRecompiled' || raw === 'sourceMissing') {
    return raw;
  }
  return 'notRecompiled';
}

function normalizePrepareReason(raw: string | undefined): PrepareLaunchReason {
  if (raw === 'needsRecompile' || raw === 'notRecompiled' || raw === 'sourceMissing' ||
    raw === 'notFound' || raw === 'probeFailed' || raw === 'vulkanUnsupported' ||
    raw === 'unsupported32Bit' || raw === 'keysMissing' ||
    raw === 'alreadyPrepared' || raw === 'jobRunning' || raw === 'error') {
    return raw;
  }
  return raw !== undefined && raw.length > 0 ? 'error' : '';
}

function normalizeJobKind(raw: string | undefined): CompileJobKind {
  if (raw === 'compile' || raw === 'recompile' || raw === 'aot') {
    return raw;
  }
  return 'recompile';
}

function normalizeJobState(raw: string | undefined): CompileJobState {
  if (raw === 'waiting' || raw === 'running' || raw === 'ok' || raw === 'failed') {
    return raw;
  }
  return 'waiting';
}

function normalizeLaunchCheckAction(raw: string | undefined): LaunchCheckAction {
  if (raw === 'launch' || raw === 'needCompile' || raw === 'needRecompile' ||
    raw === 'chooseCompiledOrRecompile' || raw === 'sourceMissing' || raw === 'jobRunning' ||
    raw === 'unsupported32Bit' || raw === 'keysMissing') {
    return raw;
  }
  return 'error';
}

function formatError(error: Object): string {
  const err = error as BusinessError;
  if (err && typeof err.message === 'string' && err.message.length > 0) {
    return err.message;
  }
  return String(error);
}

export function formatByteSize(bytes: number): string {
  if (!Number.isFinite(bytes) || bytes <= 0) {
    return '0 B';
  }
  const units: string[] = ['B', 'KB', 'MB', 'GB', 'TB'];
  let value: number = bytes;
  let idx: number = 0;
  while (value >= 1024 && idx < units.length - 1) {
    value /= 1024;
    idx++;
  }
  if (idx === 0) {
    return `${Math.round(value)} B`;
  }
  if (value >= 100) {
    return `${value.toFixed(0)} ${units[idx]}`;
  }
  return `${value.toFixed(1)} ${units[idx]}`;
}

export function emptyJobsSnapshot(): JobsSnapshot {
  return {
    ok: true,
    runningJobId: 0,
    overallPercent: -1,
    jobs: [],
    message: ''
  };
}

export function parseJobsSnapshotObject(parsed: RawJobsSnapshotJson): JobsSnapshot {
  const rawJobs: RawCompileJobJson[] = Array.isArray(parsed.jobs) ? parsed.jobs : [];
  const jobs: CompileJobEntry[] = [];
  for (let i: number = 0; i < rawJobs.length; i++) {
    const item: RawCompileJobJson = rawJobs[i];
    const id: number = asNumber(item.id, 0);
    if (id <= 0) {
      continue;
    }
    jobs.push({
      id: id,
      kind: normalizeJobKind(item.kind),
      state: normalizeJobState(item.state),
      path: asString(item.path),
      name: asString(item.name, '未命名任务'),
      percent: asNumber(item.percent, -1),
      stepLabel: asString(item.stepLabel),
      stepDetail: asString(item.stepDetail),
      progressText: asString(item.progressText),
      said: asString(item.said),
      place: asNumber(item.place, 0)
    });
  }
  return {
    ok: parsed.ok !== false,
    runningJobId: asNumber(parsed.runningJobId, 0),
    overallPercent: asNumber(parsed.overallPercent, -1),
    jobs: jobs,
    message: asString(parsed.message)
  };
}

function parseSimpleResult(rawText: string, fallbackError: string): SimpleActionResult {
  const parsed = JSON.parse(rawText) as RawSimpleJson;
  const ok: boolean = parsed.ok === true;
  return {
    ok: ok,
    reason: asString(parsed.reason),
    message: asString(parsed.message, ok ? '' : fallbackError)
  };
}

export function initFrontend(): FrontendInitResult {
  try {
    const rawText: string = native.frontendInit();
    const parsed = JSON.parse(rawText) as RawFrontendInitJson;
    return {
      ok: parsed.ok === true,
      root: asString(parsed.root),
      language: asString(parsed.language, 'zh-Hans-CN'),
      message: asString(parsed.message)
    };
  } catch (error) {
    return {
      ok: false,
      root: '',
      language: 'zh-Hans-CN',
      message: `初始化原生前端失败：${formatError(error as Object)}`
    };
  }
}

export function queryStorageStatus(): StorageStatusResult {
  try {
    const rawText: string = native.storageStatus();
    const parsed = JSON.parse(rawText) as RawStorageStatusJson;
    return {
      ok: parsed.ok === true,
      keysInstalled: parsed.keysInstalled === true,
      keysPath: asString(parsed.keysPath),
      titleKeysInstalled: parsed.titleKeysInstalled === true,
      titleKeysPath: asString(parsed.titleKeysPath),
      firmwareInstalled: parsed.firmwareInstalled === true,
      firmwareNcaCount: asNumber(parsed.firmwareNcaCount, 0),
      firmwareDir: asString(parsed.firmwareDir),
      dataDir: asString(parsed.dataDir),
      recompiledDir: asString(parsed.recompiledDir),
      dumpsDir: asString(parsed.dumpsDir),
      freeBytes: asNumber(parsed.freeBytes, 0),
      message: asString(parsed.message)
    };
  } catch (error) {
    return {
      ok: false,
      keysInstalled: false,
      keysPath: '',
      titleKeysInstalled: false,
      titleKeysPath: '',
      firmwareInstalled: false,
      firmwareNcaCount: 0,
      firmwareDir: '',
      dataDir: '',
      recompiledDir: '',
      dumpsDir: '',
      freeBytes: 0,
      message: `读取存储状态失败：${formatError(error as Object)}`
    };
  }
}

export async function fetchGameList(): Promise<ListGamesResult> {
  try {
    const rawText: string = await native.listGames();
    const parsed = JSON.parse(rawText) as RawListGamesJson;
    const rawGames: RawGameEntryJson[] = Array.isArray(parsed.games) ? parsed.games : [];
    const games: GameEntry[] = [];
    for (let i: number = 0; i < rawGames.length; i++) {
      const item: RawGameEntryJson = rawGames[i];
      const id: string = asString(item.id);
      const path: string = asString(item.path);
      if (id.length === 0 && path.length === 0) {
        continue;
      }
      games.push({
        id: id.length > 0 ? id : path,
        path: path.length > 0 ? path : id,
        title: typeof item.title === 'string' && item.title.length > 0 ? item.title : '未命名游戏',
        titleId: asString(item.titleId),
        version: asString(item.version),
        kind: normalizeGameKind(item.kind),
        state: normalizeGameState(item.state),
        icon: asString(item.icon),
        recentRank: asNumber(item.recentRank, -1),
        addons: asNumber(item.addons, 0),
        hidden: item.hidden === true,
        sizeBytes: asNumber(item.sizeBytes, 0),
        sourcePath: asString(item.sourcePath),
        activeJobId: asNumber(item.activeJobId, 0)
      });
    }

    const rawAddonSets: RawAddonSetJson[] = Array.isArray(parsed.addonSets) ? parsed.addonSets : [];
    const addonSets: AddonSetEntry[] = [];
    for (let i: number = 0; i < rawAddonSets.length; i++) {
      const s: RawAddonSetJson = rawAddonSets[i];
      const files: string[] = [];
      if (Array.isArray(s.files)) {
        for (let j: number = 0; j < s.files.length; j++) {
          if (typeof s.files[j] === 'string') {
            files.push(s.files[j]);
          }
        }
      }
      addonSets.push({
        titleId: asString(s.titleId),
        name: asString(s.name),
        program: asString(s.program),
        dump: asString(s.dump),
        updateVersion: asString(s.updateVersion),
        count: asNumber(s.count, files.length),
        files: files
      });
    }

    return {
      ok: parsed.ok === true,
      games: games,
      addonSets: addonSets,
      message: asString(parsed.message)
    };
  } catch (error) {
    return {
      ok: false,
      games: [],
      addonSets: [],
      message: `读取游戏列表失败：${formatError(error as Object)}`
    };
  }
}

interface NativePrepareLaunchPayload {
  programIndex?: number;
  loadSaveState?: string;
  handover?: boolean;
}

export async function prepareGameLaunch(
  path: string,
  options?: PrepareLaunchOptions
): Promise<PrepareLaunchResult> {
  try {
    let optionsJson: string | undefined = undefined;
    if (options !== undefined && (
      options.programIndex !== undefined ||
      options.loadSaveState !== undefined ||
      options.handover !== undefined
    )) {
      const payload: NativePrepareLaunchPayload = {
        programIndex: options.programIndex,
        loadSaveState: options.loadSaveState,
        handover: options.handover
      };
      optionsJson = JSON.stringify(payload);
    }
    const rawText: string = optionsJson !== undefined
      ? await native.prepareLaunch(path, optionsJson)
      : await native.prepareLaunch(path);
    const parsed = JSON.parse(rawText) as RawPrepareLaunchJson;
    return {
      ok: parsed.ok === true,
      argc: asNumber(parsed.argc, 0),
      reason: normalizePrepareReason(parsed.reason),
      message: asString(parsed.message),
      cpuMode: asString(parsed.cpuMode),
      launchedPath: asString(parsed.launchedPath, path),
      is64Bit: parsed.is64Bit !== false
    };
  } catch (error) {
    return {
      ok: false,
      argc: 0,
      reason: 'error',
      message: `准备启动游戏失败：${formatError(error as Object)}`,
      cpuMode: '',
      launchedPath: path,
      is64Bit: true
    };
  }
}

export function prepareLegacyLauncher(): PrepareLegacyUiResult {
  try {
    const rawText: string = native.prepareLegacyUi();
    const parsed = JSON.parse(rawText) as RawPrepareLegacyUiJson;
    return {
      ok: parsed.ok === true,
      reason: asString(parsed.reason),
      message: asString(parsed.message)
    };
  } catch (error) {
    return {
      ok: false,
      reason: 'error',
      message: `切换原版原生界面失败：${formatError(error as Object)}`
    };
  }
}

export function sendNativeBackKey(): boolean {
  try {
    return native.sendBackKey();
  } catch (_error) {
    return false;
  }
}

// 游戏运行态控制：暂停/恢复、热重载设置、即时存档操作、退出当前游戏。
export function setGamePaused(paused: boolean): boolean {
  try {
    return native.setGamePaused(paused);
  } catch (_error) {
    return false;
  }
}

export function reloadGameSettings(): boolean {
  try {
    return native.reloadGameSettings();
  } catch (_error) {
    return false;
  }
}

export function gameStateAction(op: 'save' | 'load' | 'delete', slot: number): boolean {
  try {
    return native.gameStateAction(op, slot);
  } catch (_error) {
    return false;
  }
}

function normalizeGameStateOp(raw: string | undefined): GameStateOp {
  if (raw === 'save' || raw === 'load' || raw === 'delete') {
    return raw;
  }
  return 'unknown';
}

export function popGameStateResult(): GameStateActionResult | undefined {
  try {
    const raw: NativePopStateBridge = native as Object as NativePopStateBridge;
    if (typeof raw.popGameStateResult === 'function') {
      const res: RawNativePopGameStateResult | undefined = raw.popGameStateResult();
      if (res !== undefined && res !== null) {
        return {
          op: normalizeGameStateOp(res.op),
          slot: asNumber(res.slot, 0),
          ok: res.ok === true,
          why: asString(res.why)
        };
      }
    }
  } catch (_error) {
    // 忽略跨轨未合入时的可选导出异常
  }
  return undefined;
}

export function quitRunningGame(): boolean {
  try {
    return native.quitRunningGame();
  } catch (_error) {
    return false;
  }
}

export function registerNativeFrontendEvent(cb: ((eventJson: string) => void) | null): SimpleActionResult {
  try {
    return parseSimpleResult(native.onFrontendEvent(cb), '注册前端事件失败');
  } catch (error) {
    return {
      ok: false,
      reason: 'error',
      message: `注册前端事件失败：${formatError(error as Object)}`
    };
  }
}

export function queryJobsSnapshot(): JobsSnapshot {
  try {
    const rawText: string = native.jobsSnapshot();
    const parsed = JSON.parse(rawText) as RawJobsSnapshotJson;
    return parseJobsSnapshotObject(parsed);
  } catch (error) {
    return {
      ok: false,
      runningJobId: 0,
      overallPercent: -1,
      jobs: [],
      message: `读取任务队列失败：${formatError(error as Object)}`
    };
  }
}

export function enqueueGameRecompile(path: string, options?: EnqueueJobOptions): EnqueueJobResult {
  try {
    const optJson: string | undefined = options !== undefined ? JSON.stringify(options) : undefined;
    const rawText: string = optJson !== undefined
      ? native.enqueueRecompile(path, optJson)
      : native.enqueueRecompile(path);
    const parsed = JSON.parse(rawText) as RawEnqueueJobJson;
    return {
      ok: parsed.ok === true,
      jobId: asNumber(parsed.jobId, 0),
      added: parsed.added === true,
      reason: asString(parsed.reason),
      message: asString(parsed.message)
    };
  } catch (error) {
    return {
      ok: false,
      jobId: 0,
      added: false,
      reason: 'error',
      message: `入队编译任务失败：${formatError(error as Object)}`
    };
  }
}

export function enqueueGameAotPack(path: string): EnqueueJobResult {
  try {
    const rawText: string = native.enqueueAotPack(path);
    const parsed = JSON.parse(rawText) as RawEnqueueJobJson;
    return {
      ok: parsed.ok === true,
      jobId: asNumber(parsed.jobId, 0),
      added: parsed.added === true,
      reason: asString(parsed.reason),
      message: asString(parsed.message)
    };
  } catch (error) {
    return {
      ok: false,
      jobId: 0,
      added: false,
      reason: 'error',
      message: `入队 AOT Pack 任务失败：${formatError(error as Object)}`
    };
  }
}

export function cancelCompileJob(jobId: number): SimpleActionResult {
  try {
    return parseSimpleResult(native.cancelJob(jobId), '取消任务失败');
  } catch (error) {
    return {
      ok: false,
      reason: 'error',
      message: `取消任务失败：${formatError(error as Object)}`
    };
  }
}

export function removeCompileJob(jobId: number): SimpleActionResult {
  try {
    return parseSimpleResult(native.removeJob(jobId), '移除任务失败');
  } catch (error) {
    return {
      ok: false,
      reason: 'error',
      message: `移除任务失败：${formatError(error as Object)}`
    };
  }
}

export function fetchJobLog(jobId: number, maxLines: number = 400): JobLogResult {
  try {
    const rawText: string = native.jobLog(jobId, maxLines);
    const parsed = JSON.parse(rawText) as RawJobLogJson;
    return {
      ok: parsed.ok === true,
      jobId: asNumber(parsed.jobId, jobId),
      text: asString(parsed.text),
      truncated: parsed.truncated === true,
      message: asString(parsed.message)
    };
  } catch (error) {
    return {
      ok: false,
      jobId: jobId,
      text: '',
      truncated: false,
      message: `读取任务日志失败：${formatError(error as Object)}`
    };
  }
}

export function triggerDumpIconExtraction(): RequestDumpIconsResult {
  try {
    const rawText: string = native.requestDumpIcons();
    const parsed = JSON.parse(rawText) as RawRequestDumpIconsJson;
    return {
      ok: parsed.ok === true,
      queued: asNumber(parsed.queued, 0),
      message: asString(parsed.message)
    };
  } catch (error) {
    return {
      ok: false,
      queued: 0,
      message: `请求提取封面失败：${formatError(error as Object)}`
    };
  }
}

export async function checkGameLaunch(path: string): Promise<LaunchCheckResult> {
  try {
    const rawText: string = await native.launchCheck(path);
    const parsed = JSON.parse(rawText) as RawLaunchCheckJson;
    return {
      ok: parsed.ok === true,
      action: normalizeLaunchCheckAction(parsed.action),
      runningJobId: asNumber(parsed.runningJobId, 0),
      runningJobName: asString(parsed.runningJobName),
      compiledPath: asString(parsed.compiledPath),
      hasAddonDumps: parsed.hasAddonDumps === true,
      addonSummary: asString(parsed.addonSummary),
      roomWarning: parsed.roomWarning === true,
      needBytes: asNumber(parsed.needBytes, 0),
      freeBytes: asNumber(parsed.freeBytes, 0),
      missingSourcePath: asString(parsed.missingSourcePath),
      keysInstalled: parsed.keysInstalled !== false,
      is64Bit: parsed.is64Bit !== false,
      archBits: asNumber(parsed.archBits, 0),
      willUseInterpreter: parsed.willUseInterpreter === true,
      heavy3dHint: parsed.heavy3dHint === true,
      message: asString(parsed.message)
    };
  } catch (error) {
    return {
      ok: false,
      action: 'error',
      runningJobId: 0,
      runningJobName: '',
      compiledPath: '',
      hasAddonDumps: false,
      addonSummary: '',
      roomWarning: false,
      needBytes: 0,
      freeBytes: 0,
      missingSourcePath: '',
      keysInstalled: true,
      is64Bit: true,
      archBits: 0,
      willUseInterpreter: false,
      heavy3dHint: false,
      message: `启动检查失败：${formatError(error as Object)}`
    };
  }
}

export async function fetchGameDetails(path: string): Promise<GameDetailsResult> {
  const emptyAot: GameAotInfo = {
    available: false,
    compatible: false,
    cacheBytes: 0,
    cacheOpt: '',
    gameOpt: '',
    reason: ''
  };
  try {
    const rawText: string = await native.gameDetails(path);
    const parsed = JSON.parse(rawText) as RawGameDetailsJson;
    const addons: GameAddonEntry[] = [];
    if (Array.isArray(parsed.addons)) {
      for (let i: number = 0; i < parsed.addons.length; i++) {
        const a: RawGameAddonJson = parsed.addons[i];
        addons.push({
          entry: asString(a.entry),
          name: asString(a.name),
          shown: asString(a.shown, asString(a.name)),
          kind: a.kind === 'update' ? 'update' : 'dlc',
          enabled: a.enabled === true
        });
      }
    }
    const mods: GameModEntry[] = [];
    if (Array.isArray(parsed.mods)) {
      for (let i: number = 0; i < parsed.mods.length; i++) {
        const m: RawGameModJson = parsed.mods[i];
        mods.push({
          name: asString(m.name),
          enabled: m.enabled === true
        });
      }
    }
    const cheats: GameCheatEntry[] = [];
    if (Array.isArray(parsed.cheats)) {
      for (let i: number = 0; i < parsed.cheats.length; i++) {
        const c: RawGameCheatJson = parsed.cheats[i];
        cheats.push({
          name: asString(c.name),
          enabled: c.enabled === true
        });
      }
    }
    const saveStates: GameSaveStateEntry[] = [];
    if (Array.isArray(parsed.saveStates)) {
      for (let i: number = 0; i < parsed.saveStates.length; i++) {
        const s: RawGameSaveStateJson = parsed.saveStates[i];
        saveStates.push({
          id: asString(s.id, asString(s.path)),
          path: asString(s.path),
          name: asString(s.name, '存档状态'),
          mtimeMs: asNumber(s.mtimeMs, 0),
          sizeBytes: asNumber(s.sizeBytes, 0),
          thumbPath: asString(s.thumbPath)
        });
      }
    }
    const programs: GameProgramEntry[] = [];
    if (Array.isArray(parsed.programs)) {
      for (let i: number = 0; i < parsed.programs.length; i++) {
        const p: RawGameProgramJson = parsed.programs[i];
        programs.push({
          index: asNumber(p.index, i),
          name: asString(p.name, `程序 ${i + 1}`)
        });
      }
    }
    const rawAot: RawGameAotJson | undefined = parsed.aot;
    const aot: GameAotInfo = rawAot !== undefined ? {
      available: rawAot.available === true,
      compatible: rawAot.compatible === true,
      cacheBytes: asNumber(rawAot.cacheBytes, 0),
      cacheOpt: asString(rawAot.cacheOpt),
      gameOpt: asString(rawAot.gameOpt),
      reason: asString(rawAot.reason)
    } : emptyAot;

    return {
      ok: parsed.ok === true,
      path: asString(parsed.path, path),
      title: asString(parsed.title, '未命名游戏'),
      titleId: asString(parsed.titleId),
      version: asString(parsed.version),
      kind: normalizeGameKind(parsed.kind),
      state: normalizeGameState(parsed.state),
      sourcePath: asString(parsed.sourcePath),
      missingSourcePath: asString(parsed.missingSourcePath),
      icon: asString(parsed.icon),
      hasPerGameSettings: parsed.hasPerGameSettings === true,
      perGameSummary: asString(parsed.perGameSummary),
      addons: addons,
      mods: mods,
      cheats: cheats,
      saveStates: saveStates,
      programs: programs,
      aot: aot,
      cacheBytes: asNumber(parsed.cacheBytes, 0),
      supportsDynamicFps: parsed.supportsDynamicFps === true,
      dynamicFpsNeedsPatch: parsed.dynamicFpsNeedsPatch === true,
      dynamicFpsSupportedVer: asString(parsed.dynamicFpsSupportedVer),
      supportsNativeRes: parsed.supportsNativeRes === true,
      nativeResSupportedVer: asString(parsed.nativeResSupportedVer),
      message: asString(parsed.message)
    };
  } catch (error) {
    return {
      ok: false,
      path: path,
      title: '',
      titleId: '',
      version: '',
      kind: 'dump',
      state: 'notRecompiled',
      sourcePath: '',
      missingSourcePath: '',
      icon: '',
      hasPerGameSettings: false,
      perGameSummary: '',
      addons: [],
      mods: [],
      cheats: [],
      saveStates: [],
      programs: [],
      aot: emptyAot,
      cacheBytes: 0,
      supportsDynamicFps: false,
      dynamicFpsNeedsPatch: false,
      dynamicFpsSupportedVer: '',
      supportsNativeRes: false,
      nativeResSupportedVer: '',
      message: `读取游戏详情失败：${formatError(error as Object)}`
    };
  }
}

export function toggleGameAddon(gamePath: string, entry: string, enabled: boolean): SimpleActionResult {
  try {
    return parseSimpleResult(native.setAddonEnabled(gamePath, entry, enabled), '更新附加内容状态失败');
  } catch (error) {
    return { ok: false, reason: 'error', message: `更新附加内容状态失败：${formatError(error as Object)}` };
  }
}

export function toggleGameMod(gamePath: string, modName: string, enabled: boolean): SimpleActionResult {
  try {
    return parseSimpleResult(native.setModEnabled(gamePath, modName, enabled), '更新 Mod 状态失败');
  } catch (error) {
    return { ok: false, reason: 'error', message: `更新 Mod 状态失败：${formatError(error as Object)}` };
  }
}

export function toggleGameCheat(gamePath: string, cheatName: string, enabled: boolean): SimpleActionResult {
  try {
    return parseSimpleResult(native.setCheatEnabled(gamePath, cheatName, enabled), '更新金手指状态失败');
  } catch (error) {
    return { ok: false, reason: 'error', message: `更新金手指状态失败：${formatError(error as Object)}` };
  }
}

export async function removeSaveState(gamePath: string, statePath: string): Promise<SimpleActionResult> {
  try {
    return parseSimpleResult(await native.deleteSaveState(gamePath, statePath), '删除存档状态失败');
  } catch (error) {
    return { ok: false, reason: 'error', message: `删除存档状态失败：${formatError(error as Object)}` };
  }
}

export async function cleanGameCache(gamePath: string): Promise<CleanCacheResult> {
  try {
    const rawText: string = await native.cleanCache(gamePath);
    const parsed = JSON.parse(rawText) as RawCleanCacheJson;
    return {
      ok: parsed.ok === true,
      freedBytes: asNumber(parsed.freedBytes, 0),
      removedFiles: asNumber(parsed.removedFiles, 0),
      reason: asString(parsed.reason),
      message: asString(parsed.message)
    };
  } catch (error) {
    return {
      ok: false,
      freedBytes: 0,
      removedFiles: 0,
      reason: 'error',
      message: `清理缓存失败：${formatError(error as Object)}`
    };
  }
}

export function hideGameEntry(path: string): SimpleActionResult {
  try {
    return parseSimpleResult(native.hideGame(path), '隐藏游戏失败');
  } catch (error) {
    return { ok: false, reason: 'error', message: `隐藏游戏失败：${formatError(error as Object)}` };
  }
}

export function restoreGameEntry(path: string): SimpleActionResult {
  try {
    return parseSimpleResult(native.restoreGame(path), '恢复游戏失败');
  } catch (error) {
    return { ok: false, reason: 'error', message: `恢复游戏失败：${formatError(error as Object)}` };
  }
}

export function fetchHiddenGames(): ListHiddenGamesResult {
  try {
    const rawText: string = native.listHiddenGames();
    const parsed = JSON.parse(rawText) as RawListHiddenGamesJson;
    const games: HiddenGameEntry[] = [];
    if (Array.isArray(parsed.games)) {
      for (let i: number = 0; i < parsed.games.length; i++) {
        const item: RawHiddenGameJson = parsed.games[i];
        const p: string = asString(item.path);
        if (p.length === 0) {
          continue;
        }
        games.push({
          path: p,
          title: asString(item.title, p),
          kind: normalizeGameKind(item.kind)
        });
      }
    }
    return {
      ok: parsed.ok === true,
      games: games,
      message: asString(parsed.message)
    };
  } catch (error) {
    return {
      ok: false,
      games: [],
      message: `读取已隐藏游戏失败：${formatError(error as Object)}`
    };
  }
}

export async function removeGameEntry(path: string, deleteSaves: boolean = false): Promise<SimpleActionResult> {
  try {
    return parseSimpleResult(await native.removeGame(path, deleteSaves), '移除游戏失败');
  } catch (error) {
    return { ok: false, reason: 'error', message: `移除游戏失败：${formatError(error as Object)}` };
  }
}

export async function nativeImportFile(
  kind: string,
  fd: number,
  name: string,
  size: number,
  targetJson?: string
): Promise<ImportFileResult> {
  try {
    const rawText: string = targetJson !== undefined
      ? await native.importFile(kind, fd, name, size, targetJson)
      : await native.importFile(kind, fd, name, size);
    const parsed = JSON.parse(rawText) as RawImportFileJson;
    const titles: string[] = [];
    if (Array.isArray(parsed.titles)) {
      for (let i: number = 0; i < parsed.titles.length; i++) {
        if (typeof parsed.titles[i] === 'string') {
          titles.push(parsed.titles[i]);
        }
      }
    }
    return {
      ok: parsed.ok === true,
      reason: asString(parsed.reason),
      path: asString(parsed.path),
      installedAs: asString(parsed.installedAs),
      files: asNumber(parsed.files, 0),
      bytes: asNumber(parsed.bytes, 0),
      existingCount: asNumber(parsed.existingCount, 0),
      titles: titles,
      message: asString(parsed.message)
    };
  } catch (error) {
    return {
      ok: false,
      reason: 'error',
      path: '',
      installedAs: '',
      files: 0,
      bytes: 0,
      existingCount: 0,
      titles: [],
      message: `导入文件失败：${formatError(error as Object)}`
    };
  }
}

export async function nativeExportFile(
  kind: string,
  fd: number,
  targetJson?: string
): Promise<ExportFileResult> {
  try {
    const rawText: string = targetJson !== undefined
      ? await native.exportFile(kind, fd, targetJson)
      : await native.exportFile(kind, fd);
    const parsed = JSON.parse(rawText) as RawExportFileJson;
    return {
      ok: parsed.ok === true,
      reason: asString(parsed.reason),
      bytes: asNumber(parsed.bytes, 0),
      files: asNumber(parsed.files, 0),
      message: asString(parsed.message)
    };
  } catch (error) {
    return {
      ok: false,
      reason: 'error',
      bytes: 0,
      files: 0,
      message: `导出文件失败：${formatError(error as Object)}`
    };
  }
}

export function buildDiagnosticHeader(
  versionName: string,
  executionPolicyAtStart: string,
  startupError: string,
  importDiagnostic: string
): string {
  let summary: string = `Application version: ${diagnosticLine(versionName, 48)}\n`;
  summary += `Execution policy at current process startup:\n${limitDiagnosticUtf8(executionPolicyAtStart || 'unknown (snapshot unavailable)', 600)}\n`;
  summary += `Execution policy at export:\n${limitDiagnosticUtf8(collectExecutionPolicy(), 600)}\n`;
  summary += 'Device security mode: unknown (not collected by this build)\n';
  summary += 'Permission query is auxiliary; native execution probe is authoritative.\n';
  try {
    summary += `Device type: ${diagnosticLine(deviceInfo.deviceType, 48)}\nModel: ${diagnosticLine(deviceInfo.productModel, 96)}\n`;
    summary += `SDK API: ${deviceInfo.sdkApiVersion}\nOS: ${diagnosticLine(deviceInfo.osFullName, 144)}\n`;
    summary += `Market name: ${diagnosticLine(deviceInfo.marketName, 144)}\n`;
  } catch (_error) {
    summary += 'Public device information unavailable.\n';
  }
  summary += `ArkTS startup error: ${diagnosticLine(startupError || '(none)', 480)}\n`;
  summary += `Last file import (current process only): ${diagnosticLine(importDiagnostic, 660)}\n`;
  return limitDiagnosticUtf8(summary, 3900);
}

export async function exportDiagnosticLogs(
  context: common.UIAbilityContext,
  versionName: string,
  executionPolicyAtStart: string,
  startupError: string,
  importDiagnostic: string
): Promise<ExportLogsResult> {
  let file: fileIo.File | undefined = undefined;
  try {
    const options = new picker.DocumentSaveOptions();
    const stamp: string = new Date().toISOString().replace(/[-:.]/g, '').slice(0, 15);
    options.newFileNames = [`ZheNS-${stamp}.txt`];
    options.fileSuffixChoices = ['文本日志|.txt'];
    const documentPicker = new picker.DocumentViewPicker(context);
    const uris: string[] = await documentPicker.save(options);
    if (uris.length === 0) {
      return { ok: false, cancelled: true, bytes: 0, message: '' };
    }
    file = await fileIo.open(uris[0], fileIo.OpenMode.WRITE_ONLY | fileIo.OpenMode.TRUNC);
    const header: string = buildDiagnosticHeader(versionName, executionPolicyAtStart, startupError, importDiagnostic);
    const bytes: number = await native.exportLogs(file.fd, header);
    return {
      ok: true,
      cancelled: false,
      bytes: bytes,
      message: `日志已导出（${Math.max(1, Math.ceil(bytes / 1024))} KB），可在所选位置查看。`
    };
  } catch (error) {
    const problem = error as BusinessError;
    return {
      ok: false,
      cancelled: false,
      bytes: 0,
      message: `导出失败：${problem.message || '未知错误'}`.slice(0, 180)
    };
  } finally {
    if (file !== undefined) {
      try {
        await fileIo.close(file);
      } catch (_closeError) {
        // 忽略关闭异常，避免覆盖已返回的导出状态
      }
    }
  }
}

// Wave 2 normalizers & wrappers.
function normalizeSettingKind(raw: string | undefined): SettingKind {
  if (raw === 'words' || raw === 'slider' || raw === 'number' ||
    raw === 'text' || raw === 'boxes' || raw === 'secret') {
    return raw;
  }
  return 'text';
}

function normalizeSettingCategory(raw: string | undefined): SettingBasicCategory {
  if (raw === 'general' || raw === 'graphics' || raw === 'controls' || raw === 'geek') {
    return raw;
  }
  return 'geek';
}

function normalizeNumberType(raw: string | undefined): SettingNumberType {
  if (raw === 'int' || raw === 'float') {
    return raw;
  }
  return '';
}

function normalizeStorageFolderKey(raw: string | undefined): StorageFolderKey {
  if (raw === 'recompiled' || raw === 'dumps' || raw === 'saves' || raw === 'cache' || raw === 'logs') {
    return raw;
  }
  return 'cache';
}

function normalizePictureMode(raw: string | undefined): UserPictureMode {
  return raw === 'file' ? 'file' : 'mii';
}

export function fetchSettingsSchema(scope: string): SettingsSchemaResult {
  try {
    const rawText: string = native.settingsSchema(scope);
    const parsed = JSON.parse(rawText) as RawSettingsSchemaJson;
    const sections: SettingSchemaSection[] = [];
    if (Array.isArray(parsed.sections)) {
      for (let i: number = 0; i < parsed.sections.length; i++) {
        const sec: RawSettingSchemaSectionJson = parsed.sections[i];
        const items: SettingSchemaItem[] = [];
        if (Array.isArray(sec.items)) {
          for (let j: number = 0; j < sec.items.length; j++) {
            const it: RawSettingSchemaItemJson = sec.items[j];
            const key: string = asString(it.key);
            if (key.length === 0) {
              continue;
            }
            const words: SettingWordOption[] = [];
            if (Array.isArray(it.words)) {
              for (let w: number = 0; w < it.words.length; w++) {
                const wo: RawSettingWordJson = it.words[w];
                words.push({
                  value: asString(wo.value),
                  label: asString(wo.label, asString(wo.value))
                });
              }
            }
            const boxes: SettingBoxOption[] = [];
            if (Array.isArray(it.boxes)) {
              for (let b: number = 0; b < it.boxes.length; b++) {
                const bo: RawSettingBoxJson = it.boxes[b];
                boxes.push({
                  value: asString(bo.value),
                  label: asString(bo.label, asString(bo.value)),
                  about: asString(bo.about)
                });
              }
            }
            items.push({
              key: key,
              section: asString(it.section, asString(sec.name)),
              page: asString(it.page),
              pageLabel: asString(it.pageLabel, asString(it.page)),
              label: asString(it.label, key),
              help: asString(it.help),
              kind: normalizeSettingKind(it.kind),
              basicCategory: normalizeSettingCategory(it.basicCategory),
              defaultValue: asString(it.defaultValue),
              defaultLabel: asString(it.defaultLabel, asString(it.defaultValue)),
              inheritedLabel: asString(it.inheritedLabel, asString(it.defaultLabel, asString(it.defaultValue))),
              words: words,
              numberType: normalizeNumberType(it.numberType),
              min: asNumber(it.min, 0),
              max: asNumber(it.max, 0),
              open: it.open === true,
              disabled: it.disabled === true,
              disabledReason: asString(it.disabledReason),
              boxes: boxes
            });
          }
        }
        sections.push({
          name: asString(sec.name),
          label: asString(sec.label, asString(sec.name)),
          items: items
        });
      }
    }
    return {
      ok: parsed.ok === true,
      scope: asString(parsed.scope, scope),
      isGame: parsed.isGame === true,
      sections: sections,
      message: asString(parsed.message)
    };
  } catch (error) {
    return {
      ok: false,
      scope: scope,
      isGame: scope !== 'global',
      sections: [],
      message: `读取设置架构失败：${formatError(error as Object)}`
    };
  }
}

export function fetchSettingsValues(scope: string): ReadSettingsResult {
  try {
    const rawText: string = native.readSettings(scope);
    const parsed = JSON.parse(rawText) as RawReadSettingsJson;
    const values: Record<string, SettingValueEntry> = {};
    const rawValues: Record<string, RawSettingValueJson> | undefined = parsed.values;
    if (rawValues !== undefined && rawValues !== null) {
      const keys: string[] = Object.keys(rawValues);
      for (let i: number = 0; i < keys.length; i++) {
        const k: string = keys[i];
        const entry: RawSettingValueJson | undefined = rawValues[k];
        if (entry !== undefined) {
          values[k] = {
            raw: asString(entry.raw),
            effectiveRaw: asString(entry.effectiveRaw),
            shown: asString(entry.shown),
            isDefault: entry.isDefault === true,
            inherited: entry.inherited === true
          };
        }
      }
    }
    return {
      ok: parsed.ok === true,
      scope: asString(parsed.scope, scope),
      changedCount: asNumber(parsed.changedCount, 0),
      values: values,
      message: asString(parsed.message)
    };
  } catch (error) {
    return {
      ok: false,
      scope: scope,
      changedCount: 0,
      values: {},
      message: `读取设置值失败：${formatError(error as Object)}`
    };
  }
}

export function updateSettingValue(scope: string, key: string, value: string | null): WriteSettingResult {
  try {
    const rawText: string = native.writeSetting(scope, key, value);
    const parsed = JSON.parse(rawText) as RawWriteSettingJson;
    return {
      ok: parsed.ok === true,
      key: asString(parsed.key, key),
      raw: asString(parsed.raw),
      effectiveRaw: asString(parsed.effectiveRaw),
      shown: asString(parsed.shown),
      isDefault: parsed.isDefault === true,
      changedCount: asNumber(parsed.changedCount, 0),
      needsRecompile: parsed.needsRecompile === true,
      recompileHint: asString(parsed.recompileHint, ''),
      reason: asString(parsed.reason),
      message: asString(parsed.message)
    };
  } catch (error) {
    return {
      ok: false,
      key: key,
      raw: '',
      effectiveRaw: '',
      shown: '',
      isDefault: false,
      changedCount: 0,
      needsRecompile: false,
      recompileHint: '',
      reason: 'error',
      message: `保存设置失败：${formatError(error as Object)}`
    };
  }
}

export function resetScopeSettings(scope: string): ResetSettingsResult {
  try {
    const rawText: string = native.resetSettings(scope);
    const parsed = JSON.parse(rawText) as RawResetSettingsJson;
    return {
      ok: parsed.ok === true,
      changedCount: asNumber(parsed.changedCount, 0),
      reason: asString(parsed.reason),
      message: asString(parsed.message)
    };
  } catch (error) {
    return {
      ok: false,
      changedCount: 0,
      reason: 'error',
      message: `重置设置失败：${formatError(error as Object)}`
    };
  }
}

function parseMaintenanceResult(rawText: string, fallbackError: string): MaintenanceActionResult {
  const parsed = JSON.parse(rawText) as RawMaintenanceActionJson;
  const items: MaintenanceActionItem[] = [];
  if (Array.isArray(parsed.items)) {
    for (let i: number = 0; i < parsed.items.length; i++) {
      const it: RawMaintenanceItemJson = parsed.items[i];
      items.push({
        ok: it.ok !== false,
        file: asString(it.file),
        what: asString(it.what)
      });
    }
  }
  const ok: boolean = parsed.ok === true;
  return {
    ok: ok,
    count: asNumber(parsed.count, items.length),
    done: asNumber(parsed.done, 0),
    items: items,
    reason: asString(parsed.reason),
    message: asString(parsed.message, ok ? '' : fallbackError)
  };
}

export async function runCleanOldSettings(
  includePerGame: boolean,
  previewOnly: boolean
): Promise<MaintenanceActionResult> {
  try {
    const rawText: string = await native.cleanOldSettings(includePerGame, previewOnly);
    return parseMaintenanceResult(rawText, '清理旧设置失败');
  } catch (error) {
    return {
      ok: false,
      count: 0,
      done: 0,
      items: [],
      reason: 'error',
      message: `清理旧设置失败：${formatError(error as Object)}`
    };
  }
}

export async function runMoveOldFiles(apply: boolean): Promise<MaintenanceActionResult> {
  try {
    const rawText: string = await native.moveOldFiles(apply);
    return parseMaintenanceResult(rawText, '迁移旧文件失败');
  } catch (error) {
    return {
      ok: false,
      count: 0,
      done: 0,
      items: [],
      reason: 'error',
      message: `迁移旧文件失败：${formatError(error as Object)}`
    };
  }
}

export async function fetchStorageDetails(): Promise<StorageDetailsResult> {
  try {
    const rawText: string = await native.storageDetails();
    const parsed = JSON.parse(rawText) as RawStorageDetailsJson;
    const folders: StorageFolderEntry[] = [];
    if (Array.isArray(parsed.folders)) {
      for (let i: number = 0; i < parsed.folders.length; i++) {
        const f: RawStorageFolderJson = parsed.folders[i];
        folders.push({
          key: normalizeStorageFolderKey(f.key),
          label: asString(f.label, asString(f.key)),
          path: asString(f.path),
          bytes: asNumber(f.bytes, 0)
        });
      }
    }
    const llvmCaches: LlvmCacheEntry[] = [];
    if (Array.isArray(parsed.llvmCaches)) {
      for (let i: number = 0; i < parsed.llvmCaches.length; i++) {
        const c: RawLlvmCacheJson = parsed.llvmCaches[i];
        llvmCaches.push({
          name: asString(c.name),
          path: asString(c.path),
          files: asNumber(c.files, 0),
          bytes: asNumber(c.bytes, 0)
        });
      }
    }
    return {
      ok: parsed.ok === true,
      root: asString(parsed.root),
      freeBytes: asNumber(parsed.freeBytes, 0),
      totalBytes: asNumber(parsed.totalBytes, 0),
      folders: folders,
      llvmCaches: llvmCaches,
      message: asString(parsed.message)
    };
  } catch (error) {
    return {
      ok: false,
      root: '',
      freeBytes: 0,
      totalBytes: 0,
      folders: [],
      llvmCaches: [],
      message: `读取存储详情失败：${formatError(error as Object)}`
    };
  }
}

export async function runCleanLlvmCaches(apply: boolean): Promise<CleanLlvmCachesResult> {
  try {
    const rawText: string = await native.cleanLlvmCaches(apply);
    const parsed = JSON.parse(rawText) as RawCleanLlvmCachesJson;
    const folders: CleanLlvmFolderEntry[] = [];
    if (Array.isArray(parsed.folders)) {
      for (let i: number = 0; i < parsed.folders.length; i++) {
        const f: RawCleanLlvmFolderJson = parsed.folders[i];
        folders.push({
          name: asString(f.name),
          files: asNumber(f.files, 0),
          bytes: asNumber(f.bytes, 0)
        });
      }
    }
    return {
      ok: parsed.ok === true,
      totalFiles: asNumber(parsed.totalFiles, 0),
      totalBytes: asNumber(parsed.totalBytes, 0),
      folders: folders,
      reason: asString(parsed.reason),
      message: asString(parsed.message)
    };
  } catch (error) {
    return {
      ok: false,
      totalFiles: 0,
      totalBytes: 0,
      folders: [],
      reason: 'error',
      message: `清理旧 LLVM 缓存失败：${formatError(error as Object)}`
    };
  }
}

export function fetchUsersList(): ListUsersResult {
  try {
    const rawText: string = native.listUsers();
    const parsed = JSON.parse(rawText) as RawListUsersJson;
    const miiNames: string[] = [];
    if (Array.isArray(parsed.miiNames)) {
      for (let i: number = 0; i < parsed.miiNames.length; i++) {
        if (typeof parsed.miiNames[i] === 'string') {
          miiNames.push(parsed.miiNames[i]);
        }
      }
    }
    const users: SwitchUserEntry[] = [];
    if (Array.isArray(parsed.users)) {
      for (let i: number = 0; i < parsed.users.length; i++) {
        const u: RawSwitchUserJson = parsed.users[i];
        const num: number = asNumber(u.number, i + 1);
        users.push({
          number: num,
          uid: asString(u.uid),
          nickname: asString(u.nickname, `用户 ${num}`),
          selected: u.selected === true,
          miiName: asString(u.miiName),
          pictureMode: normalizePictureMode(u.pictureMode),
          picturePath: asString(u.picturePath)
        });
      }
    }
    return {
      ok: parsed.ok === true,
      selectedNumber: asNumber(parsed.selectedNumber, 1),
      miiNames: miiNames,
      users: users,
      message: asString(parsed.message)
    };
  } catch (error) {
    return {
      ok: false,
      selectedNumber: 1,
      miiNames: [],
      users: [],
      message: `读取用户列表失败：${formatError(error as Object)}`
    };
  }
}

export function createSwitchUser(nickname: string): SimpleActionResult {
  try {
    return parseSimpleResult(native.createUser(nickname), '新建用户失败');
  } catch (error) {
    return { ok: false, reason: 'error', message: `新建用户失败：${formatError(error as Object)}` };
  }
}

export function renameSwitchUser(userNumber: number, nickname: string): SimpleActionResult {
  try {
    return parseSimpleResult(native.renameUser(userNumber, nickname), '修改昵称失败');
  } catch (error) {
    return { ok: false, reason: 'error', message: `修改昵称失败：${formatError(error as Object)}` };
  }
}

export function deleteSwitchUser(userNumber: number): SimpleActionResult {
  try {
    return parseSimpleResult(native.deleteUser(userNumber), '删除用户失败');
  } catch (error) {
    return { ok: false, reason: 'error', message: `删除用户失败：${formatError(error as Object)}` };
  }
}

export function selectSwitchUser(userNumber: number): SimpleActionResult {
  try {
    return parseSimpleResult(native.selectUser(userNumber), '切换用户失败');
  } catch (error) {
    return { ok: false, reason: 'error', message: `切换用户失败：${formatError(error as Object)}` };
  }
}

export function updateSwitchUserMii(
  userNumber: number,
  miiName: string,
  pictureMode: UserPictureMode
): SimpleActionResult {
  try {
    return parseSimpleResult(native.setUserMii(userNumber, miiName, pictureMode), '设置头像失败');
  } catch (error) {
    return { ok: false, reason: 'error', message: `设置头像失败：${formatError(error as Object)}` };
  }
}

export async function fetchSavesList(): Promise<ListSavesResult> {
  try {
    const rawText: string = await native.listSaves();
    const parsed = JSON.parse(rawText) as RawListSavesJson;
    const saves: GameSaveEntry[] = [];
    if (Array.isArray(parsed.saves)) {
      for (let i: number = 0; i < parsed.saves.length; i++) {
        const s: RawGameSaveJson = parsed.saves[i];
        const titleId: string = asString(s.titleId);
        saves.push({
          titleId: titleId,
          gameTitle: asString(s.gameTitle, titleId.length > 0 ? titleId : '未知游戏'),
          gamePath: asString(s.gamePath),
          folder: asString(s.folder),
          exists: s.exists !== false,
          bytes: asNumber(s.bytes, 0),
          icon: asString(s.icon)
        });
      }
    }
    return {
      ok: parsed.ok === true,
      userNumber: asNumber(parsed.userNumber, 1),
      userNickname: asString(parsed.userNickname),
      userUid: asString(parsed.userUid),
      saves: saves,
      message: asString(parsed.message)
    };
  } catch (error) {
    return {
      ok: false,
      userNumber: 1,
      userNickname: '',
      userUid: '',
      saves: [],
      message: `读取存档列表失败：${formatError(error as Object)}`
    };
  }
}

export async function submitPackNcaFiles(
  fds: number[],
  names: string[],
  format: NcaPackFormat,
  outputName: string
): Promise<PackNcaResult> {
  try {
    const rawText: string = await native.packNcaFiles(fds, names, format, outputName);
    const parsed = JSON.parse(rawText) as RawPackNcaJson;
    return {
      ok: parsed.ok === true,
      jobId: asNumber(parsed.jobId, 0),
      reason: asString(parsed.reason),
      message: asString(parsed.message)
    };
  } catch (error) {
    return {
      ok: false,
      jobId: 0,
      reason: 'error',
      message: `提交打包任务失败：${formatError(error as Object)}`
    };
  }
}

export interface DiagDeviceInfo {
  marketName: string;
  productModel: string;
  osFullName: string;
  sdkApiVersion: number;
  abiList: string;
}

export interface DiagCpuFeatures {
  asimd: boolean;
  crc32: boolean;
  lse: boolean;
  fp16: boolean;
  dotprod: boolean;
  jscvt: boolean;
  bf16: boolean;
  i8mm: boolean;
  sve: boolean;
}

export interface DiagCpuInfo {
  arch: string;
  coresOnline: number;
  pageSize: number;
  topologyReadable: boolean;
  primeCores: number;
  bigCores: number;
  midCores: number;
  littleCores: number;
  maxFreqKhz: number;
  qosSupported: boolean;
  features: DiagCpuFeatures;
}

export interface DiagExecutionInfo {
  allowWritableCodeMemory: boolean;
  allowExecutableFortMemory: boolean;
  allowUseJitfortInterface: boolean;
  codePublishOk: boolean;
  aotJitReady: boolean;
  interpreterAvailable: boolean;
  codePublishDetail: string;
  snapshot: string;
}

export interface DiagVulkanExtensions {
  swapchain: boolean;
  synchronization2: boolean;
  dynamicRendering: boolean;
  extendedDynamicState: boolean;
  extendedDynamicState2: boolean;
  maintenance4: boolean;
  formatFeatureFlags2: boolean;
  shaderDemoteToHelperInvocation: boolean;
  pipelineCreationFeedback: boolean;
  loadStoreOpNone: boolean;
  timelineSemaphore: boolean;
  pushDescriptor: boolean;
  descriptorIndexing: boolean;
  shaderObject: boolean;
}

export interface DiagVulkanTextureCompression {
  astcLdr: boolean;
  bc: boolean;
  etc2: boolean;
  formatBc1: boolean;
  formatBc2: boolean;
  formatBc3: boolean;
}

export interface DiagVulkanFeatures {
  geometryShader: boolean;
  depthClamp: boolean;
  pipelineCreationCacheControl: boolean;
  subgroupSize: number;
}

export interface DiagVulkanInfo {
  loaderAvailable: boolean;
  instanceApiVersion: string;
  ohosSurfaceSupported: boolean;
  deviceCount: number;
  deviceName: string;
  vendorId: number;
  deviceId: number;
  deviceType: string;
  apiVersion: string;
  apiMajor: number;
  apiMinor: number;
  apiPatch: number;
  driverVersion: number;
  driverVersionText: string;
  graphicsComputeQueues: number;
  timelineSemaphoreFeature: boolean;
  meetsVulkan13Core: boolean;
  renderReady: boolean;
  missingRequirements: string[];
  error: string;
  extensions: DiagVulkanExtensions;
  textureCompression: DiagVulkanTextureCompression;
  features: DiagVulkanFeatures;
}

export interface DiagFrameGenInfo {
  libraryLoaded: boolean;
  vkCreateContextSymbol: boolean;
  vkDispatchSymbol: boolean;
  coreSymbolsReady: boolean;
  querySupportedSymbol: boolean;
  aiVulkanSupported: boolean;
  gpuVulkanSupported: boolean;
  vulkanSupported: boolean;
  supportedModes: string;
  status: string;
  detail: string;
}

export interface DiagXEngineInfo {
  libraryLoaded: boolean;
  neuralUpscale: boolean;
  spatialUpscale: boolean;
  adaptiveVrs: boolean;
  supported: boolean;
  extensions: string[];
}

export interface DiagGameServiceInfo {
  libraryLoaded: boolean;
  initSymbol: boolean;
  sceneSymbol: boolean;
  thermalCallbackSymbol: boolean;
}

export interface DiagPeripheralsInfo {
  sensorLibraryLoaded: boolean;
  hasAccelerometer: boolean;
  hasGyroscope: boolean;
  gameControllerLibraryLoaded: boolean;
  displaySoloistLibraryLoaded: boolean;
}

export interface DeviceDiagnosticsPayload {
  ok: boolean;
  timestampMs: number;
  device: DiagDeviceInfo;
  cpu: DiagCpuInfo;
  execution: DiagExecutionInfo;
  vulkan: DiagVulkanInfo;
  frameGeneration: DiagFrameGenInfo;
  xengine: DiagXEngineInfo;
  gameService: DiagGameServiceInfo;
  peripherals: DiagPeripheralsInfo;
  rawJson: string;
  errorMessage: string;
}

interface RawDiagCpuFeaturesJson {
  asimd?: boolean;
  crc32?: boolean;
  lse?: boolean;
  fp16?: boolean;
  dotprod?: boolean;
  jscvt?: boolean;
  bf16?: boolean;
  i8mm?: boolean;
  sve?: boolean;
}

interface RawDiagCpuJson {
  arch?: string;
  coresOnline?: number;
  pageSize?: number;
  topologyReadable?: boolean;
  primeCores?: number;
  bigCores?: number;
  midCores?: number;
  littleCores?: number;
  maxFreqKhz?: number;
  qosSupported?: boolean;
  features?: RawDiagCpuFeaturesJson;
}

interface RawDiagExecutionJson {
  allowWritableCodeMemory?: boolean;
  allowExecutableFortMemory?: boolean;
  allowUseJitfortInterface?: boolean;
  codePublishOk?: boolean;
  aotJitReady?: boolean;
  interpreterAvailable?: boolean;
  codePublishDetail?: string;
  snapshot?: string;
}

interface RawDiagVulkanExtensionsJson {
  swapchain?: boolean;
  synchronization2?: boolean;
  dynamicRendering?: boolean;
  extendedDynamicState?: boolean;
  extendedDynamicState2?: boolean;
  maintenance4?: boolean;
  formatFeatureFlags2?: boolean;
  shaderDemoteToHelperInvocation?: boolean;
  pipelineCreationFeedback?: boolean;
  loadStoreOpNone?: boolean;
  timelineSemaphore?: boolean;
  pushDescriptor?: boolean;
  descriptorIndexing?: boolean;
  shaderObject?: boolean;
}

interface RawDiagVulkanTextureCompressionJson {
  astcLdr?: boolean;
  bc?: boolean;
  etc2?: boolean;
  formatBc1?: boolean;
  formatBc2?: boolean;
  formatBc3?: boolean;
}

interface RawDiagVulkanFeaturesJson {
  geometryShader?: boolean;
  depthClamp?: boolean;
  pipelineCreationCacheControl?: boolean;
  subgroupSize?: number;
}

interface RawDiagVulkanJson {
  loaderAvailable?: boolean;
  instanceApiVersion?: string;
  ohosSurfaceSupported?: boolean;
  deviceCount?: number;
  deviceName?: string;
  vendorId?: number;
  deviceId?: number;
  deviceType?: string;
  apiVersion?: string;
  apiMajor?: number;
  apiMinor?: number;
  apiPatch?: number;
  driverVersion?: number;
  driverVersionText?: string;
  graphicsComputeQueues?: number;
  timelineSemaphoreFeature?: boolean;
  meetsVulkan13Core?: boolean;
  renderReady?: boolean;
  missingRequirements?: string[];
  error?: string;
  extensions?: RawDiagVulkanExtensionsJson;
  textureCompression?: RawDiagVulkanTextureCompressionJson;
  features?: RawDiagVulkanFeaturesJson;
}

interface RawDiagFrameGenJson {
  libraryLoaded?: boolean;
  vkCreateContextSymbol?: boolean;
  vkDispatchSymbol?: boolean;
  coreSymbolsReady?: boolean;
  querySupportedSymbol?: boolean;
  aiVulkanSupported?: boolean;
  gpuVulkanSupported?: boolean;
  vulkanSupported?: boolean;
  supportedModes?: string;
  status?: string;
  detail?: string;
}

interface RawDiagXEngineJson {
  libraryLoaded?: boolean;
  neuralUpscale?: boolean;
  spatialUpscale?: boolean;
  adaptiveVrs?: boolean;
  supported?: boolean;
  extensions?: string[];
}

interface RawDiagGameServiceJson {
  libraryLoaded?: boolean;
  initSymbol?: boolean;
  sceneSymbol?: boolean;
  thermalCallbackSymbol?: boolean;
}

interface RawDiagPeripheralsJson {
  sensorLibraryLoaded?: boolean;
  hasAccelerometer?: boolean;
  hasGyroscope?: boolean;
  gameControllerLibraryLoaded?: boolean;
  displaySoloistLibraryLoaded?: boolean;
}

interface RawDeviceDiagnosticsJson {
  ok?: boolean;
  timestampMs?: number;
  cpu?: RawDiagCpuJson;
  execution?: RawDiagExecutionJson;
  vulkan?: RawDiagVulkanJson;
  frameGeneration?: RawDiagFrameGenJson;
  xengine?: RawDiagXEngineJson;
  gameService?: RawDiagGameServiceJson;
  peripherals?: RawDiagPeripheralsJson;
  message?: string;
}

function collectCurrentDeviceInfo(): DiagDeviceInfo {
  return {
    marketName: asString(deviceInfo.marketName),
    productModel: asString(deviceInfo.productModel),
    osFullName: asString(deviceInfo.osFullName),
    sdkApiVersion: asNumber(deviceInfo.sdkApiVersion, 0),
    abiList: asString(deviceInfo.abiList)
  };
}

export interface RenderAdmissionResult {
  checked: boolean;
  renderReady: boolean;
  deviceName: string;
  apiVersion: string;
  missingRequirements: string[];
  message: string;
}

interface RawRenderAdmissionJson {
  ok?: boolean;
  renderReady?: boolean;
  deviceName?: string;
  apiVersion?: string;
  missingRequirements?: string[];
  message?: string;
}

/** Read-only Vulkan 1.3 admission summary (no launch VkInstance kept). checked=false when the probe itself failed. */
export function checkRenderAdmission(): RenderAdmissionResult {
  try {
    const parsed = JSON.parse(native.checkRenderAdmission()) as RawRenderAdmissionJson;
    const missing: string[] = [];
    if (Array.isArray(parsed.missingRequirements)) {
      for (let i: number = 0; i < parsed.missingRequirements.length; i++) {
        const req: string = asString(parsed.missingRequirements[i]);
        if (req.length > 0) {
          missing.push(req);
        }
      }
    }
    return {
      checked: parsed.ok === true,
      renderReady: parsed.renderReady === true,
      deviceName: asString(parsed.deviceName),
      apiVersion: asString(parsed.apiVersion),
      missingRequirements: missing,
      message: asString(parsed.message)
    };
  } catch (_error) {
    return {
      checked: false,
      renderReady: false,
      deviceName: '',
      apiVersion: '',
      missingRequirements: [],
      message: ''
    };
  }
}

export function runDeviceDiagnostics(): DeviceDiagnosticsPayload {
  const dev: DiagDeviceInfo = collectCurrentDeviceInfo();
  try {
    const rawText: string = native.runDeviceDiagnostics();
    const parsed = JSON.parse(rawText) as RawDeviceDiagnosticsJson;
    const cpu = parsed.cpu;
    const feat = cpu !== undefined ? cpu.features : undefined;
    const exec = parsed.execution;
    const vk = parsed.vulkan;
    const vkExt = vk !== undefined ? vk.extensions : undefined;
    const vkTc = vk !== undefined ? vk.textureCompression : undefined;
    const vkFeat = vk !== undefined ? vk.features : undefined;
    const fg = parsed.frameGeneration;
    const xeg = parsed.xengine;
    const gs = parsed.gameService;
    const peri = parsed.peripherals;

    const missingReqs: string[] = [];
    if (vk !== undefined && Array.isArray(vk.missingRequirements)) {
      for (let i: number = 0; i < vk.missingRequirements.length; i++) {
        const req: string = asString(vk.missingRequirements[i]);
        if (req.length > 0) {
          missingReqs.push(req);
        }
      }
    }

    const xegExts: string[] = [];
    if (xeg !== undefined && Array.isArray(xeg.extensions)) {
      for (let i: number = 0; i < xeg.extensions.length; i++) {
        const s: string = asString(xeg.extensions[i]);
        if (s.length > 0) {
          xegExts.push(s);
        }
      }
    }

    const codePublishOk: boolean = exec !== undefined && exec.codePublishOk === true;
    const aotJitReady: boolean = exec !== undefined
      ? (exec.aotJitReady !== undefined ? exec.aotJitReady === true : codePublishOk)
      : false;
    const interpreterAvailable: boolean = exec !== undefined && exec.interpreterAvailable !== undefined
      ? exec.interpreterAvailable === true
      : true;
    const aiVkSupported: boolean = fg !== undefined && fg.aiVulkanSupported !== undefined
      ? fg.aiVulkanSupported === true
      : false;

    return {
      ok: parsed.ok === true,
      timestampMs: asNumber(parsed.timestampMs, Date.now()),
      device: dev,
      cpu: {
        arch: asString(cpu !== undefined ? cpu.arch : undefined, 'arm64'),
        coresOnline: asNumber(cpu !== undefined ? cpu.coresOnline : undefined, 0),
        pageSize: asNumber(cpu !== undefined ? cpu.pageSize : undefined, 4096),
        topologyReadable: cpu !== undefined && cpu.topologyReadable === true,
        primeCores: asNumber(cpu !== undefined ? cpu.primeCores : undefined, 0),
        bigCores: asNumber(cpu !== undefined ? cpu.bigCores : undefined, 0),
        midCores: asNumber(cpu !== undefined ? cpu.midCores : undefined, 0),
        littleCores: asNumber(cpu !== undefined ? cpu.littleCores : undefined, 0),
        maxFreqKhz: asNumber(cpu !== undefined ? cpu.maxFreqKhz : undefined, 0),
        qosSupported: cpu !== undefined && cpu.qosSupported === true,
        features: {
          asimd: feat !== undefined && feat.asimd === true,
          crc32: feat !== undefined && feat.crc32 === true,
          lse: feat !== undefined && feat.lse === true,
          fp16: feat !== undefined && feat.fp16 === true,
          dotprod: feat !== undefined && feat.dotprod === true,
          jscvt: feat !== undefined && feat.jscvt === true,
          bf16: feat !== undefined && feat.bf16 === true,
          i8mm: feat !== undefined && feat.i8mm === true,
          sve: feat !== undefined && feat.sve === true
        }
      },
      execution: {
        allowWritableCodeMemory: exec !== undefined && exec.allowWritableCodeMemory === true,
        allowExecutableFortMemory: exec !== undefined && exec.allowExecutableFortMemory === true,
        allowUseJitfortInterface: exec !== undefined && exec.allowUseJitfortInterface === true,
        codePublishOk: codePublishOk,
        aotJitReady: aotJitReady,
        interpreterAvailable: interpreterAvailable,
        codePublishDetail: asString(exec !== undefined ? exec.codePublishDetail : undefined),
        snapshot: asString(exec !== undefined ? exec.snapshot : undefined)
      },
      vulkan: {
        loaderAvailable: vk !== undefined && vk.loaderAvailable === true,
        instanceApiVersion: asString(vk !== undefined ? vk.instanceApiVersion : undefined),
        ohosSurfaceSupported: vk !== undefined && vk.ohosSurfaceSupported === true,
        deviceCount: asNumber(vk !== undefined ? vk.deviceCount : undefined, 0),
        deviceName: asString(vk !== undefined ? vk.deviceName : undefined),
        vendorId: asNumber(vk !== undefined ? vk.vendorId : undefined, 0),
        deviceId: asNumber(vk !== undefined ? vk.deviceId : undefined, 0),
        deviceType: asString(vk !== undefined ? vk.deviceType : undefined, 'other'),
        apiVersion: asString(vk !== undefined ? vk.apiVersion : undefined),
        apiMajor: asNumber(vk !== undefined ? vk.apiMajor : undefined, 0),
        apiMinor: asNumber(vk !== undefined ? vk.apiMinor : undefined, 0),
        apiPatch: asNumber(vk !== undefined ? vk.apiPatch : undefined, 0),
        driverVersion: asNumber(vk !== undefined ? vk.driverVersion : undefined, 0),
        driverVersionText: asString(vk !== undefined ? vk.driverVersionText : undefined),
        graphicsComputeQueues: asNumber(vk !== undefined ? vk.graphicsComputeQueues : undefined, 0),
        timelineSemaphoreFeature: vk !== undefined && vk.timelineSemaphoreFeature === true,
        meetsVulkan13Core: vk !== undefined && vk.meetsVulkan13Core === true,
        renderReady: vk !== undefined && vk.renderReady === true,
        missingRequirements: missingReqs,
        error: asString(vk !== undefined ? vk.error : undefined),
        extensions: {
          swapchain: vkExt !== undefined && vkExt.swapchain === true,
          synchronization2: vkExt !== undefined && vkExt.synchronization2 === true,
          dynamicRendering: vkExt !== undefined && vkExt.dynamicRendering === true,
          extendedDynamicState: vkExt !== undefined && vkExt.extendedDynamicState === true,
          extendedDynamicState2: vkExt !== undefined && vkExt.extendedDynamicState2 === true,
          maintenance4: vkExt !== undefined && vkExt.maintenance4 === true,
          formatFeatureFlags2: vkExt !== undefined && vkExt.formatFeatureFlags2 === true,
          shaderDemoteToHelperInvocation: vkExt !== undefined && vkExt.shaderDemoteToHelperInvocation === true,
          pipelineCreationFeedback: vkExt !== undefined && vkExt.pipelineCreationFeedback === true,
          loadStoreOpNone: vkExt !== undefined && vkExt.loadStoreOpNone === true,
          timelineSemaphore: vkExt !== undefined && vkExt.timelineSemaphore === true,
          pushDescriptor: vkExt !== undefined && vkExt.pushDescriptor === true,
          descriptorIndexing: vkExt !== undefined && vkExt.descriptorIndexing === true,
          shaderObject: vkExt !== undefined && vkExt.shaderObject === true
        },
        textureCompression: {
          astcLdr: vkTc !== undefined && vkTc.astcLdr === true,
          bc: vkTc !== undefined && vkTc.bc === true,
          etc2: vkTc !== undefined && vkTc.etc2 === true,
          formatBc1: vkTc !== undefined && vkTc.formatBc1 === true,
          formatBc2: vkTc !== undefined && vkTc.formatBc2 === true,
          formatBc3: vkTc !== undefined && vkTc.formatBc3 === true
        },
        features: {
          geometryShader: vkFeat !== undefined && vkFeat.geometryShader === true,
          depthClamp: vkFeat !== undefined && vkFeat.depthClamp === true,
          pipelineCreationCacheControl: vkFeat !== undefined && vkFeat.pipelineCreationCacheControl === true,
          subgroupSize: asNumber(vkFeat !== undefined ? vkFeat.subgroupSize : undefined, 0)
        }
      },
      frameGeneration: {
        libraryLoaded: fg !== undefined && fg.libraryLoaded === true,
        vkCreateContextSymbol: fg !== undefined && fg.vkCreateContextSymbol === true,
        vkDispatchSymbol: fg !== undefined && fg.vkDispatchSymbol === true,
        coreSymbolsReady: fg !== undefined && fg.coreSymbolsReady === true,
        querySupportedSymbol: fg !== undefined && fg.querySupportedSymbol === true,
        aiVulkanSupported: aiVkSupported,
        gpuVulkanSupported: fg !== undefined && fg.gpuVulkanSupported === true,
        vulkanSupported: aiVkSupported,
        supportedModes: asString(fg !== undefined ? fg.supportedModes : undefined),
        status: asString(fg !== undefined ? fg.status : undefined, 'unavailable'),
        detail: asString(fg !== undefined ? fg.detail : undefined)
      },
      xengine: {
        libraryLoaded: xeg !== undefined && xeg.libraryLoaded === true,
        neuralUpscale: xeg !== undefined && xeg.neuralUpscale === true,
        spatialUpscale: xeg !== undefined && xeg.spatialUpscale === true,
        adaptiveVrs: xeg !== undefined && xeg.adaptiveVrs === true,
        supported: xeg !== undefined && xeg.supported === true,
        extensions: xegExts
      },
      gameService: {
        libraryLoaded: gs !== undefined && gs.libraryLoaded === true,
        initSymbol: gs !== undefined && gs.initSymbol === true,
        sceneSymbol: gs !== undefined && gs.sceneSymbol === true,
        thermalCallbackSymbol: gs !== undefined && gs.thermalCallbackSymbol === true
      },
      peripherals: {
        sensorLibraryLoaded: peri !== undefined && peri.sensorLibraryLoaded === true,
        hasAccelerometer: peri !== undefined && peri.hasAccelerometer === true,
        hasGyroscope: peri !== undefined && peri.hasGyroscope === true,
        gameControllerLibraryLoaded: peri !== undefined && peri.gameControllerLibraryLoaded === true,
        displaySoloistLibraryLoaded: peri !== undefined && peri.displaySoloistLibraryLoaded === true
      },
      rawJson: rawText,
      errorMessage: asString(parsed.message)
    };
  } catch (error) {
    return {
      ok: false,
      timestampMs: Date.now(),
      device: dev,
      cpu: {
        arch: 'arm64',
        coresOnline: 0,
        pageSize: 4096,
        topologyReadable: false,
        primeCores: 0,
        bigCores: 0,
        midCores: 0,
        littleCores: 0,
        maxFreqKhz: 0,
        qosSupported: false,
        features: {
          asimd: false,
          crc32: false,
          lse: false,
          fp16: false,
          dotprod: false,
          jscvt: false,
          bf16: false,
          i8mm: false,
          sve: false
        }
      },
      execution: {
        allowWritableCodeMemory: false,
        allowExecutableFortMemory: false,
        allowUseJitfortInterface: false,
        codePublishOk: false,
        aotJitReady: false,
        interpreterAvailable: false,
        codePublishDetail: '',
        snapshot: ''
      },
      vulkan: {
        loaderAvailable: false,
        instanceApiVersion: '',
        ohosSurfaceSupported: false,
        deviceCount: 0,
        deviceName: '',
        vendorId: 0,
        deviceId: 0,
        deviceType: 'other',
        apiVersion: '',
        apiMajor: 0,
        apiMinor: 0,
        apiPatch: 0,
        driverVersion: 0,
        driverVersionText: '',
        graphicsComputeQueues: 0,
        timelineSemaphoreFeature: false,
        meetsVulkan13Core: false,
        renderReady: false,
        missingRequirements: [],
        error: '',
        extensions: {
          swapchain: false,
          synchronization2: false,
          dynamicRendering: false,
          extendedDynamicState: false,
          extendedDynamicState2: false,
          maintenance4: false,
          formatFeatureFlags2: false,
          shaderDemoteToHelperInvocation: false,
          pipelineCreationFeedback: false,
          loadStoreOpNone: false,
          timelineSemaphore: false,
          pushDescriptor: false,
          descriptorIndexing: false,
          shaderObject: false
        },
        textureCompression: {
          astcLdr: false,
          bc: false,
          etc2: false,
          formatBc1: false,
          formatBc2: false,
          formatBc3: false
        },
        features: {
          geometryShader: false,
          depthClamp: false,
          pipelineCreationCacheControl: false,
          subgroupSize: 0
        }
      },
      frameGeneration: {
        libraryLoaded: false,
        vkCreateContextSymbol: false,
        vkDispatchSymbol: false,
        coreSymbolsReady: false,
        querySupportedSymbol: false,
        aiVulkanSupported: false,
        gpuVulkanSupported: false,
        vulkanSupported: false,
        supportedModes: '',
        status: 'unavailable',
        detail: ''
      },
      xengine: {
        libraryLoaded: false,
        neuralUpscale: false,
        spatialUpscale: false,
        adaptiveVrs: false,
        supported: false,
        extensions: []
      },
      gameService: {
        libraryLoaded: false,
        initSymbol: false,
        sceneSymbol: false,
        thermalCallbackSymbol: false
      },
      peripherals: {
        sensorLibraryLoaded: false,
        hasAccelerometer: false,
        hasGyroscope: false,
        gameControllerLibraryLoaded: false,
        displaySoloistLibraryLoaded: false
      },
      rawJson: '',
      errorMessage: `运行设备诊断失败：${formatError(error as Object)}`
    };
  }
}

export function setDisplayRotation(rotation: number): void {
  try {
    if (typeof native.setDisplayRotation === 'function') {
      native.setDisplayRotation(rotation);
    }
  } catch (_error) {
    // 忽略旋转同步异常
  }
}
// ============================================================================
// Modern HarmonyOS UI 100% Parity & Pixel UI Purge Runtime / Control Wrappers
// ============================================================================

export type RuntimeGeekActionKind =
  'status' | 'tasRecord' | 'tasReplay' | 'tasStop' | 'threadDump' | 'renderDocCapture';

export type VpadEditAction =
  'state' | 'enter' | 'exit' | 'select' | 'stepSize' | 'setSize' | 'setShown' | 'setSnap' | 'reset';

export interface GameTvModeResult {
  ok: boolean;
  running: boolean;
  choice: number;
  tvMode: number;
  label: string;
  error: string;
}

export interface StepGameEffectResult {
  ok: boolean;
  value: string;
}

export interface GameRuntimeGeekResult {
  ok: boolean;
  recordingSlot: number;
  replayingSlot: number;
  renderDocAvailable: boolean;
  message: string;
}

export interface RuntimeHudSnapshot {
  ok: boolean;
  running: boolean;
  statsEnabled: boolean;
  statsCorner: string;
  showcaseEnabled: boolean;
  showcaseCorner: string;
  fps: number;
  frameMs: number;
  cpuPercent: number;
  rssMiB: number;
  gpuMiB: number;
  guestMiB: number;
  buttonsLo: number;
  buttonsHi: number;
  lx: number;
  ly: number;
  rx: number;
  ry: number;
}

export interface VpadControlItem {
  index: number;
  id: string;
  name: string;
  x: number;
  y: number;
  size: number;
  shown: boolean;
  available: boolean;
}

export interface VpadEditStateResult {
  ok: boolean;
  active: boolean;
  selected: number;
  selectedName: string;
  selectedSize: number;
  snapToGrid: boolean;
  controls: VpadControlItem[];
}

export interface VpadLayoutWriteItem {
  id: string;
  x: number;
  y: number;
  size: number;
  shown: boolean;
}

export interface VpadLayoutWritePayload {
  snapToGrid: boolean;
  scale: number;
  opacity: number;
  controls: VpadLayoutWriteItem[];
}

export interface VpadLayoutConfigResult {
  ok: boolean;
  scope: string;
  snapToGrid: boolean;
  scale: number;
  opacity: number;
  controls: VpadControlItem[];
  message: string;
}

export interface ConnectedGamepadEntry {
  index: number;
  id: number;
  guid: string;
  deviceKey: string;
  name: string;
  playerSlot: number;
  symmetric: boolean;
  labels: number[];
}

export interface ListConnectedGamepadsResult {
  ok: boolean;
  gamepads: ConnectedGamepadEntry[];
}

export interface GamepadMappingPressResult {
  ok: boolean;
  listening: boolean;
  pressedControl: number;
  controlKey: string;
  controlLabel: string;
}

interface RawGameTvModeJson {
  ok?: boolean;
  running?: boolean;
  choice?: number;
  tvMode?: number;
  label?: string;
  error?: string;
}

interface RawStepEffectJson {
  ok?: boolean;
  value?: string;
}

interface RawRuntimeGeekJson {
  ok?: boolean;
  recordingSlot?: number;
  replayingSlot?: number;
  renderDocAvailable?: boolean;
  message?: string;
}

interface RawRuntimeHudJson {
  ok?: boolean;
  running?: boolean;
  statsEnabled?: boolean;
  statsCorner?: string;
  showcaseEnabled?: boolean;
  showcaseCorner?: string;
  fps?: number;
  frameMs?: number;
  cpuPercent?: number;
  rssMiB?: number;
  gpuMiB?: number;
  guestMiB?: number;
  buttonsLo?: number;
  buttonsHi?: number;
  lx?: number;
  ly?: number;
  rx?: number;
  ry?: number;
}

interface RawVpadControlJson {
  index?: number;
  id?: string;
  name?: string;
  x?: number;
  y?: number;
  size?: number;
  shown?: boolean;
  available?: boolean;
}

interface RawVpadEditStateJson {
  ok?: boolean;
  active?: boolean;
  selected?: number;
  selectedName?: string;
  selectedSize?: number;
  snapToGrid?: boolean;
  controls?: RawVpadControlJson[];
}

interface RawVpadLayoutConfigJson {
  ok?: boolean;
  scope?: string;
  snapToGrid?: boolean;
  scale?: number;
  opacity?: number;
  controls?: RawVpadControlJson[];
  message?: string;
}

interface RawConnectedGamepadJson {
  index?: number;
  id?: number;
  guid?: string;
  deviceKey?: string;
  name?: string;
  playerSlot?: number;
  symmetric?: boolean;
  labels?: number[];
}

interface RawListConnectedGamepadsJson {
  ok?: boolean;
  gamepads?: RawConnectedGamepadJson[];
}

interface RawGamepadMappingPressJson {
  ok?: boolean;
  listening?: boolean;
  pressedControl?: number;
  controlKey?: string;
  controlLabel?: string;
}

function parseVpadControlsArray(rawArr: RawVpadControlJson[] | undefined): VpadControlItem[] {
  const controls: VpadControlItem[] = [];
  if (!Array.isArray(rawArr)) {
    return controls;
  }
  for (let i: number = 0; i < rawArr.length; i++) {
    const item: RawVpadControlJson = rawArr[i];
    const id: string = asString(item.id);
    if (id.length === 0) {
      continue;
    }
    controls.push({
      index: asNumber(item.index, i),
      id: id,
      name: asString(item.name, id),
      x: asNumber(item.x, 0.5),
      y: asNumber(item.y, 0.5),
      size: asNumber(item.size, 100),
      shown: item.shown !== false,
      available: item.available !== false
    });
  }
  return controls;
}

export function queryGameTvMode(): GameTvModeResult {
  try {
    const rawText: string = native.getGameTvMode();
    const parsed = JSON.parse(rawText) as RawGameTvModeJson;
    return {
      ok: parsed.ok === true,
      running: parsed.running === true,
      choice: asNumber(parsed.choice, 0),
      tvMode: asNumber(parsed.tvMode, 0),
      label: asString(parsed.label),
      error: asString(parsed.error)
    };
  } catch (error) {
    return {
      ok: false,
      running: false,
      choice: 0,
      tvMode: 0,
      label: '',
      error: formatError(error as Object)
    };
  }
}

export function applyGameTvMode(choice: number): GameTvModeResult {
  try {
    const rawText: string = native.setGameTvMode(choice);
    const parsed = JSON.parse(rawText) as RawGameTvModeJson;
    return {
      ok: parsed.ok === true,
      running: parsed.running !== false,
      choice: asNumber(parsed.choice, choice),
      tvMode: asNumber(parsed.tvMode, 0),
      label: asString(parsed.label),
      error: asString(parsed.error)
    };
  } catch (error) {
    return {
      ok: false,
      running: false,
      choice: choice,
      tvMode: 0,
      label: '',
      error: formatError(error as Object)
    };
  }
}

export function requestGameScreenshot(): boolean {
  try {
    return native.requestGameScreenshot();
  } catch (_error) {
    return false;
  }
}

export function stepGameEffect(antiAliasing: boolean): StepGameEffectResult {
  try {
    const rawText: string = native.stepGameEffect(antiAliasing);
    const parsed = JSON.parse(rawText) as RawStepEffectJson;
    return {
      ok: parsed.ok === true,
      value: asString(parsed.value)
    };
  } catch (_error) {
    return { ok: false, value: '' };
  }
}

export function runGameRuntimeGeekAction(
  action: RuntimeGeekActionKind,
  slot: number = 1
): GameRuntimeGeekResult {
  try {
    const rawText: string = native.gameRuntimeGeekAction(action, slot);
    const parsed = JSON.parse(rawText) as RawRuntimeGeekJson;
    return {
      ok: parsed.ok === true,
      recordingSlot: asNumber(parsed.recordingSlot, 0),
      replayingSlot: asNumber(parsed.replayingSlot, 0),
      renderDocAvailable: parsed.renderDocAvailable === true,
      message: asString(parsed.message)
    };
  } catch (error) {
    return {
      ok: false,
      recordingSlot: 0,
      replayingSlot: 0,
      renderDocAvailable: false,
      message: formatError(error as Object)
    };
  }
}

export function pollRuntimeHudSnapshot(): RuntimeHudSnapshot {
  try {
    const rawText: string = native.pollRuntimeHudSnapshot();
    const parsed = JSON.parse(rawText) as RawRuntimeHudJson;
    return {
      ok: parsed.ok === true,
      running: parsed.running === true,
      statsEnabled: parsed.statsEnabled === true,
      statsCorner: asString(parsed.statsCorner, 'tl'),
      showcaseEnabled: parsed.showcaseEnabled === true,
      showcaseCorner: asString(parsed.showcaseCorner, 'tr'),
      fps: asNumber(parsed.fps, 0),
      frameMs: asNumber(parsed.frameMs, 0),
      cpuPercent: asNumber(parsed.cpuPercent, 0),
      rssMiB: asNumber(parsed.rssMiB, 0),
      gpuMiB: asNumber(parsed.gpuMiB, 0),
      guestMiB: asNumber(parsed.guestMiB, 0),
      buttonsLo: asNumber(parsed.buttonsLo, 0),
      buttonsHi: asNumber(parsed.buttonsHi, 0),
      lx: asNumber(parsed.lx, 0),
      ly: asNumber(parsed.ly, 0),
      rx: asNumber(parsed.rx, 0),
      ry: asNumber(parsed.ry, 0)
    };
  } catch (_error) {
    return {
      ok: false,
      running: false,
      statsEnabled: false,
      statsCorner: 'tl',
      showcaseEnabled: false,
      showcaseCorner: 'tr',
      fps: 0,
      frameMs: 0,
      cpuPercent: 0,
      rssMiB: 0,
      gpuMiB: 0,
      guestMiB: 0,
      buttonsLo: 0,
      buttonsHi: 0,
      lx: 0,
      ly: 0,
      rx: 0,
      ry: 0
    };
  }
}

export function controlVpadLiveEdit(
  action: VpadEditAction,
  controlIndex: number = -1,
  value: number = 0
): VpadEditStateResult {
  try {
    const rawText: string = native.vpadEditControl(action, controlIndex, value);
    const parsed = JSON.parse(rawText) as RawVpadEditStateJson;
    return {
      ok: parsed.ok === true,
      active: parsed.active === true,
      selected: asNumber(parsed.selected, -1),
      selectedName: asString(parsed.selectedName),
      selectedSize: asNumber(parsed.selectedSize, 100),
      snapToGrid: parsed.snapToGrid === true,
      controls: parseVpadControlsArray(parsed.controls)
    };
  } catch (_error) {
    return {
      ok: false,
      active: false,
      selected: -1,
      selectedName: '',
      selectedSize: 100,
      snapToGrid: false,
      controls: []
    };
  }
}

function parseVpadLayoutConfigJson(rawText: string, fallbackScope: string): VpadLayoutConfigResult {
  const parsed = JSON.parse(rawText) as RawVpadLayoutConfigJson;
  return {
    ok: parsed.ok === true,
    scope: asString(parsed.scope, fallbackScope),
    snapToGrid: parsed.snapToGrid === true,
    scale: asNumber(parsed.scale, 50),
    opacity: asNumber(parsed.opacity, 50),
    controls: parseVpadControlsArray(parsed.controls),
    message: asString(parsed.message)
  };
}

export function readVpadLayoutConfig(scope: string): VpadLayoutConfigResult {
  try {
    return parseVpadLayoutConfigJson(native.vpadLayoutConfig(scope, 'read'), scope);
  } catch (error) {
    return {
      ok: false,
      scope: scope,
      snapToGrid: false,
      scale: 50,
      opacity: 50,
      controls: [],
      message: `读取虚拟按键布局失败：${formatError(error as Object)}`
    };
  }
}

export function writeVpadLayoutConfig(
  scope: string,
  payload: VpadLayoutWritePayload
): VpadLayoutConfigResult {
  try {
    return parseVpadLayoutConfigJson(
      native.vpadLayoutConfig(scope, 'write', JSON.stringify(payload)),
      scope
    );
  } catch (error) {
    return {
      ok: false,
      scope: scope,
      snapToGrid: payload.snapToGrid,
      scale: payload.scale,
      opacity: payload.opacity,
      controls: [],
      message: `保存虚拟按键布局失败：${formatError(error as Object)}`
    };
  }
}

export function resetVpadLayoutConfig(scope: string): VpadLayoutConfigResult {
  try {
    return parseVpadLayoutConfigJson(native.vpadLayoutConfig(scope, 'reset'), scope);
  } catch (error) {
    return {
      ok: false,
      scope: scope,
      snapToGrid: false,
      scale: 50,
      opacity: 50,
      controls: [],
      message: `重置虚拟按键布局失败：${formatError(error as Object)}`
    };
  }
}

export function fetchConnectedGamepads(): ListConnectedGamepadsResult {
  try {
    const rawText: string = native.listConnectedGamepads();
    const parsed = JSON.parse(rawText) as RawListConnectedGamepadsJson;
    const gamepads: ConnectedGamepadEntry[] = [];
    if (Array.isArray(parsed.gamepads)) {
      for (let i: number = 0; i < parsed.gamepads.length; i++) {
        const g: RawConnectedGamepadJson = parsed.gamepads[i];
        const labels: number[] = [];
        if (Array.isArray(g.labels)) {
          for (let j: number = 0; j < g.labels.length; j++) {
            labels.push(asNumber(g.labels[j], 0));
          }
        }
        gamepads.push({
          index: asNumber(g.index, i),
          id: asNumber(g.id, 0),
          guid: asString(g.guid),
          deviceKey: asString(g.deviceKey, asString(g.guid)),
          name: asString(g.name, '控制器'),
          playerSlot: asNumber(g.playerSlot, -1),
          symmetric: g.symmetric === true,
          labels: labels
        });
      }
    }
    return {
      ok: parsed.ok === true,
      gamepads: gamepads
    };
  } catch (_error) {
    return { ok: false, gamepads: [] };
  }
}

function parseGamepadPressResult(rawText: string): GamepadMappingPressResult {
  const parsed = JSON.parse(rawText) as RawGamepadMappingPressJson;
  return {
    ok: parsed.ok === true,
    listening: parsed.listening === true,
    pressedControl: asNumber(parsed.pressedControl, -1),
    controlKey: asString(parsed.controlKey),
    controlLabel: asString(parsed.controlLabel)
  };
}

export function startGamepadMappingListen(deviceIndex: number = -1): GamepadMappingPressResult {
  try {
    return parseGamepadPressResult(
      deviceIndex >= 0
        ? native.pollGamepadMappingPress('start', deviceIndex)
        : native.pollGamepadMappingPress('start')
    );
  } catch (_error) {
    return { ok: false, listening: false, pressedControl: -1, controlKey: '', controlLabel: '' };
  }
}

export function pollGamepadMappingListen(): GamepadMappingPressResult {
  try {
    return parseGamepadPressResult(native.pollGamepadMappingPress('poll'));
  } catch (_error) {
    return { ok: false, listening: false, pressedControl: -1, controlKey: '', controlLabel: '' };
  }
}

export function stopGamepadMappingListen(): GamepadMappingPressResult {
  try {
    return parseGamepadPressResult(native.pollGamepadMappingPress('stop'));
  } catch (_error) {
    return { ok: false, listening: false, pressedControl: -1, controlKey: '', controlLabel: '' };
  }
}

export function submitSwkbdResult(ticket: number, cancelled: boolean, text: string): boolean {
  try {
    return native.submitSwkbdResult(ticket, cancelled, text);
  } catch (_error) {
    return false;
  }
}

export function resolveControllerApplet(ticket: number, cancelled: boolean): boolean {
  try {
    return native.resolveControllerApplet(ticket, cancelled);
  } catch (_error) {
    return false;
  }
}
