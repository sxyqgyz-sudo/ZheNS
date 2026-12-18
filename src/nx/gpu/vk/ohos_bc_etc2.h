/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
#ifndef SNX_VK_OHOS_BC_ETC2_H
#define SNX_VK_OHOS_BC_ETC2_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    VK_OHOS_BC_KIND_BC1 = 1,
    VK_OHOS_BC_KIND_BC2 = 2,
    VK_OHOS_BC_KIND_BC3 = 3,
    VK_OHOS_BC_KIND_BC7 = 4,
};

/* Decode linear BC1/BC2/BC3/BC7 blocks and re-encode into ETC2_R8G8B8A8 (16 bytes/4x4 block)
   on CPU using bcdec + ARM64 NEON etcpak (multi-threaded in 32-row bands for large textures).
   kind: VK_OHOS_BC_KIND_BC1/BC2/BC3/BC7.
   quality: 1 = fast (no heuristics), >=2 = higher quality (heuristics enabled).
   dst_etc2 must hold ((w+3)/4) * ((h+3)/4) * 16 bytes. Returns 1 on success, 0 on failure. */
int vk_ohos_bc_to_etc2_rgba8(int kind, const uint8_t* src_blocks, uint32_t src_pitch, uint32_t w, uint32_t h,
                             uint8_t* dst_etc2, int quality);

void vk_ohos_bc_etc2_stats(uint64_t* uploads_out, uint64_t* blocks_out, uint64_t* ns_out);

#ifdef __cplusplus
}
#endif

#endif
