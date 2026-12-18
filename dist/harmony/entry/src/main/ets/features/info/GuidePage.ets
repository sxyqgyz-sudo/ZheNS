// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
import { SectionCard } from '../../components/SectionCard';

interface GuideSection {
  title: string;
  body: string;
}

const GUIDE_SECTIONS: GuideSection[] = [
  {
    title: '1. 导入密钥与系统固件',
    body: '运行自备的游戏文件前，需要先安装从自己主机提取的 prod.keys（及可选固件包）。可在首次启动向导或前往「设置 → 密钥与系统固件」直接一键选择导入。'
  },
  {
    title: '2. 导入与管理游戏',
    body: '在「游戏」页点击导入按钮即可直接添加 NSP、XCI、NSZ、XCZ、NRO 等自备游戏文件；长按或打开单游戏详情页还可管理升级补丁、DLC、Mod、金手指与即时存档。'
  },
  {
    title: '3. 智能重编译与兼容运行',
    body: '游戏首次启动时可在应用内后台队列自动完成解包与静态重编译；若当前设备或系统环境限制可执行代码页，ZheNS 将自动切换为纯软件解释器兼容模式运行。'
  },
  {
    title: '4. 游戏内快捷侧边栏',
    body: '进入游戏后，点击屏幕顶部「菜单」胶囊、虚拟手柄主页键、实体手柄 Home 键或执行系统返回手势，即可呼出游戏内快捷侧边栏，实时切换掌机/底座模式、动态帧率、放大滤镜、即时存档与虚拟按键布局。'
  },
  {
    title: '5. 退出游戏返回游戏库',
    body: '在游戏内快捷侧边栏点击「退出到游戏库」，即可安全保存当前进度配置并自动返回 ZheNS 主界面切换其他游戏。'
  }
];

@Component
export struct GuidePage {
  build() {
    Column({ space: 12 }) {
      ForEach(GUIDE_SECTIONS, (item: GuideSection) => {
        SectionCard({ cardPadding: 16 }) {
          Column({ space: 6 }) {
            Text(item.title)
              .fontSize(15)
              .fontWeight(FontWeight.Bold)
              .fontColor($r('app.color.text_primary'))
              .width('100%')
            Text(item.body)
              .fontSize(14)
              .lineHeight(22)
              .fontColor($r('app.color.text_secondary'))
              .width('100%')
          }
          .width('100%')
        }
      }, (item: GuideSection): string => item.title)
    }
    .width('100%')
  }
}
