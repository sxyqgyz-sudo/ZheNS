// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
import { common } from '@kit.AbilityKit';
import { BusinessError } from '@kit.BasicServicesKit';
import { fileIo, fileUri, picker } from '@kit.CoreFileKit';
import { image } from '@kit.ImageKit';
import {
  ExportFileResult,
  formatByteSize,
  ImportFileResult,
  nativeExportFile,
  nativeImportFile
} from '../native/NativeBridge';

export interface FileActionOutcome {
  ok: boolean;
  cancelled: boolean;
  message: string;
  path: string;
  installedAs: string;
  bytes: number;
  files: number;
}

export interface OverwriteConfirmInfo {
  existingCount: number;
  titles: string[];
  message: string;
}

export type OverwriteConfirmCallback = (info: OverwriteConfirmInfo) => Promise<boolean>;

interface SaveImportTarget {
  gamePath?: string;
  overwriteConfirmed: boolean;
}

interface GamePathTarget {
  gamePath: string;
}

interface AvatarTarget {
  userNumber: number;
}

interface BackupTarget {
  overwriteConfirmed: boolean;
}

const MAX_AVATAR_BYTES: number = 128 * 1024;
const AVATAR_SIZE: number = 256;

function formatPickerError(error: Object): string {
  const err = error as BusinessError;
  if (err && typeof err.message === 'string' && err.message.length > 0) {
    return err.message;
  }
  return String(error);
}

function cancelledOutcome(): FileActionOutcome {
  return {
    ok: false,
    cancelled: true,
    message: '',
    path: '',
    installedAs: '',
    bytes: 0,
    files: 0
  };
}

function failedOutcome(message: string): FileActionOutcome {
  return {
    ok: false,
    cancelled: false,
    message: message,
    path: '',
    installedAs: '',
    bytes: 0,
    files: 0
  };
}

function sanitizeFileName(raw: string, fallback: string): string {
  const cleaned: string = raw.replace(/[\\/:*?"<>|\r\n]/g, '_').trim();
  if (cleaned.length === 0) {
    return fallback;
  }
  return cleaned.length > 48 ? cleaned.slice(0, 48) : cleaned;
}

function timestampSuffix(): string {
  return new Date().toISOString().replace(/[-:.]/g, '').slice(0, 15);
}

async function selectSingleDocument(
  context: common.UIAbilityContext,
  suffixFilters: string[]
): Promise<string | undefined> {
  const options = new picker.DocumentSelectOptions();
  options.maxSelectNumber = 1;
  options.selectMode = picker.DocumentSelectMode.FILE;
  options.fileSuffixFilters = suffixFilters;
  const documentPicker = new picker.DocumentViewPicker(context);
  const uris: string[] = await documentPicker.select(options);
  if (uris.length === 0) {
    return undefined;
  }
  return uris[0];
}

function extractUriFileName(uri: string): string {
  try {
    return new fileUri.FileUri(uri).name;
  } catch (_err) {
    const slash: number = uri.lastIndexOf('/');
    return slash >= 0 && slash + 1 < uri.length ? uri.slice(slash + 1) : 'file';
  }
}

async function openAndImportUri(
  uri: string,
  kind: string,
  targetJson?: string
): Promise<ImportFileResult> {
  let file: fileIo.File | undefined = undefined;
  try {
    const name: string = extractUriFileName(uri);
    file = await fileIo.open(uri, fileIo.OpenMode.READ_ONLY);
    let size: number = -1;
    try {
      const st = await fileIo.stat(file.fd);
      if (Number.isSafeInteger(st.size) && st.size >= 0) {
        size = st.size;
      }
    } catch (_statErr) {
      size = -1;
    }
    return await nativeImportFile(kind, file.fd, name, size, targetJson);
  } finally {
    if (file !== undefined) {
      try {
        await fileIo.close(file);
      } catch (_closeErr) {
        // 忽略关闭异常
      }
    }
  }
}

async function pickAndImportSimple(
  context: common.UIAbilityContext,
  kind: string,
  suffixFilters: string[],
  defaultSuccessMsg: string,
  targetJson?: string
): Promise<FileActionOutcome> {
  try {
    const uri: string | undefined = await selectSingleDocument(context, suffixFilters);
    if (uri === undefined) {
      return cancelledOutcome();
    }
    const res: ImportFileResult = await openAndImportUri(uri, kind, targetJson);
    if (!res.ok) {
      return failedOutcome(res.message.length > 0 ? res.message : '导入失败。');
    }
    return {
      ok: true,
      cancelled: false,
      message: res.message.length > 0 ? res.message : defaultSuccessMsg,
      path: res.path,
      installedAs: res.installedAs,
      bytes: res.bytes,
      files: res.files
    };
  } catch (error) {
    return failedOutcome(`导入失败：${formatPickerError(error as Object)}`);
  }
}

async function saveAndExportZip(
  context: common.UIAbilityContext,
  kind: string,
  suggestedFileName: string,
  targetJson?: string
): Promise<FileActionOutcome> {
  let file: fileIo.File | undefined = undefined;
  try {
    const options = new picker.DocumentSaveOptions();
    options.newFileNames = [suggestedFileName];
    options.fileSuffixChoices = ['压缩包|.zip'];
    const documentPicker = new picker.DocumentViewPicker(context);
    const uris: string[] = await documentPicker.save(options);
    if (uris.length === 0) {
      return cancelledOutcome();
    }
    file = await fileIo.open(uris[0], fileIo.OpenMode.WRITE_ONLY | fileIo.OpenMode.TRUNC);
    const res: ExportFileResult = await nativeExportFile(kind, file.fd, targetJson);
    if (!res.ok) {
      return failedOutcome(res.message.length > 0 ? res.message : '导出失败。');
    }
    const fallbackMsg: string = `导出完成（${formatByteSize(res.bytes)}，共 ${res.files} 个文件）。`;
    return {
      ok: true,
      cancelled: false,
      message: res.message.length > 0 ? res.message : fallbackMsg,
      path: uris[0],
      installedAs: '',
      bytes: res.bytes,
      files: res.files
    };
  } catch (error) {
    return failedOutcome(`导出失败：${formatPickerError(error as Object)}`);
  } finally {
    if (file !== undefined) {
      try {
        await fileIo.close(file);
      } catch (_closeErr) {
        // 忽略关闭异常
      }
    }
  }
}

export async function pickAndImportGame(context: common.UIAbilityContext): Promise<FileActionOutcome> {
  return await pickAndImportSimple(
    context,
    'game',
    ['Switch 游戏文件|.nsp,.xci,.nsz,.xcz,.nro,.dnsp,.dxci'],
    '游戏文件已导入。'
  );
}

export async function pickAndImportProdKeys(context: common.UIAbilityContext): Promise<FileActionOutcome> {
  return await pickAndImportSimple(
    context,
    'prod_keys',
    ['主机密钥文件|.keys,.txt'],
    'prod.keys 已安装。'
  );
}

export async function pickAndImportTitleKeys(context: common.UIAbilityContext): Promise<FileActionOutcome> {
  return await pickAndImportSimple(
    context,
    'title_keys',
    ['产权密钥文件|.keys,.txt'],
    'title.keys 已安装。'
  );
}

export async function pickAndImportFirmware(context: common.UIAbilityContext): Promise<FileActionOutcome> {
  return await pickAndImportSimple(
    context,
    'firmware',
    ['Switch 系统固件压缩包|.zip'],
    '系统固件已导入。'
  );
}

export async function pickAndImportKeys(context: common.UIAbilityContext): Promise<FileActionOutcome> {
  return await pickAndImportProdKeys(context);
}

export async function pickAndImportSave(
  context: common.UIAbilityContext,
  gamePath?: string,
  onConfirmOverwrite?: OverwriteConfirmCallback
): Promise<FileActionOutcome> {
  try {
    const uri: string | undefined = await selectSingleDocument(context, ['存档压缩包|.zip']);
    if (uri === undefined) {
      return cancelledOutcome();
    }
    const firstTarget: SaveImportTarget = {
      overwriteConfirmed: false
    };
    if (gamePath !== undefined && gamePath.length > 0) {
      firstTarget.gamePath = gamePath;
    }
    let res: ImportFileResult = await openAndImportUri(uri, 'save', JSON.stringify(firstTarget));
    if (!res.ok && res.reason === 'confirmOverwrite') {
      if (onConfirmOverwrite === undefined) {
        return failedOutcome(res.message.length > 0 ? res.message : '目标已有存档，未确认覆盖。');
      }
      const confirmed: boolean = await onConfirmOverwrite({
        existingCount: res.existingCount,
        titles: res.titles,
        message: res.message
      });
      if (!confirmed) {
        return cancelledOutcome();
      }
      const secondTarget: SaveImportTarget = {
        overwriteConfirmed: true
      };
      if (gamePath !== undefined && gamePath.length > 0) {
        secondTarget.gamePath = gamePath;
      }
      res = await openAndImportUri(uri, 'save', JSON.stringify(secondTarget));
    }
    if (!res.ok) {
      return failedOutcome(res.message.length > 0 ? res.message : '导入存档失败。');
    }
    return {
      ok: true,
      cancelled: false,
      message: res.message.length > 0 ? res.message : '存档已导入。',
      path: res.path,
      installedAs: res.installedAs,
      bytes: 0,
      files: 0
    };
  } catch (error) {
    return failedOutcome(`导入存档失败：${formatPickerError(error as Object)}`);
  }
}

export async function exportGameSave(
  context: common.UIAbilityContext,
  gamePath: string,
  suggestedTitle: string
): Promise<FileActionOutcome> {
  const baseName: string = sanitizeFileName(suggestedTitle, 'save');
  const target: GamePathTarget = { gamePath: gamePath };
  return await saveAndExportZip(
    context,
    'save',
    `${baseName}-save-${timestampSuffix()}.zip`,
    JSON.stringify(target)
  );
}

export async function exportAllSaves(context: common.UIAbilityContext): Promise<FileActionOutcome> {
  return await saveAndExportZip(
    context,
    'allSaves',
    `ZheNS-AllSaves-${timestampSuffix()}.zip`,
    ''
  );
}

export async function pickAndImportMod(
  context: common.UIAbilityContext,
  gamePath: string
): Promise<FileActionOutcome> {
  const target: GamePathTarget = { gamePath: gamePath };
  return await pickAndImportSimple(
    context,
    'mod',
    ['Mod 或补丁|.zip,.pchtxt,.ips'],
    'Mod 已导入。',
    JSON.stringify(target)
  );
}

export async function pickAndImportCheat(
  context: common.UIAbilityContext,
  gamePath: string
): Promise<FileActionOutcome> {
  const target: GamePathTarget = { gamePath: gamePath };
  return await pickAndImportSimple(
    context,
    'cheat',
    ['金手指文件|.txt,.pchtxt'],
    '金手指已导入。',
    JSON.stringify(target)
  );
}

export async function pickAndLocateSource(
  context: common.UIAbilityContext,
  gamePath: string
): Promise<FileActionOutcome> {
  const target: GamePathTarget = { gamePath: gamePath };
  return await pickAndImportSimple(
    context,
    'locateSource',
    ['Switch 游戏文件|.nsp,.xci,.nsz,.xcz,.nro,.dnsp,.dxci'],
    '源文件已重新定位。',
    JSON.stringify(target)
  );
}

export async function pickAndImportAvatar(
  context: common.UIAbilityContext,
  userNumber: number
): Promise<FileActionOutcome> {
  let srcFile: fileIo.File | undefined = undefined;
  let tmpWriteFile: fileIo.File | undefined = undefined;
  let tmpReadFile: fileIo.File | undefined = undefined;
  let imageSource: image.ImageSource | undefined = undefined;
  let pixelMap: image.PixelMap | undefined = undefined;
  let imagePacker: image.ImagePacker | undefined = undefined;
  const tempPath: string = `${context.cacheDir}/avatar_tmp_${Date.now()}.jpg`;

  try {
    const uri: string | undefined = await selectSingleDocument(
      context,
      ['图片文件|.jpg,.jpeg,.png,.webp']
    );
    if (uri === undefined) {
      return cancelledOutcome();
    }

    srcFile = await fileIo.open(uri, fileIo.OpenMode.READ_ONLY);
    imageSource = image.createImageSource(srcFile.fd);
    const decodeOpts: image.DecodingOptions = {
      desiredSize: { width: AVATAR_SIZE, height: AVATAR_SIZE },
      desiredPixelFormat: image.PixelMapFormat.RGBA_8888
    };
    pixelMap = await imageSource.createPixelMap(decodeOpts);
    imagePacker = image.createImagePacker();

    const qualities: number[] = [88, 76, 62, 48, 35];
    let packed: ArrayBuffer | undefined = undefined;
    for (let i: number = 0; i < qualities.length; i++) {
      const packOpts: image.PackingOption = {
        format: 'image/jpeg',
        quality: qualities[i]
      };
      const candidate: ArrayBuffer = await imagePacker.packToData(pixelMap, packOpts);
      packed = candidate;
      if (candidate.byteLength <= MAX_AVATAR_BYTES) {
        break;
      }
    }

    if (packed === undefined || packed.byteLength === 0) {
      return failedOutcome('头像压缩失败，请更换图片后重试。');
    }
    if (packed.byteLength > MAX_AVATAR_BYTES) {
      return failedOutcome('图片压缩后仍超过 128 KB，请选择更简单的图片。');
    }

    tmpWriteFile = await fileIo.open(
      tempPath,
      fileIo.OpenMode.CREATE | fileIo.OpenMode.TRUNC | fileIo.OpenMode.WRITE_ONLY
    );
    await fileIo.write(tmpWriteFile.fd, packed);
    await fileIo.close(tmpWriteFile);
    tmpWriteFile = undefined;

    tmpReadFile = await fileIo.open(tempPath, fileIo.OpenMode.READ_ONLY);
    const target: AvatarTarget = { userNumber: userNumber };
    const res: ImportFileResult = await nativeImportFile(
      'avatar',
      tmpReadFile.fd,
      'avatar.jpg',
      packed.byteLength,
      JSON.stringify(target)
    );
    if (!res.ok) {
      return failedOutcome(res.message.length > 0 ? res.message : '设置头像失败。');
    }
    return {
      ok: true,
      cancelled: false,
      message: res.message.length > 0 ? res.message : '用户头像已更新。',
      path: res.path,
      installedAs: res.installedAs,
      bytes: packed.byteLength,
      files: 1
    };
  } catch (error) {
    return failedOutcome(`头像导入失败：${formatPickerError(error as Object)}`);
  } finally {
    if (imagePacker !== undefined) {
      try {
        await imagePacker.release();
      } catch (_err) {
        // ignore
      }
    }
    if (pixelMap !== undefined) {
      try {
        await pixelMap.release();
      } catch (_err) {
        // ignore
      }
    }
    if (imageSource !== undefined) {
      try {
        await imageSource.release();
      } catch (_err) {
        // ignore
      }
    }
    if (srcFile !== undefined) {
      try {
        await fileIo.close(srcFile);
      } catch (_err) {
        // ignore
      }
    }
    if (tmpWriteFile !== undefined) {
      try {
        await fileIo.close(tmpWriteFile);
      } catch (_err) {
        // ignore
      }
    }
    if (tmpReadFile !== undefined) {
      try {
        await fileIo.close(tmpReadFile);
      } catch (_err) {
        // ignore
      }
    }
    try {
      await fileIo.unlink(tempPath);
    } catch (_err) {
      // ignore if not created
    }
  }
}

export async function exportBackup(context: common.UIAbilityContext): Promise<FileActionOutcome> {
  return await saveAndExportZip(
    context,
    'backup',
    `ZheNS-Backup-${timestampSuffix()}.zip`,
    ''
  );
}

export async function pickAndImportBackup(
  context: common.UIAbilityContext,
  onConfirmOverwrite?: OverwriteConfirmCallback
): Promise<FileActionOutcome> {
  try {
    const uri: string | undefined = await selectSingleDocument(context, ['备份压缩包|.zip']);
    if (uri === undefined) {
      return cancelledOutcome();
    }
    const firstTarget: BackupTarget = { overwriteConfirmed: false };
    let res: ImportFileResult = await openAndImportUri(uri, 'backup', JSON.stringify(firstTarget));
    if (!res.ok && res.reason === 'confirmOverwrite') {
      if (onConfirmOverwrite === undefined) {
        return failedOutcome(res.message.length > 0 ? res.message : '导入备份需要确认覆盖现有数据。');
      }
      const confirmed: boolean = await onConfirmOverwrite({
        existingCount: res.existingCount,
        titles: res.titles,
        message: res.message
      });
      if (!confirmed) {
        return cancelledOutcome();
      }
      const secondTarget: BackupTarget = { overwriteConfirmed: true };
      res = await openAndImportUri(uri, 'backup', JSON.stringify(secondTarget));
    }
    if (!res.ok) {
      return failedOutcome(res.message.length > 0 ? res.message : '导入备份失败。');
    }
    return {
      ok: true,
      cancelled: false,
      message: res.message.length > 0 ? res.message : '数据备份已恢复。',
      path: res.path,
      installedAs: res.installedAs,
      bytes: 0,
      files: 0
    };
  } catch (error) {
    return failedOutcome(`导入备份失败：${formatPickerError(error as Object)}`);
  }
}
