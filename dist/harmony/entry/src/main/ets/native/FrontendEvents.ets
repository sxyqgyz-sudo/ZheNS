// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
import { APP_STORAGE_NATIVE_READY_KEY } from '../services/PreferencesStore';
import {
  emptyJobsSnapshot,
  JobsSnapshot,
  parseJobsSnapshotObject,
  queryJobsSnapshot,
  RawJobsSnapshotJson,
  registerNativeFrontendEvent
} from './NativeBridge';

export type LibraryChangedReason = 'jobDone' | 'iconReady' | 'import' | 'libraryEdit' | 'unknown';
export type RuntimeUiAction = 'toggleDrawer' | 'vpadEditEnded';

export interface ImportProgressEvent {
  kind: string;
  fileName: string;
  stage: string;
  copiedBytes: number;
  totalBytes: number;
  percent: number;
  done: boolean;
}

export interface RuntimeToastEvent {
  category: string;
  message: string;
}

export interface RuntimeLoadingEvent {
  phase: string;
  active: boolean;
  title: string;
  detail: string;
  value: number;
  total: number;
}

export interface RuntimeFatalEvent {
  title: string;
  message: string;
  logPath: string;
}

export interface SwkbdRequestEvent {
  active: boolean;
  ticket: number;
  header: string;
  sub: string;
  guide: string;
  okLabel: string;
  initialText: string;
  minLen: number;
  maxLen: number;
  password: boolean;
  numbers: boolean;
}

export interface ControllerAppletRequestEvent {
  active: boolean;
  ticket: number;
  head: string;
  each: string;
  lost: string;
  minPlayers: number;
  maxPlayers: number;
  connectedCount: number;
}

export interface FrontendEventListener {
  onJobsChanged?: (snapshot: JobsSnapshot) => void;
  onLibraryChanged?: (reason: LibraryChangedReason) => void;
  onJobLog?: (jobId: number, chunk: string) => void;
  onGameExited?: (exitCode: number, nextProgram: string, nextProgramIndex: number) => void;
  onImportProgress?: (progress: ImportProgressEvent) => void;
  onRuntimeUi?: (action: RuntimeUiAction) => void;
  onRuntimeToast?: (toast: RuntimeToastEvent) => void;
  onRuntimeLoading?: (loading: RuntimeLoadingEvent) => void;
  onRuntimeFatal?: (fatal: RuntimeFatalEvent) => void;
  onSwkbdRequest?: (req: SwkbdRequestEvent) => void;
  onControllerAppletRequest?: (req: ControllerAppletRequestEvent) => void;
  onHapticTick?: () => void;
}

interface RawFrontendEvent {
  type?: string;
  snapshot?: RawJobsSnapshotJson;
  reason?: string;
  jobId?: number;
  chunk?: string;
  exitCode?: number;
  nextProgram?: string;
  nextProgramIndex?: number;
  kind?: string;
  fileName?: string;
  stage?: string;
  copiedBytes?: number;
  totalBytes?: number;
  percent?: number;
  done?: boolean;
  action?: string;
  category?: string;
  message?: string;
  phase?: string;
  active?: boolean;
  title?: string;
  detail?: string;
  value?: number;
  total?: number;
  logPath?: string;
  ticket?: number;
  header?: string;
  sub?: string;
  guide?: string;
  okLabel?: string;
  initialText?: string;
  minLen?: number;
  maxLen?: number;
  password?: boolean;
  numbers?: boolean;
  head?: string;
  each?: string;
  lost?: string;
  minPlayers?: number;
  maxPlayers?: number;
  connectedCount?: number;
}

function finiteNum(val: number | undefined, fallback: number): number {
  return typeof val === 'number' && Number.isFinite(val) ? val : fallback;
}

function safeStr(val: string | undefined, fallback: string = ''): string {
  return typeof val === 'string' ? val : fallback;
}

class FrontendEventBus {
  private subscribed: boolean = false;
  private latestSnapshot: JobsSnapshot = emptyJobsSnapshot();
  private listeners: FrontendEventListener[] = [];

  public getSnapshot(): JobsSnapshot {
    return this.latestSnapshot;
  }

  public activateNativeBridge(): void {
    if (this.listeners.length > 0) {
      this.ensureNativeRegistered();
    }
  }

  public refreshSnapshot(): JobsSnapshot {
    if (AppStorage.get<boolean>(APP_STORAGE_NATIVE_READY_KEY) !== true) {
      return this.latestSnapshot;
    }
    const snap: JobsSnapshot = queryJobsSnapshot();
    if (snap.ok) {
      this.latestSnapshot = snap;
      this.dispatchJobsChanged(snap);
    }
    return this.latestSnapshot;
  }

  public subscribe(listener: FrontendEventListener): () => void {
    this.listeners.push(listener);
    this.ensureNativeRegistered();
    if (listener.onJobsChanged !== undefined) {
      listener.onJobsChanged(this.latestSnapshot);
    }
    let active: boolean = true;
    return (): void => {
      if (!active) {
        return;
      }
      active = false;
      const idx: number = this.listeners.indexOf(listener);
      if (idx >= 0) {
        this.listeners.splice(idx, 1);
      }
      if (this.listeners.length === 0 && this.subscribed) {
        this.subscribed = false;
        registerNativeFrontendEvent(null);
      }
    };
  }

  public notifyLocalLibraryChanged(reason: LibraryChangedReason = 'libraryEdit'): void {
    this.dispatchLibraryChanged(reason);
  }

  private ensureNativeRegistered(): void {
    if (this.subscribed) {
      return;
    }
    if (AppStorage.get<boolean>(APP_STORAGE_NATIVE_READY_KEY) !== true) {
      return;
    }
    this.subscribed = true;
    registerNativeFrontendEvent((eventJson: string): void => {
      this.handleNativeEvent(eventJson);
    });
    const initial: JobsSnapshot = queryJobsSnapshot();
    if (initial.ok) {
      this.latestSnapshot = initial;
    }
  }

  private handleNativeEvent(eventJson: string): void {
    let parsed: RawFrontendEvent | undefined = undefined;
    try {
      parsed = JSON.parse(eventJson) as RawFrontendEvent;
    } catch (_error) {
      return;
    }
    if (parsed === undefined || typeof parsed.type !== 'string') {
      return;
    }
    if (parsed.type === 'jobsChanged' && parsed.snapshot !== undefined) {
      const snap: JobsSnapshot = parseJobsSnapshotObject(parsed.snapshot);
      this.latestSnapshot = snap;
      this.dispatchJobsChanged(snap);
      return;
    }
    if (parsed.type === 'libraryChanged') {
      const rawReason: string = safeStr(parsed.reason, 'unknown');
      let reason: LibraryChangedReason = 'unknown';
      if (rawReason === 'jobDone' || rawReason === 'iconReady' ||
        rawReason === 'import' || rawReason === 'libraryEdit') {
        reason = rawReason;
      }
      this.dispatchLibraryChanged(reason);
      return;
    }
    if (parsed.type === 'jobLog') {
      const jobId: number = finiteNum(parsed.jobId, 0);
      const chunk: string = safeStr(parsed.chunk);
      if (jobId > 0 && chunk.length > 0) {
        this.dispatchJobLog(jobId, chunk);
      }
      return;
    }
    if (parsed.type === 'gameExited') {
      const exitCode: number = finiteNum(parsed.exitCode, 0);
      const nextProgram: string = safeStr(parsed.nextProgram);
      const nextProgramIndex: number = finiteNum(parsed.nextProgramIndex, 0);
      this.dispatchGameExited(exitCode, nextProgram, nextProgramIndex);
      return;
    }
    if (parsed.type === 'importProgress') {
      const evt: ImportProgressEvent = {
        kind: safeStr(parsed.kind),
        fileName: safeStr(parsed.fileName),
        stage: safeStr(parsed.stage),
        copiedBytes: finiteNum(parsed.copiedBytes, 0),
        totalBytes: finiteNum(parsed.totalBytes, 0),
        percent: finiteNum(parsed.percent, 0),
        done: parsed.done === true
      };
      this.dispatchImportProgress(evt);
      return;
    }
    if (parsed.type === 'runtimeUi') {
      const rawAct: string = safeStr(parsed.action);
      if (rawAct === 'toggleDrawer' || rawAct === 'vpadEditEnded') {
        this.dispatchRuntimeUi(rawAct);
      }
      return;
    }
    if (parsed.type === 'runtimeToast') {
      const msg: string = safeStr(parsed.message);
      if (msg.length > 0) {
        const toast: RuntimeToastEvent = {
          category: safeStr(parsed.category, 'info'),
          message: msg
        };
        this.dispatchRuntimeToast(toast);
      }
      return;
    }
    if (parsed.type === 'runtimeLoading') {
      const loading: RuntimeLoadingEvent = {
        phase: safeStr(parsed.phase, 'prepare'),
        active: parsed.active === true,
        title: safeStr(parsed.title),
        detail: safeStr(parsed.detail),
        value: finiteNum(parsed.value, 0),
        total: finiteNum(parsed.total, 0)
      };
      this.dispatchRuntimeLoading(loading);
      return;
    }
    if (parsed.type === 'runtimeFatal') {
      const fatal: RuntimeFatalEvent = {
        title: safeStr(parsed.title, '运行发生严重错误'),
        message: safeStr(parsed.message, '模拟器底层遇到不可恢复错误'),
        logPath: safeStr(parsed.logPath)
      };
      this.dispatchRuntimeFatal(fatal);
      return;
    }
    if (parsed.type === 'swkbdRequest') {
      const req: SwkbdRequestEvent = {
        active: parsed.active === true,
        ticket: finiteNum(parsed.ticket, 0),
        header: safeStr(parsed.header),
        sub: safeStr(parsed.sub),
        guide: safeStr(parsed.guide),
        okLabel: safeStr(parsed.okLabel, '确定'),
        initialText: safeStr(parsed.initialText),
        minLen: finiteNum(parsed.minLen, 0),
        maxLen: finiteNum(parsed.maxLen, 500),
        password: parsed.password === true,
        numbers: parsed.numbers === true
      };
      this.dispatchSwkbdRequest(req);
      return;
    }
    if (parsed.type === 'controllerAppletRequest') {
      const req: ControllerAppletRequestEvent = {
        active: parsed.active === true,
        ticket: finiteNum(parsed.ticket, 0),
        head: safeStr(parsed.head),
        each: safeStr(parsed.each),
        lost: safeStr(parsed.lost),
        minPlayers: finiteNum(parsed.minPlayers, 1),
        maxPlayers: finiteNum(parsed.maxPlayers, 1),
        connectedCount: finiteNum(parsed.connectedCount, 0)
      };
      this.dispatchControllerAppletRequest(req);
      return;
    }
    if (parsed.type === 'hapticTick') {
      this.dispatchHapticTick();
    }
  }

  private dispatchJobsChanged(snapshot: JobsSnapshot): void {
    const copy: FrontendEventListener[] = this.listeners.slice();
    for (let i: number = 0; i < copy.length; i++) {
      const cb = copy[i].onJobsChanged;
      if (cb !== undefined) {
        cb(snapshot);
      }
    }
  }

  private dispatchLibraryChanged(reason: LibraryChangedReason): void {
    const copy: FrontendEventListener[] = this.listeners.slice();
    for (let i: number = 0; i < copy.length; i++) {
      const cb = copy[i].onLibraryChanged;
      if (cb !== undefined) {
        cb(reason);
      }
    }
  }

  private dispatchJobLog(jobId: number, chunk: string): void {
    const copy: FrontendEventListener[] = this.listeners.slice();
    for (let i: number = 0; i < copy.length; i++) {
      const cb = copy[i].onJobLog;
      if (cb !== undefined) {
        cb(jobId, chunk);
      }
    }
  }

  private dispatchGameExited(exitCode: number, nextProgram: string, nextProgramIndex: number): void {
    const copy: FrontendEventListener[] = this.listeners.slice();
    for (let i: number = 0; i < copy.length; i++) {
      const cb = copy[i].onGameExited;
      if (cb !== undefined) {
        cb(exitCode, nextProgram, nextProgramIndex);
      }
    }
  }

  private dispatchImportProgress(progress: ImportProgressEvent): void {
    const copy: FrontendEventListener[] = this.listeners.slice();
    for (let i: number = 0; i < copy.length; i++) {
      const cb = copy[i].onImportProgress;
      if (cb !== undefined) {
        cb(progress);
      }
    }
  }

  private dispatchRuntimeUi(action: RuntimeUiAction): void {
    const copy: FrontendEventListener[] = this.listeners.slice();
    for (let i: number = 0; i < copy.length; i++) {
      const cb = copy[i].onRuntimeUi;
      if (cb !== undefined) {
        cb(action);
      }
    }
  }

  private dispatchRuntimeToast(toast: RuntimeToastEvent): void {
    const copy: FrontendEventListener[] = this.listeners.slice();
    for (let i: number = 0; i < copy.length; i++) {
      const cb = copy[i].onRuntimeToast;
      if (cb !== undefined) {
        cb(toast);
      }
    }
  }

  private dispatchRuntimeLoading(loading: RuntimeLoadingEvent): void {
    const copy: FrontendEventListener[] = this.listeners.slice();
    for (let i: number = 0; i < copy.length; i++) {
      const cb = copy[i].onRuntimeLoading;
      if (cb !== undefined) {
        cb(loading);
      }
    }
  }

  private dispatchRuntimeFatal(fatal: RuntimeFatalEvent): void {
    const copy: FrontendEventListener[] = this.listeners.slice();
    for (let i: number = 0; i < copy.length; i++) {
      const cb = copy[i].onRuntimeFatal;
      if (cb !== undefined) {
        cb(fatal);
      }
    }
  }

  private dispatchSwkbdRequest(req: SwkbdRequestEvent): void {
    const copy: FrontendEventListener[] = this.listeners.slice();
    for (let i: number = 0; i < copy.length; i++) {
      const cb = copy[i].onSwkbdRequest;
      if (cb !== undefined) {
        cb(req);
      }
    }
  }

  private dispatchControllerAppletRequest(req: ControllerAppletRequestEvent): void {
    const copy: FrontendEventListener[] = this.listeners.slice();
    for (let i: number = 0; i < copy.length; i++) {
      const cb = copy[i].onControllerAppletRequest;
      if (cb !== undefined) {
        cb(req);
      }
    }
  }

  private dispatchHapticTick(): void {
    const copy: FrontendEventListener[] = this.listeners.slice();
    for (let i: number = 0; i < copy.length; i++) {
      const cb = copy[i].onHapticTick;
      if (cb !== undefined) {
        cb();
      }
    }
  }
}

export const FRONTEND_EVENTS: FrontendEventBus = new FrontendEventBus();
