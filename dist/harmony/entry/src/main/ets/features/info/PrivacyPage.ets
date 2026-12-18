// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
import { common } from '@kit.AbilityKit';
import { SectionCard } from '../../components/SectionCard';
import { StatusBanner } from '../../components/StatusBanner';
import { exportDiagnosticLogs, ExportLogsResult } from '../../native/NativeBridge';

interface PolicyClause {
  title: string;
  body: string;
}

const OFFLINE_PRIVACY_CLAUSES: PolicyClause[] = [
  {
    title: '一、纯本地离线架构与零数据收集承诺',
    body: 'ZheNS 是一款面向 HarmonyOS 设备的纯本地单机模拟器工具。本应用不设账号注册与登录体系，未申请网络访问权限（ohos.permission.INTERNET），不连接任何远程服务器，不收集姓名、手机号、位置、设备唯一标识符（如 UDID、OAID、序列号、MAC 地址）或剪贴板隐私信息，亦未集成任何第三方统计、分析、崩溃上报或广告 SDK。'
  },
  {
    title: '二、本地文件导入与私有沙箱存储',
    body: '你通过鸿蒙系统文件选择器（DocumentViewPicker）主动选择的游戏文件、主机密钥（prod.keys / title.keys）、系统固件包（.zip）、游戏存档、Mod 与金手指文件，均基于系统单次文件授权读取，并仅保存在本应用本机私有沙箱目录（.scarletnx）中。本应用不会在后台扫描你的公共图库、文档或下载目录，所有本地数据均不会离开你的设备。'
  },
  {
    title: '三、系统权限与硬件能力使用说明',
    body: '1. 加速度传感器（ohos.permission.ACCELEROMETER）与陀螺仪传感器（ohos.permission.GYROSCOPE）：仅在游戏前台运行且体感陀螺仪功能处于启用状态时，实时读取设备角速度与线性加速度，用于本地映射 1P 体感瞄准与姿态输入。传感器采样数据仅在内存中瞬时参与计算，不落盘、不导出、不上传；你可随时在「设置 → 操控」中将「鸿蒙机身体感陀螺仪」设为「关」。\n2. 外接手柄与键盘鼠标输入：仅在本地接收按键、摇杆与指针事件以驱动游戏操控。'
  },
  {
    title: '四、本地诊断日志与用户主动导出',
    body: '为便于排查兼容性或闪退问题，应用会在本机私有沙箱中滚动保留本次与上一次会话的运行日志（最多两次会话，自动覆盖旧记录）。仅当你本人主动点击「导出日志」并通过系统保存面板指定目标位置时，应用才会将运行日志与公开的设备型号、系统版本摘要写入你所选的文件。'
  },
  {
    title: '五、数据管理、撤回同意与彻底清除方式',
    body: '你拥有对本机数据的完整控制权：\n• 可随时在「游戏库」「设置 → 存储空间」「设置 → 用户与存档」中单独移除游戏文件、清理编译缓存或删除存档；\n• 可通过鸿蒙「系统设置 → 应用和元服务 → ZheNS → 存储 → 清空缓存 / 删除数据」一键清空所有沙箱文件并重置隐私同意状态；\n• 卸载本应用后，系统将自动彻底销毁本应用私有沙箱内的全部数据。'
  }
];

@Component
export struct OfflinePrivacyPolicyContent {
  build() {
    SectionCard({ cardPadding: 16 }) {
      Column({ space: 12 }) {
        Row({ space: 10 }) {
          Image($r('app.media.info_privacy'))
            .width(34)
            .height(34)
            .padding(6)
            .fillColor($r('app.color.accent_text'))
            .backgroundColor($r('app.color.accent_surface'))
            .borderRadius(10)
          Column({ space: 2 }) {
            Text('ZheNS 隐私声明与本地数据处理说明')
              .fontSize(16)
              .fontWeight(FontWeight.Bold)
              .fontColor($r('app.color.text_primary'))
            Text('纯离线正式版 · 仅在本机沙箱处理数据')
              .fontSize(12)
              .fontColor($r('app.color.text_tertiary'))
          }
          .layoutWeight(1)
          .alignItems(HorizontalAlign.Start)
        }
        .width('100%')

        ForEach(OFFLINE_PRIVACY_CLAUSES, (clause: PolicyClause, index: number) => {
          Column({ space: 4 }) {
            Text(clause.title)
              .fontSize(14)
              .fontWeight(FontWeight.Bold)
              .fontColor($r('app.color.text_primary'))
              .width('100%')
            Text(clause.body)
              .fontSize(13)
              .lineHeight(20)
              .fontColor($r('app.color.text_secondary'))
              .width('100%')
          }
          .width('100%')
          .padding(12)
          .backgroundColor($r('app.color.surface_subtle'))
          .borderRadius(12)
        }, (_clause: PolicyClause, index: number): string => `policy-clause-${index}`)
      }
      .width('100%')
    }
  }
}

@Component
export struct PrivacyPage {
  @StorageLink('scarletVersion') private versionName: string = '';
  @StorageLink('scarletExecutionPolicyAtStart') private executionPolicyAtStart: string = '';
  @StorageLink('scarletStartupError') private startupError: string = '';
  @StorageLink('scarletImportDiagnostic') private importDiagnostic: string = '';
  @State private exportBusy: boolean = false;
  @State private exportMessage: string = '';
  @State private exportIsError: boolean = false;

  private async handleExportLogs(): Promise<void> {
    if (this.exportBusy) {
      return;
    }
    this.exportBusy = true;
    this.exportMessage = '正在准备导出日志…';
    this.exportIsError = false;
    try {
      const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
      const result: ExportLogsResult = await exportDiagnosticLogs(
        context,
        this.versionName,
        this.executionPolicyAtStart,
        this.startupError,
        this.importDiagnostic
      );
      if (result.cancelled) {
        this.exportMessage = '';
        this.exportIsError = false;
      } else {
        this.exportMessage = result.message;
        this.exportIsError = !result.ok;
      }
    } finally {
      this.exportBusy = false;
    }
  }

  build() {
    Column({ space: 14 }) {
      OfflinePrivacyPolicyContent()

      SectionCard({ cardPadding: 16 }) {
        Column({ space: 12 }) {
          Row({ space: 12 }) {
            Image($r('app.media.info_log_export'))
              .width(38)
              .height(38)
              .padding(7)
              .fillColor($r('app.color.accent_text'))
              .backgroundColor($r('app.color.accent_surface'))
              .borderRadius(12)
            Column({ space: 2 }) {
              Text('诊断日志')
                .fontSize(16)
                .fontWeight(FontWeight.Bold)
                .fontColor($r('app.color.text_primary'))
              Text('导出内容仅包含本次与上一次本地运行会话日志')
                .fontSize(12)
                .fontColor($r('app.color.text_tertiary'))
            }
            .layoutWeight(1)
            .alignItems(HorizontalAlign.Start)
          }
          .width('100%')

          Button(this.exportBusy ? '正在导出…' : '导出日志')
            .width('100%')
            .height(42)
            .fontSize(14)
            .fontWeight(FontWeight.Medium)
            .fontColor($r('app.color.on_accent'))
            .backgroundColor($r('app.color.accent'))
            .borderRadius(999)
            .enabled(!this.exportBusy)
            .onClick((): void => {
              void this.handleExportLogs();
            })

          if (this.exportMessage.length > 0) {
            StatusBanner({
              tone: this.exportIsError ? 'error' : 'info',
              message: this.exportMessage
            })
          }
        }
        .width('100%')
      }
    }
    .width('100%')
  }
}
