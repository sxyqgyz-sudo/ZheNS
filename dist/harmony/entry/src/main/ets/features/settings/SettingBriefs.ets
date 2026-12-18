// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors

export const SETTING_BRIEF_BY_KEY: Record<string, string> = {
  'docked': '切换主机底座 TV 模式或掌机 720p 模式',
  'language': '设置游戏内界面与字幕语言',
  'stats': '在画面角落实时显示帧率与性能统计',
  'stats_corner': '选择性能统计悬浮框的显示角落',
  'log': '开启运行日志输出，便于排障反馈',
  'resolution': '按倍率缩放游戏 3D 内部渲染分辨率',
  'internal_resolution': '设定超分前的内部渲染分辨率档位',
  'render_upscaler': '选择游戏内置超分或时间抗锯齿后端',
  'render_anti_aliasing': '控制游戏内部 3D 画面的抗锯齿方式',
  'upscaler': '选择窗口画面放大与鸿蒙 AI 超分算法',
  'upscaler_sharpness': '调节超分画面的锐化清晰程度',
  'upscaler_target': '限制超分输出的最大目标分辨率',
  'anti_aliasing': '开启后处理抗锯齿以平滑画面锯齿',
  'shadows': '调节阴影质量，在画质与性能间平衡',
  'vsync': '开启垂直同步以减少画面撕裂',
  'frame_pacing': '控制帧呈现节拍，减少微卡顿',
  'anisotropy': '提升斜视角地面与墙面纹理清晰度',
  'volume': '调节游戏整体音频输出音量',
  'fps_limit': '设定帧率上限（部分游戏会随之变速）',
  'botw_dynamic_fps': '旷野之息 1.6.0 动态帧速，保持正常倍速',
  'game_dynamic_fps': '内置动态帧率补丁，切换 30/45/60 帧且保持正常倍速',
  'game_native_res': '降低游戏内部 3D 渲染比例，UI 保持清晰，适合配超分提帧',
  'ohos_frame_gen': '通过鸿蒙 NPU AI 插帧提升画面流畅度',
  'frame_rate': '由游戏模块控制的目标帧率（保持常速）',
  'async_pipelines': '异步编译着色器，显著减少游玩卡顿',
  'controls': '控制屏幕虚拟手柄按键的显示策略',
  'controls_scale': '调节屏幕虚拟按键的整体大小',
  'touch': '将屏幕触摸映射为主机触摸屏输入',
  'gamepad_swap_ab': '交换手柄 A/B 确认与取消键位置',
  'gamepad_deadzone': '调节手柄摇杆死区，防止轻微漂移',
  'gamepad_rumble': '开启或关闭手柄震动反馈',
  'user_uid': '选择当前游玩所使用的主机用户存档',
  'microphone': '选择提供给游戏使用的麦克风输入设备',
  'mic_noise_reduction': '设置麦克风录音的降噪处理算法',
  'tv_refresh_rate': '设置告知游戏的 TV 显示器刷新率',
  'tv_resolution': '设置告知游戏的 TV 模式输出分辨率',
  'fullscreen': '控制启动游戏时是否默认全屏显示',
  'transition_screen': '切换合集子游戏时显示加载过渡画面',
  'showcase': '在画面角落叠加手柄按键输入与帧率',
  'showcase_corner': '选择按键展示悬浮框的显示角落',
  'state_slots': '设置即时存档可用的槽位数量',
  'state_auto_backup': '读档前自动备份当前进度，支持撤销',
  'save_layout': '选择游戏存档统一存放或分游戏存放',
  'memory_gb': '设定分配给游戏可见的虚拟内存容量',
  'memory_fit_mode': '按设备可用内存自动适配扩展内存上限',
  'emulated_cores_mode': '控制模拟 CPU 核心线程数，平衡帧率与发热',
  'ohos_occlusion_queries': '启用硬件遮挡查询，修复部分游戏光效穿透',
  'ohos_strict_cache_check': '强制严格校验纹理缓存，修复贴图不刷新',
  'vk_submit_every': '控制 Vulkan 命令提交批次，平衡帧率与残影',
  'cpu_backend': '切换 64 位高速重编译或零权限纯软件解释器',
  'ohos_motion_gyro': '关 / 自动（仅无外接手柄时） / 始终启用机身陀螺仪'
};

function stripTrailingPunctuation(text: string): string {
  let out: string = text;
  const puncts: string = '。；！？.;：,，、 ';
  while (out.length > 0 && puncts.indexOf(out.charAt(out.length - 1)) >= 0) {
    out = out.substring(0, out.length - 1);
  }
  return out.trim();
}

function extractBriefFromHelp(fullHelp: string): string {
  let text: string = fullHelp.replace(/\r\n/g, '\n').replace(/\r/g, '\n');
  text = text.replace(/\n+/g, ' ');
  text = text.trim();
  if (text.length === 0) {
    return '';
  }
  text = text.replace(/^[01]\s*=\s*/, '').trim();
  if (text.length === 0) {
    return '';
  }
  const enumIdx: number = text.search(/[：:]\s*[01]/);
  if (enumIdx >= 4) {
    return stripTrailingPunctuation(text.substring(0, enumIdx));
  }
  let cut: number = -1;
  const marks: string[] = ['。', '；', '！', '？'];
  for (let i: number = 0; i < marks.length; i++) {
    const idx: number = text.indexOf(marks[i]);
    if (idx >= 0 && (cut < 0 || idx < cut)) {
      cut = idx;
    }
  }
  const dotIdx: number = text.indexOf('. ');
  if (dotIdx >= 0 && (cut < 0 || dotIdx < cut)) {
    cut = dotIdx;
  }
  const semiIdx: number = text.indexOf('; ');
  if (semiIdx >= 0 && (cut < 0 || semiIdx < cut)) {
    cut = semiIdx;
  }
  if (cut >= 0) {
    text = text.substring(0, cut);
  }
  text = stripTrailingPunctuation(text);
  if (text.length > 42) {
    text = text.substring(0, 42);
  }
  return text;
}

export function getSettingBriefHelp(key: string, fullHelp: string): string {
  const hit: string | undefined = SETTING_BRIEF_BY_KEY[key];
  if (hit !== undefined && hit.length > 0) {
    return hit;
  }
  return extractBriefFromHelp(fullHelp);
}
