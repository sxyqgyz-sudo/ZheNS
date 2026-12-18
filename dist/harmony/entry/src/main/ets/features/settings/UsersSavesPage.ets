// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
import { common } from '@kit.AbilityKit';
import { LengthMetrics } from '@kit.ArkUI';
import { fileUri } from '@kit.CoreFileKit';
import { SectionCard } from '../../components/SectionCard';
import { StatusBanner } from '../../components/StatusBanner';
import { SwitchArtwork } from '../../components/SwitchArtwork';
import {
  createSwitchUser,
  deleteSwitchUser,
  fetchSavesList,
  fetchUsersList,
  formatByteSize,
  GameSaveEntry,
  ListSavesResult,
  ListUsersResult,
  renameSwitchUser,
  selectSwitchUser,
  SimpleActionResult,
  SwitchUserEntry,
  updateSwitchUserMii
} from '../../native/NativeBridge';
import { showConfirmDialog, showToastMessage } from '../../services/DialogService';
import {
  exportAllSaves,
  exportGameSave,
  FileActionOutcome,
  OverwriteConfirmInfo,
  pickAndImportAvatar,
  pickAndImportSave
} from '../../services/FilePickerService';

type UsersSavesTab = 'users' | 'saves';
type UserSheetMode = 'none' | 'create' | 'rename' | 'mii';

const MAX_SWITCH_USERS: number = 8;

@Component
export struct UsersSavesPage {
  @State private activeTab: UsersSavesTab = 'users';
  @State private users: SwitchUserEntry[] = [];
  @State private miiNames: string[] = [];
  @State private selectedUserNumber: number = 1;
  @State private usersError: string = '';

  @State private saves: GameSaveEntry[] = [];
  @State private savesUserNickname: string = '';
  @State private savesLoading: boolean = false;
  @State private savesError: string = '';

  @State private busyAction: boolean = false;
  @State private busyText: string = '';

  // 底部 Sheet（新建 / 重命名 / 选择内置 Mii）
  @State private sheetVisible: boolean = false;
  @State private sheetMode: UserSheetMode = 'none';
  @State private editingUser: SwitchUserEntry | undefined = undefined;
  @State private nicknameDraft: string = '';
  @State private nicknameError: string = '';
  @State private avatarRefreshTick: number = 0;

  private alive: boolean = false;

  aboutToAppear(): void {
    this.alive = true;
    this.reloadUsers();
    void this.reloadSaves();
  }

  aboutToDisappear(): void {
    this.alive = false;
  }

  private reloadUsers(): void {
    const res: ListUsersResult = fetchUsersList();
    if (res.ok) {
      this.users = res.users;
      this.miiNames = res.miiNames;
      this.selectedUserNumber = res.selectedNumber;
      this.usersError = '';
    } else {
      this.usersError = res.message.length > 0 ? res.message : '读取用户列表失败。';
    }
  }

  private async reloadSaves(): Promise<void> {
    this.savesLoading = true;
    try {
      const res: ListSavesResult = await fetchSavesList();
      if (!this.alive) {
        return;
      }
      if (res.ok) {
        this.saves = res.saves;
        this.savesUserNickname = res.userNickname;
        this.savesError = '';
      } else {
        this.savesError = res.message.length > 0 ? res.message : '读取存档列表失败。';
      }
    } finally {
      if (this.alive) {
        this.savesLoading = false;
      }
    }
  }

  private fileUriOrEmpty(path: string): string {
    if (path.length === 0) {
      return '';
    }
    try {
      return fileUri.getUriFromPath(path);
    } catch (_err) {
      return '';
    }
  }

  private uidShort(uid: string): string {
    if (uid.length <= 10) {
      return uid;
    }
    return `${uid.slice(0, 8).toUpperCase()}…`;
  }

  private badgeInitial(nickname: string): string {
    const trimmed: string = nickname.trim();
    if (trimmed.length === 0) {
      return 'U';
    }
    return trimmed.slice(0, 1).toUpperCase();
  }

  private handleSelectUser(user: SwitchUserEntry): void {
    if (user.selected) {
      return;
    }
    const res: SimpleActionResult = selectSwitchUser(user.number);
    if (!res.ok) {
      showToastMessage(this.getUIContext(), res.message.length > 0 ? res.message : '切换用户失败。');
      return;
    }
    this.reloadUsers();
    void this.reloadSaves();
    showToastMessage(this.getUIContext(), `已切换当前用户为「${user.nickname}」`);
  }

  private openCreateSheet(): void {
    if (this.users.length >= MAX_SWITCH_USERS) {
      showToastMessage(this.getUIContext(), `最多只能创建 ${MAX_SWITCH_USERS} 位用户。`);
      return;
    }
    this.editingUser = undefined;
    this.nicknameDraft = '';
    this.nicknameError = '';
    this.sheetMode = 'create';
    this.sheetVisible = true;
  }

  private openRenameSheet(user: SwitchUserEntry): void {
    this.editingUser = user;
    this.nicknameDraft = user.nickname;
    this.nicknameError = '';
    this.sheetMode = 'rename';
    this.sheetVisible = true;
  }

  private openMiiSheet(user: SwitchUserEntry): void {
    this.editingUser = user;
    this.sheetMode = 'mii';
    this.sheetVisible = true;
  }

  private closeSheet(): void {
    this.sheetVisible = false;
    this.sheetMode = 'none';
    this.editingUser = undefined;
    this.nicknameError = '';
  }

  private submitNickname(): void {
    const name: string = this.nicknameDraft.trim();
    if (name.length === 0) {
      this.nicknameError = '请输入用户昵称。';
      return;
    }
    if (name.length > 32) {
      this.nicknameError = '昵称长度不能超过 32 个字符。';
      return;
    }
    let res: SimpleActionResult;
    if (this.sheetMode === 'create') {
      res = createSwitchUser(name);
    } else if (this.editingUser !== undefined) {
      res = renameSwitchUser(this.editingUser.number, name);
    } else {
      return;
    }
    if (!res.ok) {
      this.nicknameError = res.message.length > 0 ? res.message : '操作失败。';
      return;
    }
    this.closeSheet();
    this.reloadUsers();
    void this.reloadSaves();
    showToastMessage(this.getUIContext(), res.message.length > 0 ? res.message : '已保存。');
  }

  private handleChooseMii(miiName: string): void {
    if (this.editingUser === undefined) {
      return;
    }
    const res: SimpleActionResult = updateSwitchUserMii(this.editingUser.number, miiName, 'mii');
    if (!res.ok) {
      showToastMessage(this.getUIContext(), res.message.length > 0 ? res.message : '设置内置头像失败。');
      return;
    }
    this.closeSheet();
    this.reloadUsers();
    showToastMessage(this.getUIContext(), `已更新为内置头像「${miiName}」`);
  }

  private async handleImportAvatar(user: SwitchUserEntry): Promise<void> {
    if (this.busyAction) {
      return;
    }
    this.busyAction = true;
    this.busyText = '正在处理并导入自定义头像…';
    try {
      const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
      const outcome: FileActionOutcome = await pickAndImportAvatar(context, user.number);
      if (!this.alive) {
        return;
      }
      if (!outcome.cancelled) {
        showToastMessage(this.getUIContext(), outcome.message);
        if (outcome.ok) {
          this.avatarRefreshTick++;
          this.reloadUsers();
        }
      }
    } finally {
      if (this.alive) {
        this.busyAction = false;
        this.busyText = '';
      }
    }
  }

  private confirmDeleteUser(user: SwitchUserEntry): void {
    if (this.users.length <= 1) {
      showToastMessage(this.getUIContext(), '至少需要保留 1 位用户。');
      return;
    }
    showConfirmDialog(
      this.getUIContext(),
      '删除用户',
      `确定删除用户「${user.nickname}」？该用户的 Switch 存档目录将被一并清理。`,
      '确认删除',
      (): void => {
        const res: SimpleActionResult = deleteSwitchUser(user.number);
        if (!res.ok) {
          showToastMessage(this.getUIContext(), res.message.length > 0 ? res.message : '删除用户失败。');
          return;
        }
        this.reloadUsers();
        void this.reloadSaves();
        showToastMessage(this.getUIContext(), res.message.length > 0 ? res.message : '用户已删除。');
      },
      true
    );
  }

  private confirmOverwriteSave(info: OverwriteConfirmInfo): Promise<boolean> {
    return new Promise<boolean>((resolve: (value: boolean) => void): void => {
      const titlesHint: string = info.titles.length > 0 ? `\n涉及游戏：${info.titles.join('、')}` : '';
      const msg: string = info.message.length > 0
        ? `${info.message}${titlesHint}\n旧存档将自动备份到回收站。`
        : `目标已有 ${info.existingCount} 份存档，覆盖前旧存档将自动备份到回收站。确认继续？${titlesHint}`;
      showConfirmDialog(
        this.getUIContext(),
        '覆盖已有存档',
        msg,
        '确认覆盖',
        (): void => resolve(true),
        true,
        '取消',
        (): void => resolve(false)
      );
    });
  }

  private async handleExportAllSaves(): Promise<void> {
    if (this.busyAction) {
      return;
    }
    this.busyAction = true;
    this.busyText = '正在导出当前用户的全部存档…';
    try {
      const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
      const outcome: FileActionOutcome = await exportAllSaves(context);
      if (this.alive && !outcome.cancelled) {
        showToastMessage(this.getUIContext(), outcome.message);
      }
    } finally {
      if (this.alive) {
        this.busyAction = false;
        this.busyText = '';
      }
    }
  }

  private async handleImportSave(gamePath?: string): Promise<void> {
    if (this.busyAction) {
      return;
    }
    this.busyAction = true;
    this.busyText = '正在导入游戏存档…';
    try {
      const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
      const outcome: FileActionOutcome = await pickAndImportSave(
        context,
        gamePath,
        (info: OverwriteConfirmInfo): Promise<boolean> => this.confirmOverwriteSave(info)
      );
      if (!this.alive) {
        return;
      }
      if (!outcome.cancelled) {
        showToastMessage(this.getUIContext(), outcome.message);
        if (outcome.ok) {
          void this.reloadSaves();
        }
      }
    } finally {
      if (this.alive) {
        this.busyAction = false;
        this.busyText = '';
      }
    }
  }

  private async handleExportSingleSave(save: GameSaveEntry): Promise<void> {
    if (this.busyAction) {
      return;
    }
    if (save.gamePath.length === 0) {
      showToastMessage(this.getUIContext(), '该存档对应游戏尚未安装，请使用上方「导出全部存档」。');
      return;
    }
    this.busyAction = true;
    this.busyText = `正在导出《${save.gameTitle}》存档…`;
    try {
      const context = this.getUIContext().getHostContext() as common.UIAbilityContext;
      const outcome: FileActionOutcome = await exportGameSave(context, save.gamePath, save.gameTitle);
      if (this.alive && !outcome.cancelled) {
        showToastMessage(this.getUIContext(), outcome.message);
      }
    } finally {
      if (this.alive) {
        this.busyAction = false;
        this.busyText = '';
      }
    }
  }

  @Builder
  private userActionMenu(user: SwitchUserEntry) {
    Menu() {
      MenuItem({ content: '修改昵称' })
        .onClick((): void => this.openRenameSheet(user))
      MenuItem({ content: '选择内置 Mii 头像' })
        .onClick((): void => this.openMiiSheet(user))
      MenuItem({ content: '导入自定义头像' })
        .onClick((): void => {
          void this.handleImportAvatar(user);
        })
      if (this.users.length > 1) {
        MenuItem({ content: '删除用户' })
          .contentFontColor($r('app.color.destructive'))
          .onClick((): void => this.confirmDeleteUser(user))
      }
    }
  }

  @Builder
  private UserSheetBuilder() {
    Column({ space: 14 }) {
      Row() {
        Text(
          this.sheetMode === 'create'
            ? '新建用户'
            : (this.sheetMode === 'rename' ? '修改昵称' : '选择内置 Mii 头像')
        )
          .fontSize(18)
          .fontWeight(FontWeight.Bold)
          .fontColor($r('app.color.text_primary'))
          .layoutWeight(1)
        Button('关闭')
          .height(32)
          .fontSize(13)
          .fontColor($r('app.color.text_secondary'))
          .backgroundColor($r('app.color.surface_subtle'))
          .borderRadius(16)
          .onClick((): void => this.closeSheet())
      }
      .width('100%')

      if (this.sheetMode === 'create' || this.sheetMode === 'rename') {
        TextInput({ text: this.nicknameDraft, placeholder: '输入用户昵称（最多 32 字）' })
          .width('100%')
          .height(46)
          .fontSize(15)
          .backgroundColor($r('app.color.surface_subtle'))
          .borderRadius(14)
          .onChange((val: string): void => {
            this.nicknameDraft = val;
            this.nicknameError = '';
          })
        if (this.nicknameError.length > 0) {
          Text(this.nicknameError)
            .fontSize(12)
            .fontColor($r('app.color.destructive'))
            .width('100%')
        }
        Button(this.sheetMode === 'create' ? '创建用户' : '保存昵称')
          .width('100%')
          .height(44)
          .fontSize(15)
          .fontWeight(FontWeight.Medium)
          .fontColor($r('app.color.on_accent'))
          .backgroundColor($r('app.color.accent'))
          .borderRadius(999)
          .onClick((): void => this.submitNickname())
      } else if (this.sheetMode === 'mii') {
        if (this.miiNames.length === 0) {
          StatusBanner({ tone: 'info', message: '暂无可用的内置 Mii 列表。' })
        } else {
          Scroll() {
            Column({ space: 8 }) {
              ForEach(this.miiNames, (name: string) => {
                Row() {
                  Text(name)
                    .fontSize(15)
                    .fontWeight(
                      this.editingUser !== undefined &&
                        this.editingUser.pictureMode === 'mii' &&
                        this.editingUser.miiName === name
                        ? FontWeight.Bold
                        : FontWeight.Medium
                    )
                    .fontColor(
                      this.editingUser !== undefined &&
                        this.editingUser.pictureMode === 'mii' &&
                        this.editingUser.miiName === name
                        ? $r('app.color.accent_text')
                        : $r('app.color.text_primary')
                    )
                    .layoutWeight(1)
                  if (
                    this.editingUser !== undefined &&
                    this.editingUser.pictureMode === 'mii' &&
                    this.editingUser.miiName === name
                  ) {
                    Text('✓')
                      .fontSize(18)
                      .fontWeight(FontWeight.Bold)
                      .fontColor($r('app.color.accent'))
                  }
                }
                .width('100%')
                .padding({ left: 14, right: 14, top: 12, bottom: 12 })
                .backgroundColor(
                  this.editingUser !== undefined &&
                    this.editingUser.pictureMode === 'mii' &&
                    this.editingUser.miiName === name
                    ? $r('app.color.accent_surface')
                    : $r('app.color.surface_subtle')
                )
                .borderRadius(14)
                .onClick((): void => this.handleChooseMii(name))
              }, (name: string) => name)
            }
            .width('100%')
            .padding({ bottom: 16 })
          }
          .layoutWeight(1)
          .scrollBar(BarState.Auto)
        }
      }
    }
    .width('100%')
    .height('100%')
    .padding({ left: 20, right: 20, top: 16, bottom: 20 })
    .backgroundColor($r('app.color.surface'))
  }

  @Builder
  private UserCard(user: SwitchUserEntry) {
    Row({ space: 12 }) {
      // 头像：自定义 JPEG 或红白首字徽章
      if (user.pictureMode === 'file' && this.fileUriOrEmpty(user.picturePath).length > 0) {
        Image(this.fileUriOrEmpty(user.picturePath))
          .width(48)
          .height(48)
          .borderRadius(24)
          .objectFit(ImageFit.Cover)
          .border({
            width: user.selected ? 2 : 1,
            color: user.selected ? $r('app.color.accent') : $r('app.color.border')
          })
      } else {
        Column() {
          Text(this.badgeInitial(user.nickname))
            .fontSize(20)
            .fontWeight(FontWeight.Bold)
            .fontColor(user.selected ? $r('app.color.on_accent') : $r('app.color.accent_text'))
        }
        .width(48)
        .height(48)
        .borderRadius(24)
        .justifyContent(FlexAlign.Center)
        .alignItems(HorizontalAlign.Center)
        .backgroundColor(user.selected ? $r('app.color.accent') : $r('app.color.surface_subtle'))
        .border({
          width: '1px',
          color: user.selected ? $r('app.color.accent') : $r('app.color.border')
        })
      }

      Column({ space: 4 }) {
        Row({ space: 8 }) {
          Text(user.nickname)
            .fontSize(16)
            .fontWeight(FontWeight.Bold)
            .fontColor($r('app.color.text_primary'))
            .maxLines(1)
            .textOverflow({ overflow: TextOverflow.Ellipsis })
          if (user.selected) {
            Text('当前使用')
              .fontSize(11)
              .fontWeight(FontWeight.Bold)
              .fontColor($r('app.color.accent_text'))
              .padding({ left: 8, right: 8, top: 2, bottom: 2 })
              .backgroundColor($r('app.color.accent_surface'))
              .borderRadius(999)
          }
        }
        .alignItems(VerticalAlign.Center)

        Row({ space: 8 }) {
          if (user.uid.length > 0) {
            Text(`UID ${this.uidShort(user.uid)}`)
              .fontSize(12)
              .fontColor($r('app.color.text_tertiary'))
          }
          if (user.pictureMode === 'mii' && user.miiName.length > 0) {
            Text(`Mii · ${user.miiName}`)
              .fontSize(12)
              .fontColor($r('app.color.text_tertiary'))
          } else if (user.pictureMode === 'file') {
            Text('自定义头像')
              .fontSize(12)
              .fontColor($r('app.color.text_tertiary'))
          }
        }
      }
      .layoutWeight(1)
      .alignItems(HorizontalAlign.Start)

      Button('⋯')
        .width(38)
        .height(38)
        .fontSize(18)
        .fontWeight(FontWeight.Bold)
        .fontColor($r('app.color.text_secondary'))
        .backgroundColor($r('app.color.surface_subtle'))
        .borderRadius(19)
        .accessibilityText(`管理用户 ${user.nickname}`)
        .bindMenu(this.userActionMenu(user))
    }
    .width('100%')
    .padding(14)
    .backgroundColor($r('app.color.surface'))
    .borderRadius(20)
    .border({
      width: user.selected ? 1.5 : 1,
      color: user.selected ? $r('app.color.accent') : $r('app.color.border')
    })
    .shadow({ radius: 14, color: $r('app.color.elevation_1_shadow'), offsetY: 4 })
    .onClick((): void => this.handleSelectUser(user))
  }

  build() {
    Column({ space: 14 }) {
      // 分段切换：用户档案 / 游戏存档
      Row({ space: 4 }) {
        Button(`用户档案 (${this.users.length}/${MAX_SWITCH_USERS})`)
          .layoutWeight(1)
          .height(38)
          .fontSize(14)
          .fontWeight(this.activeTab === 'users' ? FontWeight.Bold : FontWeight.Medium)
          .fontColor(this.activeTab === 'users' ? $r('app.color.on_accent') : $r('app.color.text_secondary'))
          .backgroundColor(this.activeTab === 'users' ? $r('app.color.accent') : Color.Transparent)
          .borderRadius(999)
          .onClick((): void => {
            this.activeTab = 'users';
          })

        Button(`游戏存档 (${this.saves.length})`)
          .layoutWeight(1)
          .height(38)
          .fontSize(14)
          .fontWeight(this.activeTab === 'saves' ? FontWeight.Bold : FontWeight.Medium)
          .fontColor(this.activeTab === 'saves' ? $r('app.color.on_accent') : $r('app.color.text_secondary'))
          .backgroundColor(this.activeTab === 'saves' ? $r('app.color.accent') : Color.Transparent)
          .borderRadius(999)
          .onClick((): void => {
            this.activeTab = 'saves';
            void this.reloadSaves();
          })
      }
      .width('100%')
      .padding(4)
      .backgroundColor($r('app.color.surface'))
      .borderRadius(999)
      .border({ width: '1px', color: $r('app.color.border') })

      if (this.busyAction && this.busyText.length > 0) {
        Row({ space: 8 }) {
          LoadingProgress().width(18).height(18).color($r('app.color.accent'))
          Text(this.busyText)
            .fontSize(13)
            .fontColor($r('app.color.accent_text'))
        }
        .width('100%')
        .padding({ left: 14, right: 14, top: 10, bottom: 10 })
        .backgroundColor($r('app.color.accent_surface'))
        .borderRadius(14)
      }

      if (this.activeTab === 'users') {
        Row() {
          Text('点击用户卡片切换当前档案')
            .fontSize(13)
            .fontColor($r('app.color.text_tertiary'))
            .layoutWeight(1)
          Button('新建用户')
            .height(34)
            .padding({ left: 14, right: 14 })
            .fontSize(13)
            .fontWeight(FontWeight.Medium)
            .fontColor($r('app.color.on_accent'))
            .backgroundColor($r('app.color.accent'))
            .borderRadius(999)
            .enabled(this.users.length < MAX_SWITCH_USERS && !this.busyAction)
            .onClick((): void => this.openCreateSheet())
        }
        .width('100%')
        .alignItems(VerticalAlign.Center)

        if (this.usersError.length > 0) {
          StatusBanner({ tone: 'error', title: '读取失败', message: this.usersError })
        } else if (this.users.length === 0) {
          StatusBanner({ tone: 'info', message: '暂无用户档案，可点击右上角新建用户。' })
        } else {
          Column({ space: 10 }) {
            ForEach(this.users, (user: SwitchUserEntry) => {
              this.UserCard(user)
            }, (user: SwitchUserEntry) => `${user.number}_${user.uid}_${user.nickname}_${user.pictureMode}_${this.avatarRefreshTick}`)
          }
          .width('100%')
        }
      } else {
        // 顶部存档批量操作卡
        SectionCard({ cardPadding: 14 }) {
          Column({ space: 10 }) {
            Text(this.savesUserNickname.length > 0 ? `当前用户：${this.savesUserNickname}` : '当前用户游戏存档')
              .fontSize(14)
              .fontWeight(FontWeight.Bold)
              .fontColor($r('app.color.text_primary'))
              .width('100%')
            Row({ space: 10 }) {
              Button('导出全部存档 (.zip)')
                .layoutWeight(1)
                .height(40)
                .fontSize(13)
                .fontWeight(FontWeight.Medium)
                .fontColor($r('app.color.on_accent'))
                .backgroundColor($r('app.color.accent'))
                .borderRadius(999)
                .enabled(!this.busyAction)
                .onClick((): void => {
                  void this.handleExportAllSaves();
                })

              Button('导入存档 (.zip)')
                .layoutWeight(1)
                .height(40)
                .fontSize(13)
                .fontWeight(FontWeight.Medium)
                .fontColor($r('app.color.accent_text'))
                .backgroundColor($r('app.color.accent_surface'))
                .borderRadius(999)
                .enabled(!this.busyAction)
                .onClick((): void => {
                  void this.handleImportSave();
                })
            }
            .width('100%')
          }
          .width('100%')
        }

        if (this.savesLoading) {
          Row({ space: 8 }) {
            LoadingProgress().width(20).height(20).color($r('app.color.accent'))
            Text('正在扫描存档…')
              .fontSize(13)
              .fontColor($r('app.color.text_secondary'))
          }
          .width('100%')
          .padding(18)
          .justifyContent(FlexAlign.Center)
        } else if (this.savesError.length > 0) {
          StatusBanner({ tone: 'error', title: '读取失败', message: this.savesError })
        } else if (this.saves.length === 0) {
          StatusBanner({ tone: 'info', message: '当前用户暂无 Switch 游戏存档。' })
        } else {
          SectionCard() {
            ForEach(this.saves, (save: GameSaveEntry, idx: number) => {
              if (idx > 0) {
                Divider().color($r('app.color.border')).margin({ left: 16 })
              }
              Row({ space: 12 }) {
                if (this.fileUriOrEmpty(save.icon).length > 0) {
                  Image(this.fileUriOrEmpty(save.icon))
                    .width(46)
                    .height(46)
                    .borderRadius(12)
                    .objectFit(ImageFit.Cover)
                } else {
                  SwitchArtwork({ mode: 'cover', title: save.gameTitle, coverFontSize: 18 })
                    .width(46)
                    .height(46)
                    .borderRadius(12)
                    .clip(true)
                }

                Column({ space: 3 }) {
                  Text(save.gameTitle)
                    .fontSize(15)
                    .fontWeight(FontWeight.Medium)
                    .fontColor($r('app.color.text_primary'))
                    .maxLines(1)
                    .textOverflow({ overflow: TextOverflow.Ellipsis })
                  Text(`${save.titleId} · ${formatByteSize(save.bytes)}`)
                    .fontSize(12)
                    .fontColor($r('app.color.text_tertiary'))
                    .maxLines(1)
                }
                .layoutWeight(1)
                .alignItems(HorizontalAlign.Start)

                Row({ space: 6 }) {
                  Button('导出')
                    .height(30)
                    .padding({ left: 10, right: 10 })
                    .fontSize(12)
                    .fontColor($r('app.color.accent_text'))
                    .backgroundColor($r('app.color.accent_surface'))
                    .borderRadius(15)
                    .enabled(!this.busyAction)
                    .onClick((): void => {
                      void this.handleExportSingleSave(save);
                    })
                  Button('导入')
                    .height(30)
                    .padding({ left: 10, right: 10 })
                    .fontSize(12)
                    .fontColor($r('app.color.text_secondary'))
                    .backgroundColor($r('app.color.surface_subtle'))
                    .borderRadius(15)
                    .enabled(!this.busyAction)
                    .onClick((): void => {
                      void this.handleImportSave(save.gamePath.length > 0 ? save.gamePath : undefined);
                    })
                }
              }
              .width('100%')
              .padding({ left: 14, right: 14, top: 12, bottom: 12 })
              .alignItems(VerticalAlign.Center)
            }, (save: GameSaveEntry) => `${save.titleId}_${save.bytes}`)
          }
        }
      }
    }
    .width('100%')
    .bindSheet($$this.sheetVisible, this.UserSheetBuilder(), {
      height: this.sheetMode === 'mii' ? SheetSize.LARGE : SheetSize.MEDIUM,
      radius: LengthMetrics.vp(28),
      dragBar: true,
      showClose: false,
      backgroundColor: $r('app.color.surface'),
      onDisappear: (): void => {
        this.sheetMode = 'none';
        this.editingUser = undefined;
      }
    })
  }
}
