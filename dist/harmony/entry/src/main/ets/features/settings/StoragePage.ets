// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
import { SectionCard } from '../../components/SectionCard';
import { StatusBanner } from '../../components/StatusBanner';
import {
  CleanLlvmCachesResult,
  fetchStorageDetails,
  formatByteSize,
  LlvmCacheEntry,
  runCleanLlvmCaches,
  StorageDetailsResult,
  StorageFolderEntry
} from '../../native/NativeBridge';
import { showConfirmDialog, showInfoDialog, showToastMessage } from '../../services/DialogService';

@Component
export struct StoragePage {
  @State private loading: boolean = true;
  @State private loadError: string = '';
  @State private details: StorageDetailsResult | undefined = undefined;
  @State private cleaningLlvm: boolean = false;
  private alive: boolean = false;

  aboutToAppear(): void {
    this.alive = true;
    void this.reload();
  }

  aboutToDisappear(): void {
    this.alive = false;
  }

  private async reload(): Promise<void> {
    this.loading = true;
    try {
      const res: StorageDetailsResult = await fetchStorageDetails();
      if (!this.alive) {
        return;
      }
      if (res.ok) {
        this.details = res;
        this.loadError = '';
      } else {
        this.loadError = res.message.length > 0 ? res.message : '读取存储占用信息失败。';
      }
    } finally {
      if (this.alive) {
        this.loading = false;
      }
    }
  }

  private totalLlvmBytes(): number {
    if (this.details === undefined) {
      return 0;
    }
    let total: number = 0;
    for (let i: number = 0; i < this.details.llvmCaches.length; i++) {
      total += this.details.llvmCaches[i].bytes;
    }
    return total;
  }

  private totalLlvmFiles(): number {
    if (this.details === undefined) {
      return 0;
    }
    let total: number = 0;
    for (let i: number = 0; i < this.details.llvmCaches.length; i++) {
      total += this.details.llvmCaches[i].files;
    }
    return total;
  }

  private async handleCleanLlvmCaches(): Promise<void> {
    if (this.cleaningLlvm) {
      return;
    }
    this.cleaningLlvm = true;
    try {
      const preview: CleanLlvmCachesResult = await runCleanLlvmCaches(false);
      if (!this.alive) {
        return;
      }
      this.cleaningLlvm = false;
      if (!preview.ok) {
        showInfoDialog(
          this.getUIContext(),
          '无法清理',
          preview.message.length > 0 ? preview.message : '扫描旧 LLVM 缓存失败。'
        );
        return;
      }
      if (preview.totalFiles <= 0 && preview.totalBytes <= 0) {
        showToastMessage(this.getUIContext(), '没有可清理的旧 LLVM 缓存。');
        void this.reload();
        return;
      }
      const mbText: string = formatByteSize(preview.totalBytes);
      showConfirmDialog(
        this.getUIContext(),
        '清理旧 LLVM 缓存',
        `发现 ${preview.totalFiles} 个旧缓存文件，共占用 ${mbText}。清理不会影响已安装游戏与存档，确认继续？`,
        '确认清理',
        (): void => {
          void this.executeCleanLlvm();
        },
        true
      );
    } catch (_error) {
      if (this.alive) {
        this.cleaningLlvm = false;
      }
    }
  }

  private async executeCleanLlvm(): Promise<void> {
    if (this.cleaningLlvm) {
      return;
    }
    this.cleaningLlvm = true;
    try {
      const res: CleanLlvmCachesResult = await runCleanLlvmCaches(true);
      if (!this.alive) {
        return;
      }
      if (res.ok) {
        showToastMessage(
          this.getUIContext(),
          res.message.length > 0 ? res.message : `已清理 ${res.totalFiles} 个文件，释放 ${formatByteSize(res.totalBytes)}。`
        );
        void this.reload();
      } else {
        showInfoDialog(this.getUIContext(), '清理失败', res.message.length > 0 ? res.message : '清理旧 LLVM 缓存失败。');
      }
    } finally {
      if (this.alive) {
        this.cleaningLlvm = false;
      }
    }
  }

  build() {
    Column({ space: 14 }) {
      if (this.loading) {
        Row({ space: 10 }) {
          LoadingProgress().width(20).height(20).color($r('app.color.accent'))
          Text('正在统计存储占用…')
            .fontSize(14)
            .fontColor($r('app.color.text_secondary'))
        }
        .width('100%')
        .padding(20)
        .justifyContent(FlexAlign.Center)
      } else if (this.loadError.length > 0) {
        StatusBanner({ tone: 'error', title: '读取失败', message: this.loadError })
      } else if (this.details !== undefined) {
        // 数据目录与磁盘空间概览
        SectionCard({ cardPadding: 16 }) {
          Column({ space: 12 }) {
            Row() {
              Text('应用数据目录')
                .fontSize(15)
                .fontWeight(FontWeight.Bold)
                .fontColor($r('app.color.text_primary'))
                .layoutWeight(1)
              Button('刷新')
                .height(30)
                .padding({ left: 12, right: 12 })
                .fontSize(12)
                .fontColor($r('app.color.accent_text'))
                .backgroundColor($r('app.color.accent_surface'))
                .borderRadius(15)
                .onClick((): void => {
                  void this.reload();
                })
            }
            .width('100%')

            Text(this.details.root.length > 0 ? this.details.root : '未知路径')
              .fontSize(12)
              .fontColor($r('app.color.text_secondary'))
              .wordBreak(WordBreak.BREAK_ALL)
              .width('100%')
              .padding(10)
              .backgroundColor($r('app.color.surface_subtle'))
              .borderRadius(10)

            Row({ space: 12 }) {
              Column({ space: 2 }) {
                Text('设备可用空间')
                  .fontSize(12)
                  .fontColor($r('app.color.text_tertiary'))
                Text(formatByteSize(this.details.freeBytes))
                  .fontSize(18)
                  .fontWeight(FontWeight.Bold)
                  .fontColor($r('app.color.accent_text'))
              }
              .layoutWeight(1)
              .padding(12)
              .backgroundColor($r('app.color.surface_subtle'))
              .borderRadius(14)
              .alignItems(HorizontalAlign.Start)

              Column({ space: 2 }) {
                Text('磁盘总容量')
                  .fontSize(12)
                  .fontColor($r('app.color.text_tertiary'))
                Text(this.details.totalBytes > 0 ? formatByteSize(this.details.totalBytes) : '未知')
                  .fontSize(18)
                  .fontWeight(FontWeight.Bold)
                  .fontColor($r('app.color.text_primary'))
              }
              .layoutWeight(1)
              .padding(12)
              .backgroundColor($r('app.color.surface_subtle'))
              .borderRadius(14)
              .alignItems(HorizontalAlign.Start)
            }
            .width('100%')
          }
          .width('100%')
        }

        // 各子目录占用
        Text('目录占用明细')
          .fontSize(13)
          .fontWeight(FontWeight.Bold)
          .fontColor($r('app.color.text_tertiary'))
          .width('100%')
          .padding({ left: 4 })

        SectionCard() {
          ForEach(this.details.folders, (folder: StorageFolderEntry, idx: number) => {
            if (idx > 0) {
              Divider().color($r('app.color.border')).margin({ left: 16 })
            }
            Row({ space: 12 }) {
              Column({ space: 2 }) {
                Text(folder.label)
                  .fontSize(15)
                  .fontWeight(FontWeight.Medium)
                  .fontColor($r('app.color.text_primary'))
                if (folder.path.length > 0) {
                  Text(folder.path)
                    .fontSize(11)
                    .fontColor($r('app.color.text_tertiary'))
                    .maxLines(1)
                    .textOverflow({ overflow: TextOverflow.Ellipsis })
                }
              }
              .layoutWeight(1)
              .alignItems(HorizontalAlign.Start)

              Text(formatByteSize(folder.bytes))
                .fontSize(14)
                .fontWeight(FontWeight.Bold)
                .fontColor($r('app.color.text_secondary'))
            }
            .width('100%')
            .padding({ left: 16, right: 16, top: 12, bottom: 12 })
            .alignItems(VerticalAlign.Center)
          }, (folder: StorageFolderEntry) => `${folder.key}_${folder.bytes}`)
        }

        // 仅当存在旧 LLVM 缓存时条件显示清理卡片
        if (this.details.llvmCaches.length > 0) {
          SectionCard({ cardPadding: 16 }) {
            Column({ space: 12 }) {
              Row() {
                Text('清理旧 LLVM 缓存')
                  .fontSize(16)
                  .fontWeight(FontWeight.Bold)
                  .fontColor($r('app.color.text_primary'))
                  .layoutWeight(1)
                Text(`${this.totalLlvmFiles()} 个文件 · ${formatByteSize(this.totalLlvmBytes())}`)
                  .fontSize(12)
                  .fontWeight(FontWeight.Medium)
                  .fontColor($r('app.color.accent_text'))
              }
              .width('100%')

              Column({ space: 6 }) {
                ForEach(this.details.llvmCaches, (cache: LlvmCacheEntry) => {
                  Row() {
                    Text(cache.name)
                      .fontSize(13)
                      .fontColor($r('app.color.text_secondary'))
                      .layoutWeight(1)
                    Text(`${cache.files} 项 · ${formatByteSize(cache.bytes)}`)
                      .fontSize(12)
                      .fontColor($r('app.color.text_tertiary'))
                  }
                  .width('100%')
                }, (cache: LlvmCacheEntry) => cache.name)
              }
              .width('100%')
              .padding(10)
              .backgroundColor($r('app.color.surface_subtle'))
              .borderRadius(12)

              Button(this.cleaningLlvm ? '正在处理…' : '扫描并清理旧 LLVM 缓存')
                .width('100%')
                .height(42)
                .fontSize(14)
                .fontWeight(FontWeight.Medium)
                .fontColor($r('app.color.on_accent'))
                .backgroundColor($r('app.color.accent'))
                .borderRadius(999)
                .enabled(!this.cleaningLlvm)
                .onClick((): void => {
                  void this.handleCleanLlvmCaches();
                })
            }
            .width('100%')
          }
        }
      }
    }
    .width('100%')
  }
}
