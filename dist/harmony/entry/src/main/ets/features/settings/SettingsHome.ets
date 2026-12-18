// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
import { common } from '@kit.AbilityKit';
import { NavRow } from '../../components/NavRow';
import { SectionCard } from '../../components/SectionCard';
import {
  APP_ICON_OPTIONS,
  APP_ICON_STORAGE_KEY,
  AppIconOption,
  AppIconSwitchResult,
  AppIconVariant,
  applyAppIconVariant,
  appIconLabel,
  appIconPreviewResource,
  DEFAULT_APP_ICON_VARIANT,
  normalizeAppIconVariant
} from '../../services/AppIconService';
import { showConfirmDialog, showToastMessage } from '../../services/DialogService';
import {
  exportBackup,
  FileActionOutcome,
  OverwriteConfirmInfo,
  pickAndImportBackup
} from '../../services/FilePickerService';
import { AboutPage } from '../info/AboutPage';
import { GuidePage } from '../info/GuidePage';
import { LicensesPage } from '../info/LicensesPage';
import { PrivacyPage } from '../info/PrivacyPage';
import { SupportPage } from '../info/SupportPage';
import { DiagnosticsPage } from './DiagnosticsPage';
import { GeekToolsPage } from './GeekToolsPage';
import { KeysPage } from './KeysPage';
import { SchemaSettingsPage } from './SchemaSettingsPage';
import { StoragePage } from './StoragePage';
import { UsersSavesPage } from './UsersSavesPage';

export type SettingsDetailPage =
  'main' |
  'general' | 'graphics' | 'controls' | 'saves' | 'keys' |
  'geekSettings' | 'storage' | 'diagnostics' |
  'privacy' | 'guide' | 'about' | 'licenses' | 'support';

@Component
export struct SettingsHome {
  @Prop busy: boolean = false;
  @Prop @Watch('onExternalBackRequest') backRequestSerial: number = 0;
  @Prop @Watch('onExternalRouteRequest') externalRouteSerial: number = 0;
  @Prop externalRouteTarget: SettingsDetailPage = 'main';
  onSubpageActiveChanged: (active: boolean) => void = (_active: boolean): void => {};
  onRequestLegacyUi: () => void = (): void => {};
  onLibraryInvalidated: () => void = (): void => {};

  @State private detailPage: SettingsDetailPage = 'main';
  @State private geekToolsExpanded: boolean = false;
  @State private schemaInSubpage: boolean = false;
  @State private schemaBackSerial: number = 0;
  @State private backupBusy: boolean = false;
  @State private appIconBusy: boolean = false;
  @StorageProp(APP_ICON_STORAGE_KEY) private appIconVariant: string = DEFAULT_APP_ICON_VARIANT;
  @State private panelWidth: number = 0;
  @State private panelHeight: number = 0;
  private readonly scroller: Scroller = new Scroller();
  private alive: boolean = false;

  aboutToAppear(): void {
    this.alive = true;
  }

  aboutToDisappear(): void {
    this.alive = false;
  }

  private onExternalBackRequest(): void {
    if (this.backRequestSerial > 0) {
      this.goBack();
    }
  }

  private onExternalRouteRequest(): void {
    if (this.externalRouteSerial > 0) {
      this.navigateTo(this.externalRouteTarget);
    }
  }

  private isWideGrid(): boolean {
    return this.panelWidth >= 600 && this.panelWidth > this.panelHeight;
  }

  private navigateTo(page: SettingsDetailPage): void {
    this.detailPage = page;
    this.schemaInSubpage = false;
    const isSub: boolean = page !== 'main';
    setTimeout((): void => {
      if (this.alive) {
        this.onSubpageActiveChanged(isSub);
      }
    }, 0);
    this.scroller.scrollEdge(Edge.Top);
  }

  private goBack(): void {
    if (this.schemaInSubpage && (
      this.detailPage === 'general' ||
      this.detailPage === 'graphics' ||
      this.detailPage === 'controls' ||
      this.detailPage === 'geekSettings'
    )) {
      this.schemaBackSerial++;
      return;
    }
    if (this.detailPage === 'licenses') {
      this.navigateTo('about');
      return;
    }
    if (this.detailPage !== 'main') {
      this.navigateTo('main');
    }
  }

  private pageTitle(): string {
    switch (this.detailPage) {
      case 'general':
        return '通用与显示';
      case 'graphics':
        return '画质与性能';
      case 'controls':
        return '操控与按键';
      case 'saves':
        return '用户与存档';
      case 'keys':
        return '密钥与系统固件';
      case 'geekSettings':
        return '全部极客设置';
      case 'storage':
        return '存储位置与占用';
      case 'diagnostics':
        return '设备全面诊断';
      case 'privacy':
        return '隐私';
      case 'guide':
        return '使用说明';
      case 'about':
        return '关于 ZheNS';
      case 'licenses':
        return '开发者与开源许可';
      case 'support':
        return '支持开发者';
      default:
        return '设置';
    }
  }

  private confirmOverwriteBackup(info: OverwriteConfirmInfo): Promise<boolean> {
    return new Promise<boolean>((resolve: (value: boolean) => void): void => {
      const msg: string = info.message.length > 0
        ? info.message
        : '导入整机备份将覆盖当前设置、用户档案与已有 Switch 存档。确认继续？';
      showConfirmDialog(
        this.getUIContext(),
        '覆盖现有数据',
        msg,
        '确认覆盖',
        (): void => resolve(true),
        true,
        '取消',
        (): void => resolve(false)
      );
    });
  }

  private async handleExportBackup(): Promise<void> {
    if (this.backupBusy) {
      return;
    }
    this.backupBusy = true;
    try {
      const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
      const outcome: FileActionOutcome = await exportBackup(context);
      if (this.alive && !outcome.cancelled) {
        showToastMessage(this.getUIContext(), outcome.message);
      }
    } finally {
      if (this.alive) {
        this.backupBusy = false;
      }
    }
  }

  private async handleImportBackup(): Promise<void> {
    if (this.backupBusy) {
      return;
    }
    this.backupBusy = true;
    try {
      const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
      const outcome: FileActionOutcome = await pickAndImportBackup(
        context,
        (info: OverwriteConfirmInfo): Promise<boolean> => this.confirmOverwriteBackup(info)
      );
      if (!this.alive) {
        return;
      }
      if (!outcome.cancelled) {
        showToastMessage(this.getUIContext(), outcome.message);
        if (outcome.ok) {
          this.onLibraryInvalidated();
        }
      }
    } finally {
      if (this.alive) {
        this.backupBusy = false;
      }
    }
  }

  @Builder
  private gridNavCard(icon: Resource, title: string, target: SettingsDetailPage) {
    Stack() {
      Column() {
        NavRow({
          icon: icon,
          title: title,
          onRowClick: (): void => {
            this.navigateTo(target);
          }
        })
      }
      .width('100%')
      .backgroundColor($r('app.color.surface'))
      .borderRadius(20)
      .clip(true)
      .linearGradient({
        angle: 180,
        colors: [
          [$r('app.color.hairline_highlight'), 0.0],
          [$r('app.color.surface'), 0.10],
          [$r('app.color.surface'), 1.0]
        ]
      })
      .border({ width: { top: 1 }, color: $r('app.color.hairline_highlight') })
    }
    .width('48.8%')
    .margin({ bottom: 12 })
    .shadow({ radius: 16, color: $r('app.color.elevation_1_shadow'), offsetX: 0, offsetY: 5 })
  }

  private async handleSelectAppIcon(variant: AppIconVariant): Promise<void> {
    const current: AppIconVariant = normalizeAppIconVariant(this.appIconVariant);
    if (this.appIconBusy || variant === current) {
      return;
    }
    this.appIconBusy = true;
    try {
      const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
      const result: AppIconSwitchResult = await applyAppIconVariant(context, variant);
      if (!this.alive) {
        return;
      }
      const label: string = appIconLabel(variant);
      if (result.desktopApplied) {
        showToastMessage(this.getUIContext(), `应用图标已切换为「${label}」，返回桌面生效`);
      } else if (result.unsupportedSystem) {
        showToastMessage(this.getUIContext(), `当前系统版本暂不支持动态桌面图标，已切换应用内图标为「${label}」`);
      } else {
        showToastMessage(this.getUIContext(), `应用图标切换失败：${result.errorMessage}`);
      }
    } catch (error) {
      if (this.alive) {
        const msg: string = error instanceof Error ? error.message : String(error);
        showToastMessage(this.getUIContext(), `应用图标切换失败：${msg}`);
      }
    } finally {
      if (this.alive) {
        this.appIconBusy = false;
      }
    }
  }

  @Builder
  private AppIconCard() {
    SectionCard({ cardPadding: 14 }) {
      Column({ space: 12 }) {
        Row() {
          Text('应用图标')
            .fontSize(15)
            .fontWeight(FontWeight.Medium)
            .fontColor($r('app.color.text_primary'))
            .layoutWeight(1)
          Text(appIconLabel(this.appIconVariant))
            .fontSize(13)
            .fontColor($r('app.color.text_tertiary'))
        }
        .width('100%')
        .alignItems(VerticalAlign.Center)

        Row({ space: 12 }) {
          ForEach(APP_ICON_OPTIONS, (option: AppIconOption) => {
            Column({ space: 8 }) {
              Image(appIconPreviewResource(option.variant))
                .width(64)
                .height(64)
                .borderRadius(16)
                .objectFit(ImageFit.Cover)
                .border({
                  width: normalizeAppIconVariant(this.appIconVariant) === option.variant ? 2.5 : 1,
                  color: normalizeAppIconVariant(this.appIconVariant) === option.variant
                    ? $r('app.color.accent')
                    : $r('app.color.border')
                })
                .shadow({
                  radius: normalizeAppIconVariant(this.appIconVariant) === option.variant ? 12 : 4,
                  color: normalizeAppIconVariant(this.appIconVariant) === option.variant
                    ? $r('app.color.artwork_red_glow')
                    : $r('app.color.elevation_1_shadow'),
                  offsetY: 3
                })

              Text(option.label)
                .fontSize(12)
                .fontWeight(
                  normalizeAppIconVariant(this.appIconVariant) === option.variant
                    ? FontWeight.Bold
                    : FontWeight.Regular
                )
                .fontColor(
                  normalizeAppIconVariant(this.appIconVariant) === option.variant
                    ? $r('app.color.accent_text')
                    : $r('app.color.text_secondary')
                )
            }
            .layoutWeight(1)
            .padding({ top: 6, bottom: 4 })
            .borderRadius(14)
            .backgroundColor(
              normalizeAppIconVariant(this.appIconVariant) === option.variant
                ? $r('app.color.accent_surface')
                : Color.Transparent
            )
            .alignItems(HorizontalAlign.Center)
            .opacity(this.appIconBusy ? 0.6 : 1)
            .enabled(!this.appIconBusy)
            .accessibilityText(`应用图标 ${option.label}`)
            .onClick((): void => {
              void this.handleSelectAppIcon(option.variant);
            })
          }, (option: AppIconOption): string => option.variant)
        }
        .width('100%')
      }
      .width('100%')
    }
  }

  @Builder
  private DataMigrationCard() {
    Text('数据迁移')
      .fontSize(13)
      .fontWeight(FontWeight.Bold)
      .fontColor($r('app.color.text_tertiary'))
      .width('100%')
      .padding({ left: 4 })

    SectionCard() {
      NavRow({
        icon: $r('app.media.fm_folder'),
        title: '导出整机备份 (.zip)',
        subtitle: '打包导出全部设置、用户档案与 Switch 存档',
        rowEnabled: !this.busy && !this.backupBusy,
        onRowClick: (): void => {
          void this.handleExportBackup();
        }
      })
      Divider().color($r('app.color.border')).margin({ left: 68 })
      NavRow({
        icon: $r('app.media.fm_file'),
        title: '导入整机备份 (.zip)',
        subtitle: '从迁移备份包恢复配置、用户与存档',
        rowEnabled: !this.busy && !this.backupBusy,
        onRowClick: (): void => {
          void this.handleImportBackup();
        }
      })
    }
  }

  build() {
    Stack({ alignContent: Alignment.TopStart }) {
      Column()
        .width(360)
        .height(360)
        .borderRadius(999)
        .radialGradient({
          center: ['50%', '50%'],
          radius: 180,
          colors: [
            [$r('app.color.page_glow_red'), 0.0],
            [$r('app.color.page_glow_red_end'), 1.0]
          ]
        })
        .position({ x: -120, y: -140 })
        .hitTestBehavior(HitTestMode.None)

      Column()
        .width(340)
        .height(340)
        .borderRadius(999)
        .radialGradient({
          center: ['50%', '50%'],
          radius: 170,
          colors: [
            [$r('app.color.page_glow_white'), 0.0],
            [$r('app.color.page_glow_white_end'), 1.0]
          ]
        })
        .position({ x: '58%', y: '68%' })
        .hitTestBehavior(HitTestMode.None)

      Scroll(this.scroller) {
      Column({ space: 16 }) {
        // 顶部标题栏（二级页显示圆形 ‹ 返回按钮 + 26 号粗体标题）
        Row() {
          if (this.detailPage !== 'main') {
            Button('‹')
              .width(40)
              .height(40)
              .fontSize(24)
              .fontColor($r('app.color.accent'))
              .backgroundColor($r('app.color.surface'))
              .border({ width: '1px', color: $r('app.color.border') })
              .borderRadius(999)
              .shadow({ radius: 10, color: $r('app.color.elevation_1_shadow'), offsetY: 3 })
              .accessibilityText('返回')
              .onClick((): void => {
                this.goBack();
              })
          }
          Text(this.pageTitle())
            .fontSize(26)
            .fontWeight(FontWeight.Bold)
            .fontColor($r('app.color.text_primary'))
            .layoutWeight(1)
            .padding({ left: this.detailPage === 'main' ? 2 : 10 })
        }
        .width('100%')
        .alignItems(VerticalAlign.Center)

        if (this.detailPage === 'main') {
          Text('基础设置')
            .fontSize(13)
            .fontWeight(FontWeight.Bold)
            .fontColor($r('app.color.text_tertiary'))
            .width('100%')
            .padding({ left: 4 })

          if (!this.isWideGrid()) {
            SectionCard() {
              NavRow({
                icon: $r('app.media.ic_display'),
                title: '通用与显示',
                onRowClick: (): void => this.navigateTo('general')
              })
              Divider().color($r('app.color.border')).margin({ left: 68 })
              NavRow({
                icon: $r('app.media.ic_packs'),
                title: '画质与性能',
                onRowClick: (): void => this.navigateTo('graphics')
              })
              Divider().color($r('app.color.border')).margin({ left: 68 })
              NavRow({
                icon: $r('app.media.ic_controller'),
                title: '操控与按键',
                onRowClick: (): void => this.navigateTo('controls')
              })
              Divider().color($r('app.color.border')).margin({ left: 68 })
              NavRow({
                icon: $r('app.media.fm_folder'),
                title: '用户与存档',
                onRowClick: (): void => this.navigateTo('saves')
              })
              Divider().color($r('app.color.border')).margin({ left: 68 })
              NavRow({
                icon: $r('app.media.fm_file'),
                title: '密钥与系统固件',
                onRowClick: (): void => this.navigateTo('keys')
              })
            }

            this.DataMigrationCard()

            Text('信息与支持')
              .fontSize(13)
              .fontWeight(FontWeight.Bold)
              .fontColor($r('app.color.text_tertiary'))
              .width('100%')
              .padding({ left: 4 })

            SectionCard() {
              NavRow({
                icon: $r('app.media.ic_display'),
                title: '设备全面诊断',
                onRowClick: (): void => this.navigateTo('diagnostics')
              })
              Divider().color($r('app.color.border')).margin({ left: 68 })
              NavRow({
                icon: $r('app.media.info_privacy'),
                title: '隐私',
                onRowClick: (): void => this.navigateTo('privacy')
              })
              Divider().color($r('app.color.border')).margin({ left: 68 })
              NavRow({
                icon: $r('app.media.info_guide'),
                title: '使用说明',
                onRowClick: (): void => this.navigateTo('guide')
              })
              Divider().color($r('app.color.border')).margin({ left: 68 })
              NavRow({
                icon: $r('app.media.ic_about'),
                title: '关于 ZheNS',
                onRowClick: (): void => this.navigateTo('about')
              })
              Divider().color($r('app.color.border')).margin({ left: 68 })
              NavRow({
                icon: $r('app.media.ic_support'),
                title: '支持开发者',
                onRowClick: (): void => this.navigateTo('support')
              })
            }
          } else {
            Flex({ wrap: FlexWrap.Wrap, justifyContent: FlexAlign.SpaceBetween }) {
              this.gridNavCard($r('app.media.ic_display'), '通用与显示', 'general')
              this.gridNavCard($r('app.media.ic_packs'), '画质与性能', 'graphics')
              this.gridNavCard($r('app.media.ic_controller'), '操控与按键', 'controls')
              this.gridNavCard($r('app.media.fm_folder'), '用户与存档', 'saves')
              this.gridNavCard($r('app.media.fm_file'), '密钥与系统固件', 'keys')
            }
            .width('100%')

            this.DataMigrationCard()

            Text('信息与支持')
              .fontSize(13)
              .fontWeight(FontWeight.Bold)
              .fontColor($r('app.color.text_tertiary'))
              .width('100%')
              .padding({ left: 4 })

            Flex({ wrap: FlexWrap.Wrap, justifyContent: FlexAlign.SpaceBetween }) {
              this.gridNavCard($r('app.media.ic_display'), '设备全面诊断', 'diagnostics')
              this.gridNavCard($r('app.media.info_privacy'), '隐私', 'privacy')
              this.gridNavCard($r('app.media.info_guide'), '使用说明', 'guide')
              this.gridNavCard($r('app.media.ic_about'), '关于 ZheNS', 'about')
              this.gridNavCard($r('app.media.ic_support'), '支持开发者', 'support')
            }
            .width('100%')
          }

          // 可折叠极客工具分组
          SectionCard() {
            NavRow({
              icon: $r('app.media.ic_packs'),
              title: '极客工具',
              trailingText: this.geekToolsExpanded ? '⌄' : '›',
              onRowClick: (): void => {
                this.geekToolsExpanded = !this.geekToolsExpanded;
              }
            })
            if (this.geekToolsExpanded) {
              Divider().color($r('app.color.border')).margin({ left: 68 })
              GeekToolsPage({
                busy: this.busy,
                onOpenGeekSettings: (): void => this.navigateTo('geekSettings'),
                onOpenStorageDetails: (): void => this.navigateTo('storage')
              })
            }
          }
        } else if (this.detailPage === 'general') {
          if (!this.schemaInSubpage) {
            this.AppIconCard()
          }
          SchemaSettingsPage({
            scope: 'global',
            categoryFilter: 'general',
            title: '通用与显示',
            backRequestSerial: this.schemaBackSerial,
            onSubpageStateChanged: (inSub: boolean): void => {
              this.schemaInSubpage = inSub;
            }
          })
        } else if (this.detailPage === 'graphics') {
          SchemaSettingsPage({
            scope: 'global',
            categoryFilter: 'graphics',
            title: '画质与性能',
            backRequestSerial: this.schemaBackSerial,
            onSubpageStateChanged: (inSub: boolean): void => {
              this.schemaInSubpage = inSub;
            }
          })
        } else if (this.detailPage === 'controls') {
          SchemaSettingsPage({
            scope: 'global',
            categoryFilter: 'controls',
            title: '操控与按键',
            backRequestSerial: this.schemaBackSerial,
            onSubpageStateChanged: (inSub: boolean): void => {
              this.schemaInSubpage = inSub;
            }
          })
        } else if (this.detailPage === 'geekSettings') {
          SchemaSettingsPage({
            scope: 'global',
            categoryFilter: 'geek',
            title: '全部极客设置',
            backRequestSerial: this.schemaBackSerial,
            onSubpageStateChanged: (inSub: boolean): void => {
              this.schemaInSubpage = inSub;
            }
          })
        } else if (this.detailPage === 'saves') {
          UsersSavesPage()
        } else if (this.detailPage === 'keys') {
          KeysPage({
            onKeysUpdated: (): void => {
              this.onLibraryInvalidated();
            }
          })
        } else if (this.detailPage === 'storage') {
          StoragePage()
        } else if (this.detailPage === 'diagnostics') {
          DiagnosticsPage()
        } else if (this.detailPage === 'privacy') {
          PrivacyPage()
        } else if (this.detailPage === 'guide') {
          GuidePage()
        } else if (this.detailPage === 'about') {
          AboutPage({
            onOpenLicenses: (): void => {
              this.navigateTo('licenses');
            },
            onRequestLegacyUi: (): void => {
              this.onRequestLegacyUi();
            }
          })
        } else if (this.detailPage === 'licenses') {
          LicensesPage()
        } else if (this.detailPage === 'support') {
          SupportPage()
        }
      }
      .padding({
        left: 18,
        right: 18,
        top: 18,
        bottom: this.detailPage === 'main' ? 116 : 36
      })
      .width('100%')
      .constraintSize({ maxWidth: this.isWideGrid() ? 920 : 640 })
      .alignItems(HorizontalAlign.Start)
    }
    .width('100%')
    .height('100%')
    .align(Alignment.Top)
    .backgroundColor(Color.Transparent)
    .edgeEffect(EdgeEffect.Spring, { alwaysEnabled: true })
    .onAreaChange((_oldArea: Area, area: Area): void => {
      const w: number = Number.parseFloat(String(area.width));
      const h: number = Number.parseFloat(String(area.height));
      if (Number.isFinite(w) && w > 0) {
        this.panelWidth = w;
      }
      if (Number.isFinite(h) && h > 0) {
        this.panelHeight = h;
      }
    })
    }
    .width('100%')
    .height('100%')
    .backgroundColor($r('app.color.page_background'))
    .clip(true)
  }
}
