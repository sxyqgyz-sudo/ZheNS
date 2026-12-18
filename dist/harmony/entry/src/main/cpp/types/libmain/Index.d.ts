// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
// Implementation: src/gui/harmony.c, registered as NAPI module 'main'.

export interface RawNativeGameStateReceipt {
  op: string;
  slot: number;
  ok: boolean;
  why?: string;
}

export const configure: (filesDir: string, nativeLibraryDir: string) => void;
export const setFilePicker: (
  callback: (requestId: number, kind: string, title: string) => void
) => void;
// Duplicates fd before scheduling native work. The caller retains its fd and
// closes it in finally. size=-1 means the provider cannot report its size.
export const importFd: (
  requestId: number,
  fd: number,
  name: string,
  size: number,
  kind: string
) => Promise<string>;
// error='' means the user dismissed the picker without selecting a document.
export const cancelPicker: (requestId: number, error: string) => void;
// Duplicates the writable descriptor synchronously. Native exports bounded logs
// from this and the previous session; diagnostic must fit 4096 UTF-8 bytes.
export const exportLogs: (fd: number, diagnostic: string) => Promise<number>;
export const sendBackKey: () => boolean;
export const setDisplayRotation: (rotation: number) => void;
export const setGamePaused: (paused: boolean) => boolean;
export const reloadGameSettings: () => boolean;
export const gameStateAction: (op: string, slot: number) => boolean;
export const popGameStateResult: () => RawNativeGameStateReceipt | undefined;
export const quitRunningGame: () => boolean;

// ZheSwitch M1 frontend NAPI bridge (returns JSON string).
export const frontendInit: () => string;
export const storageStatus: () => string;
export const listGames: () => Promise<string>;
export const prepareLaunch: (path: string, optionsJson?: string) => Promise<string>;
export const prepareLegacyUi: () => string;

// ZheSwitch M2 Wave 1: frontend events & compile/AOT queue.
export const onFrontendEvent: (cb: ((eventJson: string) => void) | null) => string;
export const jobsSnapshot: () => string;
export const enqueueRecompile: (path: string, optionsJson?: string) => string;
export const enqueueAotPack: (path: string) => string;
export const cancelJob: (jobId: number) => string;
export const removeJob: (jobId: number) => string;
export const jobLog: (jobId: number, maxLines?: number) => string;
export const requestDumpIcons: () => string;

// ZheSwitch M2 Wave 1: smart launch check & per-game management.
export const launchCheck: (path: string) => Promise<string>;
export const gameDetails: (path: string) => Promise<string>;
export const setAddonEnabled: (gamePath: string, entry: string, enabled: boolean) => string;
export const setModEnabled: (gamePath: string, modName: string, enabled: boolean) => string;
export const setCheatEnabled: (gamePath: string, cheatName: string, enabled: boolean) => string;
export const deleteSaveState: (gamePath: string, statePath: string) => Promise<string>;
export const cleanCache: (gamePath: string) => Promise<string>;
export const hideGame: (path: string) => string;
export const restoreGame: (path: string) => string;
export const listHiddenGames: () => string;
export const removeGame: (path: string, deleteSaves?: boolean) => Promise<string>;

// ZheSwitch M2 Wave 1: generic file import / export.
export const importFile: (
  kind: string,
  fd: number,
  name: string,
  size: number,
  targetJson?: string
) => Promise<string>;
export const exportFile: (kind: string, fd: number, targetJson?: string) => Promise<string>;

// ZheSwitch M2 Wave 2: schema-driven settings, users, saves & geek tools.
export const settingsSchema: (scope: string) => string;
export const readSettings: (scope: string) => string;
export const writeSetting: (scope: string, key: string, value: string | null) => string;
export const resetSettings: (scope: string) => string;
export const cleanOldSettings: (includePerGame: boolean, previewOnly: boolean) => Promise<string>;
export const moveOldFiles: (apply: boolean) => Promise<string>;
export const storageDetails: () => Promise<string>;
export const cleanLlvmCaches: (apply: boolean) => Promise<string>;
export const listUsers: () => string;
export const createUser: (nickname: string) => string;
export const renameUser: (userNumber: number, nickname: string) => string;
export const deleteUser: (userNumber: number) => string;
export const selectUser: (userNumber: number) => string;
export const setUserMii: (userNumber: number, miiName: string, pictureMode: string) => string;
export const listSaves: () => Promise<string>;
export const packNcaFiles: (
  fds: number[],
  names: string[],
  format: string,
  outputName: string
) => Promise<string>;
export const runDeviceDiagnostics: () => string;
export const checkRenderAdmission: () => string;

// ZheSwitch Modern UI Parity & Pixel UI Purge runtime/control N-API bindings.
export const setGameTvMode: (choice: number) => string;
export const getGameTvMode: () => string;
export const requestGameScreenshot: () => boolean;
export const stepGameEffect: (antiAliasing: boolean) => string;
export const gameRuntimeGeekAction: (action: string, slot: number) => string;
export const pollRuntimeHudSnapshot: () => string;
export const vpadEditControl: (action: string, controlIndex: number, value: number) => string;
export const vpadLayoutConfig: (scope: string, action: string, payloadJson?: string) => string;
export const listConnectedGamepads: () => string;
export const pollGamepadMappingPress: (action: string, deviceIndex?: number) => string;
export const submitSwkbdResult: (ticket: number, cancelled: boolean, text: string) => boolean;
export const resolveControllerApplet: (ticket: number, cancelled: boolean) => boolean;
