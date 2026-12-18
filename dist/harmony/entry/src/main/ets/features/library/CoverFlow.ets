// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
import { fileUri } from '@kit.CoreFileKit';
import { SwitchArtwork } from '../../components/SwitchArtwork';
import { formatByteSize, GameEntry, GameState } from '../../native/NativeBridge';
import { CURVE_STANDARD, MOTION_SWITCH, MOTION_SETTLE, SPRING_SETTLE } from '../../theme/Motion';
import { fallbackGlassBlurStyle, LIQUID_GLASS_BUTTON } from '../../theme/LiquidGlass';

@Component
struct CoverFlowCardView {
  @Prop @Watch('onGameChanged') game: GameEntry = {
    id: '',
    path: '',
    title: '',
    titleId: '',
    version: '',
    kind: 'recompiled',
    state: 'ready',
    icon: '',
    recentRank: -1,
    addons: 0,
    hidden: false,
    sizeBytes: 0,
    sourcePath: '',
    activeJobId: 0
  };
  @Prop isSelected: boolean = false;
  @Prop cardWidth: number = 200;
  @Prop cardHeight: number = 200;
  @Prop landscape: boolean = false;
  @Prop scaleValue: number = 1;
  @Prop opacityValue: number = 1;
  @Prop translateX: number = 0;
  @Prop translateY: number = 0;
  @Prop rotateYAngle: number = 0;
  @Prop zIndexValue: number = 1;

  onTap: () => void = (): void => {};
  @State private iconLoadFailed: boolean = false;
  private lastIconPath: string = '';

  private onGameChanged(): void {
    if (this.game.icon !== this.lastIconPath) {
      this.lastIconPath = this.game.icon;
      this.iconLoadFailed = false;
    }
  }

  private resolveIconUri(): string {
    if (this.game.icon.length === 0) {
      return '';
    }
    try {
      return fileUri.getUriFromPath(this.game.icon);
    } catch (_error) {
      return '';
    }
  }

  build() {
    Column({ space: 8 }) {
      Column() {
        Stack({ alignContent: Alignment.Top }) {
          if (this.resolveIconUri().length > 0 && !this.iconLoadFailed) {
            Image(this.resolveIconUri())
              .width('100%')
              .height('100%')
              .objectFit(ImageFit.Cover)
              .borderRadius(22)
              .syncLoad(true)
              .draggable(false)
              .onError((): void => {
                this.iconLoadFailed = true;
              })
          } else {
            SwitchArtwork({
              mode: 'cover',
              title: this.game.title,
              coverFontSize: this.landscape ? 34 : 44
            })
              .width('100%')
              .height('100%')
              .borderRadius(22)
              .clip(true)
          }

          Column()
            .width('100%')
            .height(4)
            .backgroundColor($r('app.color.cartridge_label'))
            .opacity(this.isSelected ? 1 : 0)
            .animation({ duration: MOTION_SWITCH, curve: CURVE_STANDARD })
            .hitTestBehavior(HitTestMode.None)

          Column()
            .width('100%')
            .height('36%')
            .position({ x: 0, y: '64%' })
            .linearGradient({
              angle: 180,
              colors: [
                [$r('app.color.reflection_top'), 0.0],
                [$r('app.color.reflection_end'), 1.0]
              ]
            })
            .opacity(this.isSelected ? 0 : 0.55)
            .animation({ duration: MOTION_SWITCH, curve: CURVE_STANDARD })
            .hitTestBehavior(HitTestMode.None)
        }
        .width('100%')
        .height('100%')
        .borderRadius(22)
        .clip(true)
      }
      .width(this.cardWidth)
      .height(this.cardHeight)
      .borderRadius(24)
      .padding(2)
      .backgroundColor($r('app.color.surface'))
      .border({
        width: '1px',
        color: this.isSelected ? $r('app.color.hairline_highlight') : $r('app.color.border')
      })
      .shadow({
        radius: this.isSelected ? (this.landscape ? 22 : 28) : 14,
        color: this.isSelected ? $r('app.color.artwork_red_glow') : $r('app.color.elevation_2_shadow'),
        offsetY: this.isSelected ? 10 : 5
      })

      Column()
        .width(36)
        .height(3)
        .borderRadius(2)
        .backgroundColor($r('app.color.cartridge_label'))
        .opacity(this.isSelected ? 1 : 0)
        .animation({ duration: MOTION_SWITCH, curve: CURVE_STANDARD })
        .hitTestBehavior(HitTestMode.None)
    }
    .width(this.cardWidth)
    .scale({ x: this.scaleValue, y: this.scaleValue })
    .rotate({
      x: 0,
      y: 1,
      z: 0,
      angle: this.rotateYAngle,
      perspective: 800
    })
    .opacity(this.opacityValue)
    .translate({ x: this.translateX, y: this.translateY })
    .zIndex(this.zIndexValue)
    .onClick((): void => {
      this.onTap();
    })
  }
}

@Component
export struct CoverFlow {
  @Prop @Watch('onGamesChanged') games: GameEntry[] = [];
  @Prop @Watch('onSelectedIndexChanged') selectedIndex: number = 0;
  @Prop busy: boolean = false;
  @Prop landscape: boolean = false;
  @Prop viewportWidth: number = 360;
  @Prop viewportHeight: number = 600;

  onSelectIndex: (index: number) => void = (_index: number): void => {};
  onPrimaryAction: (game: GameEntry) => void = (_game: GameEntry): void => {};
  onOpenSettings: (game: GameEntry) => void = (_game: GameEntry): void => {};
  onOpenMore: (game: GameEntry) => void = (_game: GameEntry): void => {};

  @State private containerHeight: number = 0;
  @State private activeProgress: number = 0;
  private draggingBrowse: boolean = false;
  private browseDragStartProgress: number = 0;

  aboutToAppear(): void {
    this.activeProgress = this.clampedIndex(this.selectedIndex);
  }

  private onGamesChanged(): void {
    this.activeProgress = this.clampedIndex(this.selectedIndex);
  }

  private onSelectedIndexChanged(): void {
    const target: number = this.clampedIndex(this.selectedIndex);
    if (!this.draggingBrowse) {
      this.getUIContext().animateTo({ duration: MOTION_SETTLE, curve: SPRING_SETTLE }, (): void => {
        this.activeProgress = target;
      });
    }
  }

  private clampedIndex(index: number): number {
    if (this.games.length === 0) {
      return 0;
    }
    return Math.max(0, Math.min(this.games.length - 1, Math.floor(index)));
  }

  private currentGame(): GameEntry | undefined {
    if (this.games.length === 0) {
      return undefined;
    }
    return this.games[this.clampedIndex(this.selectedIndex)];
  }

  private cardSize(): number {
    const availH: number = this.containerHeight > 0 ? this.containerHeight : this.viewportHeight - 120;
    if (this.landscape) {
      // 横屏预留顶部信息栏、动作栏与悬浮底栏空间，保证绝不溢出
      const stageBudget: number = availH - 124 - 76;
      const byHeight: number = Math.round(this.viewportHeight * 0.44);
      return Math.max(120, Math.min(236, byHeight, Math.floor(stageBudget)));
    }
    const widthBased: number = Math.round(this.viewportWidth * 0.56);
    const heightBased: number = Math.round((availH - 210) * 0.78);
    return Math.max(164, Math.min(260, Math.min(widthBased, heightBased)));
  }

  private stageHeight(): number {
    return this.cardSize() + 44;
  }

  private overlapStepX(): number {
    return Math.round(this.cardSize() * 0.58);
  }

  private visibleIndices(): number[] {
    const count: number = this.games.length;
    if (count === 0) {
      return [];
    }
    const center: number = Math.round(this.activeProgress);
    const radius: number = this.landscape ? 3 : 2;
    const minIndex: number = Math.max(0, center - radius);
    const maxIndex: number = Math.min(count - 1, center + radius);
    const result: number[] = [];
    for (let i: number = minIndex; i <= maxIndex; i++) {
      result.push(i);
    }
    return result;
  }

  private cardScale(index: number): number {
    const absDelta: number = Math.abs(index - this.activeProgress);
    return Math.max(0.68, 1 - absDelta * 0.14);
  }

  private cardOpacity(index: number): number {
    const absDelta: number = Math.abs(index - this.activeProgress);
    return Math.max(0.42, 1 - absDelta * 0.20);
  }

  private cardTranslateX(index: number): number {
    const delta: number = index - this.activeProgress;
    return delta * this.overlapStepX();
  }

  private cardTranslateY(index: number): number {
    const absDelta: number = Math.abs(index - this.activeProgress);
    if (absDelta < 0.05) {
      return -6;
    }
    return Math.min(10, absDelta * 4);
  }

  private cardRotateY(index: number): number {
    const delta: number = index - this.activeProgress;
    if (Math.abs(delta) < 0.05) {
      return 0;
    }
    // 左侧卡片向内偏转 (+angle)，右侧卡片向内偏转 (-angle)
    const raw: number = -delta * 22;
    return Math.max(-28, Math.min(28, raw));
  }

  private cardZIndex(index: number): number {
    const absDelta: number = Math.abs(index - this.activeProgress);
    return Math.max(1, 100 - Math.round(absDelta * 20));
  }

  private commitBrowseSnap(velocityX: number): void {
    const count: number = this.games.length;
    if (count === 0) {
      return;
    }
    let projected: number = this.activeProgress;
    if (Math.abs(velocityX) > 240) {
      projected += velocityX < 0 ? 0.45 : -0.45;
    }
    const target: number = this.clampedIndex(Math.round(projected));
    this.draggingBrowse = false;
    this.getUIContext().animateTo({ duration: MOTION_SETTLE, curve: SPRING_SETTLE }, (): void => {
      this.activeProgress = target;
    });
    if (target !== this.clampedIndex(this.selectedIndex)) {
      this.onSelectIndex(target);
    }
  }

  private handleCardTap(index: number): void {
    if (this.busy) {
      return;
    }
    const current: number = this.clampedIndex(this.selectedIndex);
    if (index === current) {
      this.onPrimaryAction(this.games[index]);
    } else {
      this.onSelectIndex(index);
    }
  }

  private stateBadgeText(game: GameEntry): string {
    if (game.activeJobId > 0) {
      return '编译中';
    }
    const state: GameState = game.state;
    if (state === 'ready') {
      return '可游玩';
    }
    if (state === 'needsRecompile') {
      return '需重编译';
    }
    if (state === 'sourceMissing') {
      return '源文件缺失';
    }
    return '未重编译';
  }

  private stateBadgeTextColor(game: GameEntry): Resource {
    if (game.activeJobId > 0 || game.state === 'ready') {
      return $r('app.color.accent_text');
    }
    if (game.state === 'sourceMissing') {
      return $r('app.color.error_text');
    }
    return $r('app.color.warning_text');
  }

  private stateBadgeBgColor(game: GameEntry): Resource {
    if (game.activeJobId > 0 || game.state === 'ready') {
      return $r('app.color.accent_surface');
    }
    if (game.state === 'sourceMissing') {
      return $r('app.color.error_surface');
    }
    return $r('app.color.warning_surface');
  }

  private primaryButtonText(game: GameEntry): string {
    if (game.activeJobId > 0) {
      return '查看编译进度';
    }
    if (game.state === 'ready') {
      return '开始游玩';
    }
    if (game.state === 'needsRecompile') {
      return '重新编译';
    }
    if (game.state === 'sourceMissing') {
      return '定位源文件';
    }
    return '准备游戏';
  }

  private titleFontSize(title: string): number {
    if (this.landscape) {
      return title.length > 36 ? 15 : 17;
    }
    if (title.length > 48) {
      return 16;
    }
    if (title.length > 26) {
      return 18;
    }
    return 20;
  }

  @Builder
  private badgeRow(game: GameEntry) {
    Row({ space: 6 }) {
      Text(this.stateBadgeText(game))
        .fontSize(11)
        .fontWeight(FontWeight.Bold)
        .fontColor(this.stateBadgeTextColor(game))
        .padding({ left: 8, right: 8, top: 3, bottom: 3 })
        .backgroundColor(this.stateBadgeBgColor(game))
        .borderRadius(8)

      if (game.version.length > 0) {
        Text(`v${game.version}`)
          .fontSize(11)
          .fontColor($r('app.color.text_secondary'))
          .padding({ left: 7, right: 7, top: 3, bottom: 3 })
          .backgroundColor($r('app.color.surface_subtle'))
          .borderRadius(8)
      }

      if (game.addons > 0) {
        Text(`扩展 +${game.addons}`)
          .fontSize(11)
          .fontColor($r('app.color.text_secondary'))
          .padding({ left: 7, right: 7, top: 3, bottom: 3 })
          .backgroundColor($r('app.color.surface_subtle'))
          .borderRadius(8)
      }

      if (game.sizeBytes > 0) {
        Text(formatByteSize(game.sizeBytes))
          .fontSize(11)
          .fontColor($r('app.color.text_tertiary'))
          .padding({ left: 7, right: 7, top: 3, bottom: 3 })
          .backgroundColor($r('app.color.surface_subtle'))
          .borderRadius(8)
      }
    }
    .justifyContent(FlexAlign.Center)
  }

  @Builder
  private actionBar(game: GameEntry) {
    Row({ space: 10 }) {
      Button(this.primaryButtonText(game))
        .height(this.landscape ? 40 : 44)
        .padding({ left: 22, right: 22 })
        .constraintSize({ minWidth: this.landscape ? 132 : 156 })
        .fontSize(14)
        .fontWeight(FontWeight.Bold)
        .fontColor($r('app.color.on_accent'))
        .backgroundColor($r('app.color.accent'))
        .borderRadius(999)
        .shadow({ radius: 12, color: $r('app.color.artwork_red_glow'), offsetY: 4 })
        .enabled(!this.busy)
        .onClick((): void => {
          this.onPrimaryAction(game);
        })

      Button() {
        Image($r('app.media.ic_settings_gear'))
          .width(20)
          .height(20)
          .fillColor($r('app.color.text_primary'))
      }
      .width(this.landscape ? 40 : 44)
      .height(this.landscape ? 40 : 44)
      .backgroundColor($r('app.color.glass_button_tint'))
      .backgroundBlurStyle(fallbackGlassBlurStyle())
      .border({ width: 1, color: $r('app.color.border') })
      .borderRadius(999)
      .attributeModifier(LIQUID_GLASS_BUTTON)
      .accessibilityText('单游戏设置')
      .enabled(!this.busy)
      .onClick((): void => {
        this.onOpenSettings(game);
      })

      Button('⋯')
        .width(this.landscape ? 40 : 44)
        .height(this.landscape ? 40 : 44)
        .fontSize(20)
        .fontWeight(FontWeight.Bold)
        .fontColor($r('app.color.text_primary'))
        .backgroundColor($r('app.color.glass_button_tint'))
        .backgroundBlurStyle(fallbackGlassBlurStyle())
        .border({ width: 1, color: $r('app.color.border') })
        .borderRadius(999)
        .attributeModifier(LIQUID_GLASS_BUTTON)
        .accessibilityText('更多操作')
        .enabled(!this.busy)
        .onClick((): void => {
          this.onOpenMore(game);
        })
    }
    .justifyContent(FlexAlign.Center)
    .alignItems(VerticalAlign.Center)
  }

  build() {
    Column({ space: this.landscape ? 8 : 14 }) {
      // 3D CoverFlow 舞台
      Stack({ alignContent: Alignment.Center }) {
        Column()
          .width('100%')
          .height('100%')
          .linearGradient({
            angle: 180,
            colors: [
              [$r('app.color.stage_backdrop_start'), 0.0],
              [$r('app.color.stage_backdrop_end'), 1.0]
            ]
          })
          .borderRadius(28)
          .border({ width: '1px', color: $r('app.color.border') })
          .hitTestBehavior(HitTestMode.None)

        ForEach(this.visibleIndices(), (idx: number) => {
          CoverFlowCardView({
            game: this.games[idx],
            isSelected: idx === this.clampedIndex(this.selectedIndex),
            cardWidth: this.cardSize(),
            cardHeight: this.cardSize(),
            landscape: this.landscape,
            scaleValue: this.cardScale(idx),
            opacityValue: this.cardOpacity(idx),
            translateX: this.cardTranslateX(idx),
            translateY: this.cardTranslateY(idx),
            rotateYAngle: this.cardRotateY(idx),
            zIndexValue: this.cardZIndex(idx),
            onTap: (): void => {
              this.handleCardTap(idx);
            }
          })
        }, (idx: number): string => {
          const g: GameEntry | undefined = this.games[idx];
          if (g === undefined) {
            return `empty-${idx}`;
          }
          return `${g.id}:${idx}:${g.icon}:${g.state}:${g.activeJobId}`;
        })
      }
      .width('100%')
      .height(this.stageHeight())
      .clip(false)
      .gesture(
        PanGesture({ direction: PanDirection.Horizontal, distance: 8 })
          .onActionStart((): void => {
            if (this.busy || this.games.length <= 1) {
              return;
            }
            this.draggingBrowse = true;
            this.browseDragStartProgress = this.activeProgress;
          })
          .onActionUpdate((event: GestureEvent): void => {
            if (this.busy || this.games.length <= 1) {
              return;
            }
            const step: number = Math.max(60, this.overlapStepX());
            const raw: number = this.browseDragStartProgress - event.offsetX / step;
            this.activeProgress = Math.max(-0.35, Math.min(this.games.length - 0.65, raw));
          })
          .onActionEnd((event: GestureEvent): void => {
            this.commitBrowseSnap(event.velocityX);
          })
          .onActionCancel((): void => {
            this.commitBrowseSnap(0);
          })
      )

      // 焦点游戏信息与操作卡
      if (this.currentGame() !== undefined) {
        if (this.landscape) {
          Row({ space: 14 }) {
            Column({ space: 6 }) {
              Text((this.currentGame() as GameEntry).title)
                .fontSize(this.titleFontSize((this.currentGame() as GameEntry).title))
                .fontWeight(FontWeight.Bold)
                .fontColor($r('app.color.text_primary'))
                .maxLines(1)
                .textOverflow({ overflow: TextOverflow.Ellipsis })
                .width('100%')

              Row({ space: 6 }) {
                this.badgeRow(this.currentGame() as GameEntry)
              }
              .width('100%')
            }
            .layoutWeight(1)
            .alignItems(HorizontalAlign.Start)

            this.actionBar(this.currentGame() as GameEntry)
          }
          .width('100%')
          .padding({ left: 16, right: 16, top: 10, bottom: 10 })
          .backgroundColor($r('app.color.surface'))
          .linearGradient({
            angle: 180,
            colors: [
              [$r('app.color.sheen_top'), 0.0],
              [$r('app.color.sheen_bottom'), 1.0]
            ]
          })
          .borderRadius(24)
          .border({ width: 1, color: $r('app.color.border') })
          .shadow({ radius: 18, color: $r('app.color.elevation_2_shadow'), offsetY: 6 })
          .alignItems(VerticalAlign.Center)
        } else {
          Column({ space: 10 }) {
            Text((this.currentGame() as GameEntry).title)
              .fontSize(this.titleFontSize((this.currentGame() as GameEntry).title))
              .fontWeight(FontWeight.Bold)
              .fontColor($r('app.color.text_primary'))
              .maxLines(2)
              .textOverflow({ overflow: TextOverflow.Ellipsis })
              .textAlign(TextAlign.Center)
              .width('100%')

            this.badgeRow(this.currentGame() as GameEntry)

            Row() {
              this.actionBar(this.currentGame() as GameEntry)
            }
            .width('100%')
            .justifyContent(FlexAlign.Center)
            .margin({ top: 4 })

            if (this.games.length > 1) {
              Text(`${this.clampedIndex(this.selectedIndex) + 1} / ${this.games.length}`)
                .fontSize(11)
                .fontColor($r('app.color.text_tertiary'))
            }
          }
          .width('100%')
          .padding({ left: 16, right: 16, top: 14, bottom: 14 })
          .backgroundColor($r('app.color.surface'))
          .linearGradient({
            angle: 180,
            colors: [
              [$r('app.color.sheen_top'), 0.0],
              [$r('app.color.sheen_bottom'), 1.0]
            ]
          })
          .borderRadius(24)
          .border({ width: 1, color: $r('app.color.border') })
          .shadow({ radius: 20, color: $r('app.color.elevation_2_shadow'), offsetY: 6 })
          .alignItems(HorizontalAlign.Center)
        }
      }
    }
    .width('100%')
    .layoutWeight(1)
    .justifyContent(FlexAlign.Center)
    .padding({ bottom: this.landscape ? 76 : 98 })
    .onAreaChange((_oldArea: Area, area: Area): void => {
      const h: number = Number.parseFloat(String(area.height));
      if (Number.isFinite(h) && h > 0 && h !== this.containerHeight) {
        this.containerHeight = h;
      }
    })
  }
}
