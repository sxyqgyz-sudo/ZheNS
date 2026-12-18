/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* WriteLog pool management and emergency UMA OOM reclamation helpers (writelog.c). */
#ifndef SNX_VK_WRITELOG_H
#define SNX_VK_WRITELOG_H
#include "common/utilities/common.h"

typedef struct VkWriteLog VkWriteLog;

VkWriteLog* vk_wlog_get(u32 parts);
#if defined(__OHOS__)
VkWriteLog* vk_wlog_get_bound(u32 parts, const u32* windows);
#endif
VkWriteLog* vk_wlog_get_gpu(u32 parts);
void vk_wlog_ready(VkWriteLog* l);
int vk_wlog_on_gpu(const VkWriteLog* l);
void vk_wlog_ref(VkWriteLog* l);
void vk_wlog_put(VkWriteLog* l);
void vk_wlog_unref(VkWriteLog* l);
void vk_wlog_trim(void);
/* Immediately releases idle free write logs across all size buckets (oldest first, up to want_bytes or all when ~0ull)
   to relieve UMA / device-memory exhaustion before a dispatch or staging chunk is skipped. Returns bytes freed. */
u64 vk_wlog_trim_urgent(u64 want_bytes);

#endif
