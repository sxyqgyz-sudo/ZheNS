// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
import { common } from '@kit.AbilityKit';
import { util } from '@kit.ArkTS';
import { SectionCard } from '../../components/SectionCard';
import { StatusBanner } from '../../components/StatusBanner';

const NOTICES_RAWFILE: string = 'open-source-notices.txt';
const CHUNK_CHAR_LIMIT: number = 3000;

interface NoticeSection {
  title: string;
  chunks: string[];
}

function splitChunks(body: string): string[] {
  const chunks: string[] = [];
  let start: number = 0;
  const len: number = body.length;
  while (start < len) {
    if (len - start <= CHUNK_CHAR_LIMIT) {
      chunks.push(body.slice(start));
      break;
    }
    let end: number = start + CHUNK_CHAR_LIMIT;
    const nl: number = body.lastIndexOf('\n', end);
    if (nl > start + 500) {
      end = nl + 1;
    }
    chunks.push(body.slice(start, end));
    start = end;
  }
  return chunks;
}

function parseNotices(raw: string): NoticeSection[] {
  const normalized: string = raw.replace(/\r\n/g, '\n').replace(/\r/g, '\n');
  const lines: string[] = normalized.split('\n');
  const sections: NoticeSection[] = [];
  let currentTitle: string = '';
  let currentLines: string[] = [];

  for (let i: number = 0; i < lines.length; ++i) {
    const line: string = lines[i];
    if (line.startsWith('=== ') && line.endsWith(' ===') && line.length > 8) {
      if (currentTitle.length > 0) {
        const body: string = currentLines.join('\n').trim();
        sections.push({
          title: currentTitle,
          chunks: body.length > 0 ? splitChunks(body) : []
        });
      }
      currentTitle = line.slice(4, line.length - 4).trim();
      currentLines = [];
    } else {
      currentLines.push(line);
    }
  }
  if (currentTitle.length > 0) {
    const body: string = currentLines.join('\n').trim();
    sections.push({
      title: currentTitle,
      chunks: body.length > 0 ? splitChunks(body) : []
    });
  }
  if (sections.length === 0 && normalized.trim().length > 0) {
    sections.push({
      title: '开源许可声明',
      chunks: splitChunks(normalized.trim())
    });
  }
  // Put main GPL-3.0 LICENSE first when present.
  const gplIdx: number = sections.findIndex((s: NoticeSection): boolean => s.title === 'LICENSE');
  if (gplIdx > 0) {
    const gplSection: NoticeSection = sections[gplIdx];
    sections.splice(gplIdx, 1);
    sections.unshift(gplSection);
  }
  return sections;
}

@Component
export struct LicensesPage {
  @State private loading: boolean = true;
  @State private sections: NoticeSection[] = [];
  @State private expandedIndex: number = 0;
  @State private loadError: string = '';

  aboutToAppear(): void {
    void this.loadNotices();
  }

  private async loadNotices(): Promise<void> {
    this.loading = true;
    this.loadError = '';
    try {
      const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
      const bytes: Uint8Array = await context.resourceManager.getRawFileContent(NOTICES_RAWFILE);
      const decoder: util.TextDecoder = util.TextDecoder.create('utf-8', { ignoreBOM: true });
      const text: string = decoder.decodeToString(bytes);
      this.sections = parseNotices(text);
      this.expandedIndex = this.sections.length > 0 ? 0 : -1;
    } catch (_error) {
      this.loadError = '无法读取随包开源许可声明文件（open-source-notices.txt）。';
      this.sections = [];
      this.expandedIndex = -1;
    } finally {
      this.loading = false;
    }
  }

  build() {
    Column({ space: 14 }) {
      SectionCard({ cardPadding: 16 }) {
        Column({ space: 10 }) {
          Text('开发者与版权说明')
            .fontSize(16)
            .fontWeight(FontWeight.Bold)
            .fontColor($r('app.color.text_primary'))
            .width('100%')

          Text('ZheNS 基于 ScarletNX（GNU GPL-3.0-or-later）于 2026 年修改并移植至 HarmonyOS，整体继续遵循 GNU GPL-3.0-or-later 开源发布。开发者：高宇哲；联系邮箱：ZheHarmony@163.com；QQ 群：755542533。本应用所有数据仅保存在本机，不联网、不上传。')
            .fontSize(14)
            .lineHeight(22)
            .fontColor($r('app.color.text_secondary'))
            .copyOption(CopyOptions.InApp)
            .width('100%')

          Text('法律声明（GPL-3.0 第 5(d) 条）：本软件按“原样”提供，不附带任何明示或暗示的担保（NO WARRANTY）。任何获得本软件副本的用户均可依据 GNU GPL-3.0-or-later 条款自由复制、修改与再分发本软件及对应源码；完整许可证文本与第三方开源组件声明见下方。')
            .fontSize(13)
            .lineHeight(20)
            .fontColor($r('app.color.text_secondary'))
            .copyOption(CopyOptions.InApp)
            .width('100%')

          Text('公开对应源码仓库：https://github.com/sxyqgyz-sudo/ZheNS')
            .fontSize(13)
            .fontColor($r('app.color.accent_text'))
            .copyOption(CopyOptions.InApp)
            .width('100%')

          Text('上游项目发布页：https://github.com/scarletnx/ScarletNX/releases')
            .fontSize(13)
            .fontColor($r('app.color.accent_text'))
            .copyOption(CopyOptions.InApp)
            .width('100%')
        }
        .width('100%')
      }

      SectionCard({ cardPadding: 16 }) {
        Column({ space: 10 }) {
          Text('开源许可与第三方组件声明')
            .fontSize(16)
            .fontWeight(FontWeight.Bold)
            .fontColor($r('app.color.text_primary'))
            .width('100%')

          if (this.loading) {
            Row({ space: 10 }) {
              LoadingProgress()
                .width(20)
                .height(20)
                .color($r('app.color.accent'))
              Text('正在读取开源许可文本…')
                .fontSize(13)
                .fontColor($r('app.color.text_tertiary'))
            }
            .width('100%')
          } else if (this.loadError.length > 0) {
            StatusBanner({
              tone: 'error',
              message: this.loadError
            })
          } else {
            ForEach(this.sections, (section: NoticeSection, index: number) => {
              Column({ space: 8 }) {
                Row({ space: 8 }) {
                  Text(section.title)
                    .fontSize(13)
                    .fontWeight(FontWeight.Medium)
                    .fontColor($r('app.color.text_primary'))
                    .layoutWeight(1)
                  Text(this.expandedIndex === index ? '收起' : '展开')
                    .fontSize(12)
                    .fontColor($r('app.color.accent_text'))
                }
                .width('100%')
                .padding({ top: 6, bottom: 6 })
                .onClick((): void => {
                  this.expandedIndex = this.expandedIndex === index ? -1 : index;
                })

                if (this.expandedIndex === index) {
                  Column({ space: 6 }) {
                    ForEach(section.chunks, (chunk: string, chunkIdx: number) => {
                      Text(chunk)
                        .fontSize(12)
                        .lineHeight(18)
                        .fontColor($r('app.color.text_secondary'))
                        .copyOption(CopyOptions.InApp)
                        .width('100%')
                    }, (_chunk: string, chunkIdx: number): string => `${section.title}-${chunkIdx}`)
                  }
                  .width('100%')
                  .padding(10)
                  .backgroundColor($r('app.color.surface_subtle'))
                  .borderRadius(10)
                }

                if (index + 1 < this.sections.length) {
                  Divider().color($r('app.color.border'))
                }
              }
              .width('100%')
            }, (section: NoticeSection): string => section.title)
          }
        }
        .width('100%')
      }
    }
    .width('100%')
  }
}
