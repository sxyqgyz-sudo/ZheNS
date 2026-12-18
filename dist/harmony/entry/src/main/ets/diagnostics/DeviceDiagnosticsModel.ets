// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
import { DeviceDiagnosticsPayload, DiagVulkanInfo, DiagVulkanTextureCompression } from '../native/NativeBridge';

export type DiagTone = 'good' | 'compat' | 'warn' | 'blocked';

export interface DiagRowItem {
  label: string;
  badge: string;
  detail: string;
  tone: DiagTone;
}

export interface DiagSectionCard {
  title: string;
  rows: DiagRowItem[];
}

export interface DiagPresentation {
  goodCount: number;
  compatCount: number;
  warnCount: number;
  blockedCount: number;
  canRunGames: boolean;
  headline: string;
  routingSummary: string;
  sections: DiagSectionCard[];
  formattedJson: string;
}

function formatTopology(payload: DeviceDiagnosticsPayload): string {
  const cpu = payload.cpu;
  if (!cpu.topologyReadable) {
    return `${cpu.coresOnline} 核 (${cpu.arch})`;
  }
  const parts: string[] = [];
  if (cpu.primeCores > 0) {
    parts.push(`超大核 ${cpu.primeCores}`);
  }
  if (cpu.bigCores > 0) {
    parts.push(`大核 ${cpu.bigCores}`);
  }
  if (cpu.midCores > 0) {
    parts.push(`中核 ${cpu.midCores}`);
  }
  if (cpu.littleCores > 0) {
    parts.push(`小核 ${cpu.littleCores}`);
  }
  const freqText: string = cpu.maxFreqKhz > 0 ? `，最高 ${(cpu.maxFreqKhz / 1000000).toFixed(2)} GHz` : '';
  return `${cpu.coresOnline} 核（${parts.join(' + ')}）${freqText}`;
}

function formatCpuFeatures(payload: DeviceDiagnosticsPayload): string {
  const f = payload.cpu.features;
  const list: string[] = [];
  if (f.lse) {
    list.push('LSE');
  }
  if (f.crc32) {
    list.push('CRC32');
  }
  if (f.dotprod) {
    list.push('DotProd');
  }
  if (f.fp16) {
    list.push('FP16');
  }
  if (f.jscvt) {
    list.push('JSCVT');
  }
  if (f.bf16) {
    list.push('BF16');
  }
  if (f.i8mm) {
    list.push('I8MM');
  }
  if (f.sve) {
    list.push('SVE');
  }
  return list.length > 0 ? list.join(' / ') : '基础 NEON';
}

function formatTextureCompressionDetail(tc: DiagVulkanTextureCompression): string {
  const parts: string[] = [];
  parts.push(tc.astcLdr ? 'ASTC LDR 原生硬解' : 'ASTC 需转码 (RGBA8/BC7)');

  if (tc.bc) {
    parts.push('BC1–BC7 原生硬解');
  } else if (tc.formatBc1 || tc.formatBc2 || tc.formatBc3) {
    let bcLabel: string = '';
    if (tc.formatBc1 && tc.formatBc2 && tc.formatBc3) {
      bcLabel = 'BC1–BC3';
    } else {
      const bcList: string[] = [];
      if (tc.formatBc1) {
        bcList.push('BC1');
      }
      if (tc.formatBc2) {
        bcList.push('BC2');
      }
      if (tc.formatBc3) {
        bcList.push('BC3');
      }
      bcLabel = bcList.join('/');
    }
    parts.push(`格式级 ${bcLabel} 可采样（BC 总开关关闭，BC4–BC7 转码）`);
  } else {
    parts.push('无原生 BC 硬解（上传时自动转码）');
  }

  parts.push(tc.etc2 ? 'ETC2 原生硬解' : '无原生 ETC2');
  return parts.join(' · ');
}

function formatVulkanAuxCapabilities(vk: DiagVulkanInfo): string {
  const items: string[] = [];
  items.push(vk.features.geometryShader ? 'GeometryShader' : '无 GeometryShader');
  items.push(vk.features.depthClamp ? 'DepthClamp' : '无 DepthClamp');
  if (vk.features.pipelineCreationCacheControl) {
    items.push('PipelineCacheCtrl');
  }
  if (vk.extensions.pushDescriptor) {
    items.push('PushDesc');
  }
  if (vk.extensions.descriptorIndexing) {
    items.push('DescIndexing');
  }
  if (vk.extensions.shaderObject) {
    items.push('ShaderObject');
  }
  if (vk.features.subgroupSize > 0) {
    items.push(`Subgroup ${vk.features.subgroupSize}`);
  }
  const driverLabel: string = vk.driverVersionText.length > 0 ? vk.driverVersionText : '未知驱动版本';
  return `驱动 ${driverLabel} · ${items.join(' / ')}`;
}

function formatJsonPretty(rawJson: string): string {
  if (rawJson.length === 0) {
    return '{}';
  }
  try {
    const obj: Object = JSON.parse(rawJson) as Object;
    return JSON.stringify(obj, null, 2);
  } catch (_err) {
    return rawJson;
  }
}

export function buildDiagnosticsPresentation(payload: DeviceDiagnosticsPayload): DiagPresentation {
  const sections: DiagSectionCard[] = [];
  let goodCount: number = 0;
  let compatCount: number = 0;
  let warnCount: number = 0;
  let blockedCount: number = 0;

  const pushRow = (rows: DiagRowItem[], label: string, badge: string, detail: string, tone: DiagTone): void => {
    const item: DiagRowItem = {
      label: label,
      badge: badge,
      detail: detail,
      tone: tone
    };
    rows.push(item);
    if (tone === 'good') {
      goodCount++;
    } else if (tone === 'compat') {
      compatCount++;
    } else if (tone === 'warn') {
      warnCount++;
    } else {
      blockedCount++;
    }
  };

  // 1. 设备与系统
  const deviceRows: DiagRowItem[] = [];
  const modelText: string = payload.device.marketName.length > 0
    ? `${payload.device.marketName} (${payload.device.productModel})`
    : (payload.device.productModel.length > 0 ? payload.device.productModel : '未知鸿蒙设备');
  pushRow(deviceRows, '设备型号', '已识别', modelText, 'good');
  pushRow(
    deviceRows,
    '系统版本',
    `API ${payload.device.sdkApiVersion}`,
    payload.device.osFullName.length > 0 ? payload.device.osFullName : `HarmonyOS API ${payload.device.sdkApiVersion}`,
    payload.device.sdkApiVersion >= 16 ? 'good' : 'warn'
  );
  sections.push({ title: '设备与系统', rows: deviceRows });

  // 2. 图形渲染（Vulkan）—— 严格对齐 ScarletNX device.c 硬准入要求
  const vk: DiagVulkanInfo = payload.vulkan;
  const vkRows: DiagRowItem[] = [];
  const hasVkDevice: boolean = vk.loaderAvailable && vk.deviceCount > 0 && vk.deviceName.length > 0;
  const isNativeVk13: boolean = vk.apiMajor > 1 || (vk.apiMajor === 1 && vk.apiMinor >= 3);

  if (vk.renderReady && hasVkDevice) {
    const instVerText: string = vk.instanceApiVersion.length > 0 ? vk.instanceApiVersion : vk.apiVersion;
    pushRow(
      vkRows,
      'GPU 型号',
      '可用',
      `${vk.deviceName} · Vulkan ${vk.apiVersion}（实例 ${instVerText}，图形+计算队列 ${vk.graphicsComputeQueues}）`,
      'good'
    );
    pushRow(
      vkRows,
      '图形渲染准入（Vulkan 1.3）',
      isNativeVk13 ? '已满足' : '1.2 扩展补齐',
      isNativeVk13
        ? `原生支持 Vulkan ${vk.apiVersion} 核心特性、Timeline Semaphore 与 OHOS Surface 呈现`
        : `Vulkan ${vk.apiVersion} 已完整具备全部 9 项 1.3 补齐扩展、6 项核心特性与 Timeline Semaphore`,
      'good'
    );
  } else {
    const gpuBadge: string = hasVkDevice && !isNativeVk13 ? '驱动版本不足' : '不可用';
    const gpuDetail: string = hasVkDevice
      ? `${vk.deviceName} · Vulkan ${vk.apiVersion}${vk.driverVersionText.length > 0 ? '（驱动 ' + vk.driverVersionText + '）' : ''}`
      : (vk.error.length > 0 ? vk.error : '未检测到可用 Vulkan 物理设备');
    pushRow(vkRows, 'GPU 型号', gpuBadge, gpuDetail, 'blocked');

    const missDetail: string = vk.missingRequirements.length > 0
      ? `缺失 ${vk.missingRequirements.length} 项必需能力：${vk.missingRequirements.join(', ')}`
      : (vk.error.length > 0 ? vk.error : '未达到 ScarletNX 要求的 Vulkan 1.3（或 1.2 全套 1.3 扩展）准入标准');
    pushRow(vkRows, '图形渲染准入（Vulkan 1.3）', '不满足', missDetail, 'blocked');
  }

  if (hasVkDevice) {
    const tc: DiagVulkanTextureCompression = vk.textureCompression;
    const tcBadge: string = (tc.astcLdr && tc.bc)
      ? '完整硬解'
      : (tc.astcLdr ? 'ASTC 硬解' : ((tc.formatBc1 || tc.formatBc2 || tc.formatBc3) ? '部分硬解' : '兼容转码'));
    const tcTone: DiagTone = (vk.renderReady && tc.astcLdr) ? 'good' : 'compat';
    pushRow(vkRows, '纹理压缩能力', tcBadge, formatTextureCompressionDetail(tc), tcTone);

    const auxGood: boolean = vk.renderReady && vk.features.geometryShader && vk.features.depthClamp;
    const auxBadge: string = !vk.renderReady ? '辅助特性' : (auxGood ? '已就绪' : '兼容回退');
    pushRow(vkRows, '驱动与管线特性', auxBadge, formatVulkanAuxCapabilities(vk), auxGood ? 'good' : 'compat');
  }
  sections.push({ title: '图形渲染（Vulkan）', rows: vkRows });

  // 3. 鸿蒙画质与帧率增强（严格按真实运行时准入判定）
  const fg = payload.frameGeneration;
  const xeg = payload.xengine;
  const enhanceRows: DiagRowItem[] = [];
  const aiFgOk: boolean = fg.aiVulkanSupported;
  pushRow(
    enhanceRows,
    '鸿蒙 AI 插帧',
    aiFgOk ? '已支持' : '不支持',
    fg.detail.length > 0
      ? fg.detail
      : (aiFgOk ? '支持 Vulkan NPU AI 光流插帧' : '当前设备不支持 NPU AI 光流插帧，ZheNS 不会启用'),
    aiFgOk ? 'good' : 'compat'
  );

  const xegParts: string[] = [];
  if (xeg.spatialUpscale) {
    xegParts.push('空间超分');
  }
  if (xeg.neuralUpscale) {
    xegParts.push('AI 神经超分');
  }
  if (xeg.adaptiveVrs) {
    xegParts.push('自适应 VRS');
  }
  pushRow(
    enhanceRows,
    'XEngine 超分',
    xeg.supported ? '已支持' : '自动回退',
    xeg.supported
      ? `${xegParts.join(' / ')}（${xeg.extensions.join(', ')}）`
      : (xeg.libraryLoaded ? '未开放可用 Vulkan 超分扩展或缺少核心接口符号，自动回退标准缩放' : '系统无 libxengine.so，自动回退标准缩放'),
    xeg.supported ? 'good' : 'compat'
  );
  sections.push({ title: '鸿蒙画质与帧率增强', rows: enhanceRows });

  // 4. CPU 与代码执行（区分 AOT+JIT 高速重编译 与 纯软件解释器兜底）
  const cpuRows: DiagRowItem[] = [];
  pushRow(
    cpuRows,
    'CPU 拓扑',
    `${payload.cpu.coresOnline} 核`,
    formatTopology(payload),
    payload.cpu.coresOnline >= 4 ? 'good' : 'compat'
  );
  pushRow(
    cpuRows,
    '加速指令集',
    payload.cpu.features.lse ? '已支持' : '基础',
    formatCpuFeatures(payload),
    payload.cpu.features.lse ? 'good' : 'compat'
  );

  const exec = payload.execution;
  const aotReady: boolean = exec.codePublishOk && exec.aotJitReady;
  const jitRestrictedSuffix: string = (!aotReady && exec.codePublishDetail.length > 0 && exec.codePublishDetail !== 'ok')
    ? `（${exec.codePublishDetail}）`
    : '';
  pushRow(
    cpuRows,
    '高速重编译 (AOT+JIT)',
    aotReady ? '已就绪' : '受限',
    aotReady
      ? 'RW→RX 匿名代码页实测可执行，支持全速 AOT + JIT 原生重编译运行'
      : `可执行代码页受限，启动时将自动回退纯软件解释器（适合 2D / 轻度游戏）${jitRestrictedSuffix}`,
    aotReady ? 'good' : 'warn'
  );

  pushRow(
    cpuRows,
    '纯软件解释器兜底',
    exec.interpreterAvailable ? (aotReady ? '已内置' : '自动兜底') : '不可用',
    exec.interpreterAvailable
      ? (aotReady
          ? '零可执行内存依赖（0 PROT_EXEC），可在游戏设置中按需手动切换'
          : '零可执行内存依赖（0 PROT_EXEC），当前受限环境下启动游戏将自动接管运行')
      : '当前构建未包含软件解释器后端',
    exec.interpreterAvailable ? (aotReady ? 'compat' : 'good') : 'warn'
  );

  pushRow(
    cpuRows,
    '线程 QoS 调度',
    payload.cpu.qosSupported ? '已支持' : '自动兼容',
    payload.cpu.qosSupported ? 'libqos.so 就绪，关键渲染线程可提升大核调度优先级' : '系统未开放 QoS，使用标准线程调度',
    payload.cpu.qosSupported ? 'good' : 'compat'
  );
  sections.push({ title: 'CPU 与代码执行', rows: cpuRows });

  // 5. 系统协同与外设
  const sysRows: DiagRowItem[] = [];
  const gs = payload.gameService;
  const gsReady: boolean = gs.libraryLoaded && gs.initSymbol && gs.sceneSymbol;
  pushRow(
    sysRows,
    'GameServiceKit 协同',
    gsReady ? '已支持' : '自动跳过',
    gsReady ? '支持游戏场景上报与温控/性能协同' : '当前设备未提供 GameServiceKit，已自动跳过',
    gsReady ? 'good' : 'compat'
  );

  const peri = payload.peripherals;
  const sensorParts: string[] = [];
  if (peri.hasAccelerometer) {
    sensorParts.push('加速度计');
  }
  if (peri.hasGyroscope) {
    sensorParts.push('陀螺仪');
  }
  pushRow(
    sysRows,
    '体感传感器',
    sensorParts.length > 0 ? '已支持' : '未检测到',
    sensorParts.length > 0 ? `已就绪：${sensorParts.join(' + ')}` : '未检测到可用体感传感器',
    sensorParts.length > 0 ? 'good' : 'compat'
  );
  pushRow(
    sysRows,
    '外设与帧同步',
    peri.gameControllerLibraryLoaded || peri.displaySoloistLibraryLoaded ? '已支持' : '基础模式',
    `手柄服务：${peri.gameControllerLibraryLoaded ? '可用' : '不可用'} · DisplaySync：${peri.displaySoloistLibraryLoaded ? '可用' : '不可用'}`,
    peri.gameControllerLibraryLoaded && peri.displaySoloistLibraryLoaded ? 'good' : 'compat'
  );
  sections.push({ title: '系统协同与外设', rows: sysRows });

  const canRunGames: boolean = vk.renderReady && blockedCount === 0;
  let headline: string = '';
  let routingSummary: string = '';

  if (!vk.renderReady) {
    headline = '当前设备不满足图形渲染要求，无法运行游戏';
    const gpuSummary: string = hasVkDevice ? `${vk.deviceName}（Vulkan ${vk.apiVersion}）` : '当前设备';
    const missCountNote: string = vk.missingRequirements.length > 0
      ? `，缺少 ${vk.missingRequirements.length} 项关键扩展/特性`
      : '';
    routingSummary = `本机 ${gpuSummary}的 Vulkan 驱动未达到 ScarletNX 要求的 Vulkan 1.3（或 1.2 全套 1.3 扩展）硬门槛${missCountNote}，当前无法启动游戏渲染器。`;
  } else {
    if (warnCount === 0) {
      headline = '核心运行能力全部就绪';
    } else if (!aotReady && exec.interpreterAvailable) {
      headline = `图形渲染就绪，发现 ${warnCount} 项需关注（已启用解释器兜底）`;
    } else {
      headline = `发现 ${warnCount} 项需关注，核心渲染能力正常`;
    }

    if (aiFgOk && xeg.supported) {
      routingSummary = '本机满足 Vulkan 1.3 渲染要求，同时支持「鸿蒙 AI 插帧」与「XEngine 超分」，全部增强特性均可开启。';
    } else if (aiFgOk && !xeg.supported) {
      routingSummary = '本机满足 Vulkan 1.3 渲染要求，支持「鸿蒙 AI 插帧」，不支持 XEngine 超分（已自动回退标准缩放）。';
    } else if (!aiFgOk && xeg.supported) {
      routingSummary = '本机满足 Vulkan 1.3 渲染要求，不支持 NPU AI 光流插帧（已自动屏蔽），可正常使用「XEngine 超分」。';
    } else {
      routingSummary = '本机满足 Vulkan 1.3 渲染要求，未开放 NPU AI 光流插帧与 XEngine 超分，已自动分流为标准 Vulkan 渲染。';
    }
    if (!aotReady && exec.interpreterAvailable) {
      routingSummary = `${routingSummary}可执行代码页受限，启动时将自动回退纯软件解释器。`;
    }
  }

  return {
    goodCount: goodCount,
    compatCount: compatCount,
    warnCount: warnCount,
    blockedCount: blockedCount,
    canRunGames: canRunGames,
    headline: headline,
    routingSummary: routingSummary,
    sections: sections,
    formattedJson: formatJsonPretty(payload.rawJson)
  };
}

export function formatDiagnosticsCopyText(
  presentation: DiagPresentation,
  payload: DeviceDiagnosticsPayload
): string {
  const lines: string[] = [];
  lines.push('=== ZheNS 设备全面诊断报告 ===');
  lines.push(
    `结论：${presentation.headline}（不可运行 ${presentation.blockedCount} / 已支持 ${presentation.goodCount} / 自动兼容 ${presentation.compatCount} / 需关注 ${presentation.warnCount}）`
  );
  lines.push(`游戏运行准入：${presentation.canRunGames ? '通过' : '未通过（无法启动游戏渲染器）'}`);
  lines.push(`能力分流：${presentation.routingSummary}`);
  if (payload.vulkan.missingRequirements.length > 0) {
    lines.push(
      `缺失图形渲染要求（${payload.vulkan.missingRequirements.length} 项）：${payload.vulkan.missingRequirements.join(', ')}`
    );
  }
  lines.push('');
  for (let i: number = 0; i < presentation.sections.length; i++) {
    const sec: DiagSectionCard = presentation.sections[i];
    lines.push(`[${sec.title}]`);
    for (let j: number = 0; j < sec.rows.length; j++) {
      const row: DiagRowItem = sec.rows[j];
      lines.push(`- ${row.label} [${row.badge}]：${row.detail}`);
    }
    lines.push('');
  }
  lines.push('--- Raw JSON ---');
  lines.push(presentation.formattedJson.length > 0 ? presentation.formattedJson : payload.rawJson);
  return lines.join('\n');
}
