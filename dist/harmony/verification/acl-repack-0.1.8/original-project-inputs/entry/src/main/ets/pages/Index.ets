// Adapted from SDL's openharmony-project; the launcher renders through SDL.
import { common } from '@kit.AbilityKit';
import { BusinessError, deviceInfo } from '@kit.BasicServicesKit';
import { fileIo, picker } from '@kit.CoreFileKit';
import native from 'libmain.so';

@Entry
@Component
struct Index {
  @StorageLink('scarletStartupError') private startupError: string = '';
  @StorageLink('scarletImportState') private importState: string = '';
  @StorageLink('scarletImportDiagnostic') private importDiagnostic: string = '';
  @StorageLink('scarletVersion') private versionName: string = '';
  @State private libraryStarted: boolean = false;
  @State private exportBusy: boolean = false;
  @State private exportState: string = '';

  private diagnosticHeader(): string {
    let summary: string = `Application version: ${this.versionName}\nArkTS startup error: ${this.startupError || '(none)'}\n`;
    // Keep the environment and the latest picker result separately bounded so a
    // long provider error cannot hide the model/OS or overflow the NAPI limit.
    summary += `Last file import (current process only): ${this.importDiagnostic.replace(/\u0000/g, '').slice(0, 500)}\n`;
    try {
      summary += `Device type: ${deviceInfo.deviceType}\nModel: ${deviceInfo.productModel}\n`;
      summary += `Market name: ${deviceInfo.marketName}\nOS: ${deviceInfo.osFullName}\n`;
      summary += `SDK API: ${deviceInfo.sdkApiVersion}\n`;
    } catch (error) {
      summary += 'Public device information unavailable.\n';
    }
    // No serial number, UDID or account identifiers. This bounded text also fits
    // the native 4096-byte buffer even if all 1000 UTF-16 units need 3 UTF-8 bytes.
    return summary.replace(/\u0000/g, '').slice(0, 1000);
  }

  private async exportLogs(): Promise<void> {
    if (this.exportBusy) {
      return;
    }
    this.exportBusy = true;
    this.exportState = '';
    let file: fileIo.File | undefined = undefined;
    try {
      const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
      const options = new picker.DocumentSaveOptions();
      const stamp: string = new Date().toISOString().replace(/[-:.]/g, '').slice(0, 15);
      options.newFileNames = [`ScarletNX-${stamp}.txt`];
      options.fileSuffixChoices = ['文本日志|.txt'];
      const documentPicker = new picker.DocumentViewPicker(context);
      const uris: string[] = await documentPicker.save(options);
      if (uris.length === 0) {
        return;
      }
      // Native validates the destination against its log inputs before it
      // truncates the file. Opening here must preserve that protection.
      file = await fileIo.open(uris[0], fileIo.OpenMode.WRITE_ONLY);
      this.exportState = '正在导出日志…';
      const bytes: number = await native.exportLogs(file.fd, this.diagnosticHeader());
      this.exportState = `日志已导出（${Math.ceil(bytes / 1024)} KB），可在所选位置查看。`;
    } catch (error) {
      const problem = error as BusinessError;
      this.exportState = `导出失败：${problem.message || '未知错误'}`.slice(0, 180);
    } finally {
      if (file !== undefined) {
        try {
          await fileIo.close(file);
        } catch (error) {
          const problem = error as BusinessError;
          this.exportState = `关闭导出文件失败：${problem.message || '未知错误'}`.slice(0, 180);
        }
      }
      this.exportBusy = false;
    }
  }

  build() {
    Stack({ alignContent: Alignment.Bottom }) {
      if (this.startupError.length === 0 && this.libraryStarted) {
        XComponent({ id: 'SDL_XComponent', type: XComponentType.SURFACE, libraryname: 'SDL3' })
          .id('SDL_XComponent')
          .width('100%')
          .height('100%')
      } else if (this.startupError.length > 0) {
        Column({ space: 16 }) {
          Text('ScarletNX 启动失败')
            .fontSize(24)
            .fontWeight(FontWeight.Bold)
            .fontColor(Color.White)
          Text(this.startupError)
            .fontSize(16)
            .fontColor(Color.White)
            .copyOption(CopyOptions.InApp)
          Text('请保留错误信息，并检查安装包与系统版本是否匹配。')
            .fontSize(14)
            .fontColor('#B9B9C4')
        }
        .justifyContent(FlexAlign.Center)
        .alignItems(HorizontalAlign.Start)
        .padding(32)
        .width('100%')
        .height('100%')
        .backgroundColor('#141418')
      } else {
        // Keep the SDL surface uncreated until the user starts the library.
        // A new process can export the previous session before trying again.
        Column({ space: 18 }) {
          Image($r('app.media.app_icon'))
            .width(72)
            .height(72)
          Text('ScarletNX')
            .fontSize(32)
            .fontWeight(FontWeight.Bold)
            .fontColor(Color.White)
          Text(`鸿蒙实验版 ${this.versionName}`)
            .fontSize(14)
            .fontColor('#B9B9C4')
          Button('进入游戏库')
            .height(44)
            .fontSize(18)
            .padding({ left: 28, right: 28 })
            .backgroundColor('#C92B48')
            .enabled(!this.exportBusy)
            .onClick((): void => {
              this.libraryStarted = true;
            })
          Text('若上次异常退出，可先导出日志。')
            .fontSize(14)
            .fontColor('#B9B9C4')
        }
        .justifyContent(FlexAlign.Center)
        .alignItems(HorizontalAlign.Center)
        .padding(32)
        .width('100%')
        .height('100%')
        .backgroundColor('#141418')
      }
      if (this.importState.length > 0) {
        Text(this.importState)
          .fontSize(14)
          .fontColor(Color.White)
          .padding(12)
          .backgroundColor('#DD24242C')
          .borderRadius(8)
          .margin({ left: 20, right: 20, bottom: 16 })
          .hitTestBehavior(HitTestMode.None)
      }
      // A compact control at the top center leaves the side sticks and face
      // buttons clear. It remains reachable over SDL and the startup error page.
      Column({ space: 4 }) {
        Button(this.exportBusy ? '正在导出…' : '导出日志')
          .height(28)
          .fontSize(12)
          .fontColor(Color.White)
          .padding({ left: 12, right: 12 })
          .backgroundColor('#CC292932')
          .borderRadius(14)
          .enabled(!this.exportBusy)
          .onClick((): void => {
            this.exportLogs();
          })
        if (this.exportState.length > 0) {
          Text(this.exportState)
            .fontSize(12)
            .fontColor(Color.White)
            .padding(8)
            .backgroundColor('#DD292932')
            .borderRadius(6)
            .constraintSize({ maxWidth: 340 })
            .copyOption(CopyOptions.InApp)
            .onClick((): void => {
              if (!this.exportBusy) {
                this.exportState = '';
              }
            })
        }
      }
      .align(Alignment.Top)
      .margin({ top: 4 })
    }
    .width('100%')
    .height('100%')
  }
}
