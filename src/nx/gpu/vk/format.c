/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* Guest formats -> Vulkan formats: render targets (the 3D class's RT_FORMAT and ZETA_FORMAT values) and textures
   (the texture header's format word). raw marks formats whose guest bytes are exactly the Vulkan format's, so the
   render target can be copied to and from guest memory as is. */
#include "nx/runtime/options.h"
#include "nx/runtime/platform/log.h"
#include "nx/runtime/platform/tracy.h"
#include "nx/gpu/vk/vk.h"
#include "nx/gpu/texture/astc_bc.h"
#include <string.h>

/* Per-device format answers. A compression feature alone does not check the exact signed/sRGB format or the
   image usage the upload needs. Reset with vk_blocks_want when a device is made, including a second game. */
typedef struct {
    VkFormat f;
    VkFormatFeatureFlags2 have;
    int upload; /* 0 not asked, 1 unavailable, 2 sampled and uploadable as an optimal-tiling 2D image */
} FormatFeatures;
static FormatFeatures g_format_features[128];
static int g_format_features_n;
static VkFormatFeatureFlags2 format_features(VkFormat f) {
    for (int i = 0; i < g_format_features_n; i++)
        if (g_format_features[i].f == f) return g_format_features[i].have;
    VkFormatProperties3 features = {.sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_3};
    VkFormatProperties2 p = {.sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2, .pNext = &features};
    vkGetPhysicalDeviceFormatProperties2(g_vk.phys, f, &p);
    if (g_format_features_n < (int)(sizeof g_format_features / sizeof g_format_features[0])) {
        g_format_features[g_format_features_n++] = (FormatFeatures){f, features.optimalTilingFeatures, 0};
    }
    return features.optimalTilingFeatures;
}
/* whether optimal-tiling images of a format have these features, asked of the device once per format */
static int has_features(VkFormat f, VkFormatFeatureFlags2 need) { return (format_features(f) & need) == need; }
static int texture_uploadable(VkFormat f) {
    if (f == VK_FORMAT_UNDEFINED) return 0;
    const VkFormatFeatureFlags2 need = VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT |
                                       VK_FORMAT_FEATURE_2_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_2_TRANSFER_DST_BIT;
    if (!has_features(f, need)) return 0;
    FormatFeatures* cached = NULL;
    for (int i = 0; i < g_format_features_n; i++)
        if (g_format_features[i].f == f) {
            cached = &g_format_features[i];
            if (cached->upload) return cached->upload == 2;
            break;
        }
    VkImageFormatProperties p;
    const int ok = vkGetPhysicalDeviceImageFormatProperties(
                       g_vk.phys, f, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
                       VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
                       0, &p) == VK_SUCCESS;
    if (cached) cached->upload = ok ? 2 : 1;
    return ok;
}
static int texture_filterable(VkFormat f) {
    return texture_uploadable(f) && has_features(f, VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_FILTER_LINEAR_BIT);
}
static int bc_texture_filterable(VkFormat f) {
    /* A TIC may say sRGB while its sampler disables sRGB decoding (render.c: tex_srgb). Both views then have to
       support linear filtering. A linear TIC never asks for the sRGB twin, so do not require one there. */
    return texture_filterable(f) && texture_filterable(vk_srgb_as(f, 0));
}

int vk_format_attachable(VkFormat f, int depth) {
    return has_features(f, depth ? VK_FORMAT_FEATURE_2_DEPTH_STENCIL_ATTACHMENT_BIT
                                 : VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BIT);
}
int vk_format_minmax_filter(VkFormat f) {
    return g_vk.feat12.samplerFilterMinmax && has_features(f, VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_FILTER_MINMAX_BIT);
}

int vk_format_storage_write(VkFormat f) {
    return g_vk.feat.shaderStorageImageWriteWithoutFormat &&
           has_features(f, VK_FORMAT_FEATURE_2_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_2_STORAGE_WRITE_WITHOUT_FORMAT_BIT);
}

/* a format the tables don't have: 1 the first time it is seen (the first few formats), to say so once */
static int first_time(u32* said, u32 f) {
    for (int k = 0; k < 8; k++) {
        if (said[k] == f + 1) return 0;
        if (!said[k]) {
            said[k] = f + 1;
            return 1;
        }
    }
    return 0;
}

/* num: 0 float or normalized, 1 unsigned integer, 2 signed integer */
static VkFmt C(VkFormat f, int bpp, int num) {
    VkFmt r = {f, (u8)bpp, 1, 1, 0, 0, (u8)(num != 0), 1, (u8)(num == 2)};
    return r;
}
static VkFmt Cbgra(VkFormat f) { /* B, G, R, A in memory */
    VkFmt r = C(f, 4, 0);
    r.bgra = 1;
    return r;
}

static VkFmt rt_format(u32 f) {
    switch (f) {
        case 0xC0:
        case 0xC3: return C(VK_FORMAT_R32G32B32A32_SFLOAT, 16, 0); /* the X formats: the fourth component is padding */
        case 0xC1:
        case 0xC4: return C(VK_FORMAT_R32G32B32A32_SINT, 16, 2);
        case 0xC2:
        case 0xC5: return C(VK_FORMAT_R32G32B32A32_UINT, 16, 1);
        case 0xC6: return C(VK_FORMAT_R16G16B16A16_UNORM, 8, 0);
        case 0xC7: return C(VK_FORMAT_R16G16B16A16_SNORM, 8, 0);
        case 0xC8: return C(VK_FORMAT_R16G16B16A16_SINT, 8, 2);
        case 0xC9: return C(VK_FORMAT_R16G16B16A16_UINT, 8, 1);
        case 0xCA:
        case 0xCE: return C(VK_FORMAT_R16G16B16A16_SFLOAT, 8, 0);
        case 0xCB: return C(VK_FORMAT_R32G32_SFLOAT, 8, 0);
        case 0xCC: return C(VK_FORMAT_R32G32_SINT, 8, 2);
        case 0xCD: return C(VK_FORMAT_R32G32_UINT, 8, 1);
        case 0xCF:
        case 0xE6: return Cbgra(VK_FORMAT_B8G8R8A8_UNORM);
        case 0xD0:
        case 0xE7: return Cbgra(VK_FORMAT_B8G8R8A8_SRGB);
        case 0xD1: return C(VK_FORMAT_A2B10G10R10_UNORM_PACK32, 4, 0);
        case 0xD2: return C(VK_FORMAT_A2B10G10R10_UINT_PACK32, 4, 1);
        case 0xD5:
        case 0xF9: return C(VK_FORMAT_R8G8B8A8_UNORM, 4, 0);
        case 0xD6:
        case 0xFA: return C(VK_FORMAT_R8G8B8A8_SRGB, 4, 0);
        case 0xD7: return C(VK_FORMAT_R8G8B8A8_SNORM, 4, 0);
        case 0xD8: return C(VK_FORMAT_R8G8B8A8_SINT, 4, 2);
        case 0xD9: return C(VK_FORMAT_R8G8B8A8_UINT, 4, 1);
        case 0xDA: return C(VK_FORMAT_R16G16_UNORM, 4, 0);
        case 0xDB: return C(VK_FORMAT_R16G16_SNORM, 4, 0);
        case 0xDC: return C(VK_FORMAT_R16G16_SINT, 4, 2);
        case 0xDD: return C(VK_FORMAT_R16G16_UINT, 4, 1);
        case 0xDE: return C(VK_FORMAT_R16G16_SFLOAT, 4, 0);
        case 0xDF: return Cbgra(VK_FORMAT_A2R10G10B10_UNORM_PACK32); /* B10G10R10A2: blue in the low bits */
        case 0xE0: return C(VK_FORMAT_B10G11R11_UFLOAT_PACK32, 4, 0);
        case 0xE3: return C(VK_FORMAT_R32_SINT, 4, 2);
        case 0xE4: return C(VK_FORMAT_R32_UINT, 4, 1);
        case 0xE5: return C(VK_FORMAT_R32_SFLOAT, 4, 0);
        case 0xE8: return C(VK_FORMAT_R5G6B5_UNORM_PACK16, 2, 0);
        case 0xE9: /* B5G5R5A1: blue in the low bits, alpha in the top one (Ryujinx's table) */
        case 0xF8: return C(VK_FORMAT_A1R5G5B5_UNORM_PACK16, 2, 0);
        case 0xEA: return C(VK_FORMAT_R8G8_UNORM, 2, 0);
        case 0xEB: return C(VK_FORMAT_R8G8_SNORM, 2, 0);
        case 0xEC: return C(VK_FORMAT_R8G8_SINT, 2, 2);
        case 0xED: return C(VK_FORMAT_R8G8_UINT, 2, 1);
        case 0xEE: return C(VK_FORMAT_R16_UNORM, 2, 0);
        case 0xEF: return C(VK_FORMAT_R16_SNORM, 2, 0);
        case 0xF0: return C(VK_FORMAT_R16_SINT, 2, 2);
        case 0xF1: return C(VK_FORMAT_R16_UINT, 2, 1);
        case 0xF2: return C(VK_FORMAT_R16_SFLOAT, 2, 0);
        case 0xF3: return C(VK_FORMAT_R8_UNORM, 1, 0);
        case 0xF4: return C(VK_FORMAT_R8_SNORM, 1, 0);
        case 0xF5: return C(VK_FORMAT_R8_SINT, 1, 2);
        case 0xF6: return C(VK_FORMAT_R8_UINT, 1, 1);
    }
    VkFmt r = {0};
    return r;
}
static VkFormat snorm_rt_fallback(VkFormat vk) {
    switch (vk) {
        case VK_FORMAT_R8G8B8A8_SNORM:
        case VK_FORMAT_R16G16B16A16_SNORM: return VK_FORMAT_R16G16B16A16_SFLOAT;
        case VK_FORMAT_R8G8_SNORM:
        case VK_FORMAT_R16G16_SNORM: return VK_FORMAT_R16G16_SFLOAT;
        case VK_FORMAT_R8_SNORM:
        case VK_FORMAT_R16_SNORM: return VK_FORMAT_R16_SFLOAT;
        default: return VK_FORMAT_UNDEFINED;
    }
}
VkFmt vk_rt_format(u32 f) {
    static u32 said[8];
    VkFmt r = rt_format(f);
    if (!r.bpp) {
        if (first_time(said, f)) WARN("vulkan: unsupported render target format %x, drawn as RGBA8\n", f);
    } else if (!has_features(r.vk, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)) {
        /* some are optional in Vulkan (the snorm ones, 5551) */
        VkFormat alt = snorm_rt_fallback(r.vk);
        if (alt != VK_FORMAT_UNDEFINED && has_features(alt, VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)) {
            if (first_time(said, f))
                WARN("vulkan: the GPU can't render to format %d (target format %x), drawn as format %d\n", (int)r.vk, f, (int)alt);
            r.vk = alt;
            r.raw = 0;
            return r;
        }
        if (first_time(said, f))
            WARN("vulkan: the GPU can't render to format %d (target format %x), drawn as RGBA8\n", (int)r.vk, f);
    } else
        return r;
    r = C(VK_FORMAT_R8G8B8A8_UNORM, 4, 0);
    r.raw = 0;
    return r;
}

static VkFmt D(VkFormat f, int bpp, int stencil) {
    VkFmt r = {f, (u8)bpp, 1, 1, 1, (u8)stencil, 0, 0};
    return r;
}
VkFmt vk_zt_format(u32 f) {
    switch (f) {
        case 0x0A: return D(VK_FORMAT_D32_SFLOAT, 4, 0);
        case 0x13: return D(VK_FORMAT_D16_UNORM, 2, 0);
        case 0x14:
        case 0x15:
        case 0x16:
        case 0x17: /* S8: only the stencil is used, a byte a texel in guest memory */
        case 0x18:
            /* D24S8 isn't supported everywhere (AMD), D32F S8 holds the same values. Their texels keep their size in
               guest memory, which is what bpp counts: 4 bytes, S8's 1 */
            return D(has_features(VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT)
                         ? VK_FORMAT_D24_UNORM_S8_UINT
                         : VK_FORMAT_D32_SFLOAT_S8_UINT,
                     f == 0x17 ? 1 : 4, 1);
        case 0x19: return D(VK_FORMAT_D32_SFLOAT_S8_UINT, 8, 1);
    }
    static u32 said[8];
    if (first_time(said, f)) WARN("vulkan: unsupported depth format %x, using D32F\n", f);
    return D(VK_FORMAT_D32_SFLOAT, 4, 0);
}

/* textures: the component type of the first component (bits 7-9) picks float, snorm, unorm or integer */
static VkFmt T(VkFormat f, int bpp, int is_int, int sint) {
    VkFmt r = {f, (u8)bpp, 1, 1, 0, 0, (u8)is_int, 1, (u8)sint};
    return r;
}
static VkFmt TC(VkFormat f, int bpp) { /* block compressed, 4x4 */
    VkFmt r = {f, (u8)bpp, 4, 4, 0, 0, 0, 1};
    return r;
}
/* which block formats the device samples as they are: textureCompressionASTC_LDR, textureCompressionETC2 and
   textureCompressionBC, which the native_astc, native_etc2 and native_bc settings turn on (vk_blocks_want). A texture
   in them takes the game's own bytes (a 12x12 ASTC one a 36th of RGBA8's); the others are decoded on the GPU as they
   are uploaded, but BCn where the GPU samples ETC2: encoded again as ETC2 and EAC, the same bytes a texel (TB).
   ASTC_AS_BC7: a decoded ASTC texture encoded again as BC7 (astc_mode's BC7, or its Auto, the default, while the GPU's
   memory has no room for RGBA8, vk_astc_bc7), where the device samples BCn: vk_blocks_want turns textureCompressionBC
   on for it, so BCn is sampled as it is only when native_bc says so as well */
enum { NATIVE_ASTC = 1, NATIVE_ETC2 = 2, NATIVE_BC = 4, ASTC_AS_BC7 = 8, BCN_AS_ASTC = 16, BC1_AS_ASTC = 32 };
int vk_astc_bc7(void) { return snx_astc_bc7(g_settings.astc_mode, g_vk.astc_auto.bc7); }
static u32 native_blocks(void) {
    return (g_vk.feat.textureCompressionASTC_LDR ? NATIVE_ASTC : 0) |
           (g_vk.feat.textureCompressionETC2 ? NATIVE_ETC2 : 0) |
           (g_vk.feat.textureCompressionBC && g_settings.native_bc ? NATIVE_BC : 0) |
           (g_vk.feat.textureCompressionBC && vk_astc_bc7() ? ASTC_AS_BC7 : 0) |
           /* BC2, BC3 and BC7 encoded again as ASTC 4x4 where the GPU samples ASTC (bcn_astc) and not BCn (TB); BC1
              too, twice its bytes, until the images run short of memory (g_vk.bc1_tight), when ETC2 RGB8A1, half
              ASTC's, takes its place where the GPU samples that, unless bcn_astc says always */
           (g_vk.feat.textureCompressionASTC_LDR && g_settings.bcn_astc ? BCN_AS_ASTC : 0) |
           (g_vk.feat.textureCompressionASTC_LDR && g_settings.bcn_astc &&
                    (g_settings.bcn_astc == 2 || !g_vk.bc1_tight || !g_vk.feat.textureCompressionETC2)
                ? BC1_AS_ASTC
                : 0);
}
int vk_bc1_tight(const char* why) {
    if (g_vk.bc1_tight) return 0;
    SNX_ZONE_T(z, "vk mem BC1 to ETC2", "%s", why);
    g_vk.bc1_tight = 1;
#ifdef __OHOS__
    /* HarmonyOS already takes the ETC2/EAC or decoded path, independent of the ASTC preference. */
    (void)why;
    return 0;
#else
    /* said only where it changes what BC1 becomes */
    if (g_vk.feat.textureCompressionBC && g_settings.native_bc) return 0;
    if (!g_vk.feat.textureCompressionASTC_LDR || g_settings.bcn_astc != 1 || !g_vk.feat.textureCompressionETC2) return 0;
    LOG("vulkan: %s: BC1 textures loaded from now on are encoded again as ETC2 RGB8A1, half ASTC 4x4's bytes and "
        "slower to load (bcn_astc=1, Auto; 2 keeps them ASTC)\n",
        why);
    return 1;
#endif
}
/* textureCompressionBC is turned on wherever the device has it (ASTC's BC7 may want it), ASTC LDR and ETC2 where the
   native_astc and native_etc2 settings ask as well; a setting at 1 the device can't meet is a warning, in the line of
   its textures' family (vk_blocks_say) */
void vk_blocks_want(const VkPhysicalDeviceFeatures* have, VkPhysicalDeviceFeatures* want) {
    g_format_features_n = 0;
    g_vk.blocks_have = (have->textureCompressionASTC_LDR ? VK_BLOCKS_ASTC : 0u) |
                       (have->textureCompressionETC2 ? VK_BLOCKS_ETC2 : 0u) |
                       (have->textureCompressionBC ? VK_BLOCKS_BC : 0u);
    want->textureCompressionBC = have->textureCompressionBC;
    want->textureCompressionASTC_LDR = g_settings.native_astc && have->textureCompressionASTC_LDR;
    want->textureCompressionETC2 = g_settings.native_etc2 && have->textureCompressionETC2;
    g_vk.astc_bc7_could = have->textureCompressionBC && !have->textureCompressionASTC_LDR;
}
static int is_native_block(VkFormat f) {
    return (f >= VK_FORMAT_BC1_RGB_UNORM_BLOCK && f <= VK_FORMAT_BC7_SRGB_BLOCK) ||
           (f >= VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK && f <= VK_FORMAT_EAC_R11G11_SNORM_BLOCK) ||
           (f >= VK_FORMAT_ASTC_4x4_UNORM_BLOCK && f <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK);
}
/* the ASTC format of a footprint, UNORM: its SRGB twin follows it (the footprints in Vulkan's order) */
static VkFormat astc_vk(int bw, int bh) {
    static const u8 fp[14][2] = {{4, 4}, {5, 4}, {5, 5}, {6, 5}, {6, 6}, {8, 5}, {8, 6},
                                 {8, 8}, {10, 5}, {10, 6}, {10, 8}, {10, 10}, {12, 10}, {12, 12}};
    for (int i = 0; i < 14; i++)
        if (fp[i][0] == bw && fp[i][1] == bh) return (VkFormat)(VK_FORMAT_ASTC_4x4_UNORM_BLOCK + 2 * i);
    return VK_FORMAT_UNDEFINED;
}
/* ASTC: its blocks as they are, else decoded by compute into RGBA8, which vk/astc.c then encodes as BC7 where that
   is asked for and sampled (ASTC_AS_BC7): such a texture's image is RGBA8 until the encoder made its BC7 one between
   frames (texture.c's vk_tex_later_frame), but where its memory is bound by tiles. HDR blocks are the error color
   either way, as the LDR profile decodes them */
static VkFmt TA(int bw, int bh, int srgb, u32 native) {
    if (native & NATIVE_ASTC) {
        VkFmt r = {(VkFormat)(astc_vk(bw, bh) + (srgb ? 1 : 0)), 16, (u8)bw, (u8)bh, 0, 0, 0, 1};
        return r;
    }
    VkFmt r = {srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM, 16, (u8)bw, (u8)bh, 0, 0, 0, 0};
    if (native & ASTC_AS_BC7) r.vk = srgb ? VK_FORMAT_BC7_SRGB_BLOCK : VK_FORMAT_BC7_UNORM_BLOCK;
    r.conv = VKC_ASTC;
    return r;
}
/* ETC2, EAC and BCn 4x4 blocks: as they are (blocks) where the device samples them (native, its NATIVE_* bit), else
   decoded into f on upload */
static VkFmt TE(VkFormat blocks, VkFormat f, int bpp, int conv, u32 native) {
    if (native) return TC(blocks, bpp);
    VkFmt r = {f, (u8)bpp, 4, 4, 0, 0, 0, 0};
    r.conv = (u8)conv;
    return r;
}
/* BCn 4x4 blocks: as they are where the device samples them (bc), else encoded again on upload: as astc, ASTC 4x4,
   for the kinds of its bytes a texel that it holds closer than ETC2 does (BC2, BC3 and BC7; UNDEFINED for the
   others) where the device samples ASTC and bcn_astc asks (as_astc); else as etc, the ETC2 or EAC format of the same
   bytes a texel, where it samples ETC2 (etc2) and BCn has one (BC6H has none: UNDEFINED); else decoded into f on
   upload */
static VkFmt TB(VkFormat blocks, VkFormat astc, VkFormat etc, VkFormat f, int bpp, int conv, u32 bc, u32 etc2,
                u32 as_astc) {
    if (bc && bc_texture_filterable(blocks)) return TC(blocks, bpp);
#ifdef __OHOS__
    /* On HarmonyOS use ETC2/EAC, or the decoded pixels, for a BC format the device cannot use. Do not choose a
       vendor by its name, and do not silently take the default BC-to-ASTC encoder instead.
       Note: ohos_bc_etc2 CPU NEON transcoding promotes eligible static BC1/2/3/7 textures per-surface in
       texture.c (excluding sparse/piecewise/RT-backed surfaces so GPU TC_BCN_ETC2 is never dispatched). */
    (void)astc;
    as_astc = 0;
#endif
    /* BC samplers may filter linearly. Some mobile GPUs sample normalized RG16 but cannot filter it: the BC4/5
       decoder can instead write the same one/two channels as half floats, preserving sign and normalized range
       at half precision. Merely relabeling normalized 16-bit bytes as float would corrupt every value. */
    VkFormat decoded = f;
    if (!bc_texture_filterable(decoded)) {
        if (f == VK_FORMAT_R16_UNORM || f == VK_FORMAT_R16_SNORM) decoded = VK_FORMAT_R16_SFLOAT;
        if (f == VK_FORMAT_R16G16_UNORM || f == VK_FORMAT_R16G16_SNORM) decoded = VK_FORMAT_R16G16_SFLOAT;
    }
    VkFormat target = as_astc && bc_texture_filterable(astc) ? astc
                      : etc2 && !g_vk.avoid_bc_to_etc2 && bc_texture_filterable(etc) ? etc
                      : bc_texture_filterable(decoded)     ? decoded
                                                        : VK_FORMAT_UNDEFINED;
    if (target == VK_FORMAT_UNDEFINED) {
        LOG_LIMIT(8, "vulkan: BC texture format %d has no sampled/uploadable target (decoded format %d): not drawn\n",
                  (int)blocks, (int)f);
        return (VkFmt){0};
    }
    VkFmt r = {target,
               (u8)bpp,
               4,
               4,
               0,
               0,
               0,
               0};
    r.conv = (u8)conv;
    return r;
}
static VkFmt TV(VkFormat f, int bpp, int conv) { /* converted on upload */
    VkFmt r = {f, (u8)bpp, 1, 1, 0, 0, 0, 0};
    r.conv = (u8)conv;
    return r;
}
/* The header component a depth and stencil format keeps its stencil in, as the header's swizzle names it (2 R, 3 G),
   0 for none: R in G24R8 and in the Z24S8 texture (0x29) whose word's low byte is the stencil, G in G8R24, in the one
   with the stencil above its depth (0x2B) and in ZF32_X24S8, whose next word holds it */
u32 vk_tic_stencil_component(u32 format) {
    switch (format) {
        case 0x0E:
        case 0x29: return 2;
        case 0x0D:
        case 0x2B:
        case 0x30: return 3;
    }
    return 0;
}
/* Whether a header samples a depth/stencil target's stencil: its first component taken from the stencil one. Unreal
   reads its scene stencil this way, R8G24 with R everywhere; NVN's stencil view of a Z24S8 or ZF32_X24S8 texture
   does it with the texture's own format */
int vk_tic_reads_stencil(const u32* tic) {
    u32 c = vk_tic_stencil_component(tic[0] & 0x7F);
    return c && ((tic[0] >> 19) & 7) == c;
}

static VkFmt tic_format(u32 w0, int srgb, u32 native) {
    u32 f = w0 & 0x7F, ct = (w0 >> 7) & 7;
    int flt = ct == 7, sn = ct == 1, ui = ct == 4, si = ct == 3;
    u32 etc2 = native & NATIVE_ETC2, bc = native & NATIVE_BC; /* sampled as blocks (TE) */
    u32 as_astc = native & BCN_AS_ASTC, bc1_astc = native & BC1_AS_ASTC;
    const VkFormat astc4 = srgb ? VK_FORMAT_ASTC_4x4_SRGB_BLOCK : VK_FORMAT_ASTC_4x4_UNORM_BLOCK, no = VK_FORMAT_UNDEFINED;
#define PICK(F_, SN_, UI_, SI_, UN_, bpp_)                                                                             \
    return flt  ? T(F_, bpp_, 0, 0)                                                                                    \
           : sn ? T(SN_, bpp_, 0, 0)                                                                                   \
           : ui ? T(UI_, bpp_, 1, 0)                                                                                   \
           : si ? T(SI_, bpp_, 1, 1)                                                                                   \
                : T(UN_, bpp_, 0, 0)
    switch (f) {
        case 0x01:
            return flt  ? T(VK_FORMAT_R32G32B32A32_SFLOAT, 16, 0, 0)
                   : ui ? T(VK_FORMAT_R32G32B32A32_UINT, 16, 1, 0)
                        : T(VK_FORMAT_R32G32B32A32_SINT, 16, 1, 1);
        case 0x02: return TV(VK_FORMAT_R32G32B32A32_SFLOAT, 12, VKC_RGB32F);
        case 0x03:
            PICK(VK_FORMAT_R16G16B16A16_SFLOAT, VK_FORMAT_R16G16B16A16_SNORM, VK_FORMAT_R16G16B16A16_UINT,
                 VK_FORMAT_R16G16B16A16_SINT, VK_FORMAT_R16G16B16A16_UNORM, 8);
        case 0x04:
            return flt  ? T(VK_FORMAT_R32G32_SFLOAT, 8, 0, 0)
                   : ui ? T(VK_FORMAT_R32G32_UINT, 8, 1, 0)
                        : T(VK_FORMAT_R32G32_SINT, 8, 1, 1);
        case 0x07:
        case 0x08:
            if (!flt && !sn && !ui && !si) return T(srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM, 4, 0, 0);
            PICK(VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SNORM, VK_FORMAT_R8G8B8A8_UINT, VK_FORMAT_R8G8B8A8_SINT,
                 VK_FORMAT_R8G8B8A8_UNORM, 4);
        case 0x09:
            return ui ? T(VK_FORMAT_A2B10G10R10_UINT_PACK32, 4, 1, 0) : T(VK_FORMAT_A2B10G10R10_UNORM_PACK32, 4, 0, 0);
        /* ETC2 to RGBA8; EAC's 11 bits to 16 bit channels, so none are lost */
        case 0x06:
            return TE(srgb ? VK_FORMAT_ETC2_R8G8B8_SRGB_BLOCK : VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK,
                      srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM, 8, VKC_ETC2, etc2);
        case 0x0A:
            return TE(srgb ? VK_FORMAT_ETC2_R8G8B8A1_SRGB_BLOCK : VK_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK,
                      srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM, 8, VKC_ETC2_PTA, etc2);
        case 0x0B:
            return TE(srgb ? VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK : VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK,
                      srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM, 16, VKC_ETC2_RGBA, etc2);
        case 0x19:
            return sn ? TE(VK_FORMAT_EAC_R11_SNORM_BLOCK, VK_FORMAT_R16_SNORM, 8, VKC_EAC_R_SNORM, etc2)
                      : TE(VK_FORMAT_EAC_R11_UNORM_BLOCK, VK_FORMAT_R16_UNORM, 8, VKC_EAC_R, etc2);
        case 0x1A:
            return sn ? TE(VK_FORMAT_EAC_R11G11_SNORM_BLOCK, VK_FORMAT_R16G16_SNORM, 16, VKC_EAC_RG_SNORM, etc2)
                      : TE(VK_FORMAT_EAC_R11G11_UNORM_BLOCK, VK_FORMAT_R16G16_UNORM, 16, VKC_EAC_RG, etc2);
        case 0x0C:
            PICK(VK_FORMAT_R16G16_SFLOAT, VK_FORMAT_R16G16_SNORM, VK_FORMAT_R16G16_UINT, VK_FORMAT_R16G16_SINT,
                 VK_FORMAT_R16G16_UNORM, 4);
        case 0x0F:
            return flt  ? T(VK_FORMAT_R32_SFLOAT, 4, 0, 0)
                   : ui ? T(VK_FORMAT_R32_UINT, 4, 1, 0)
                        : T(VK_FORMAT_R32_SINT, 4, 1, 1);
        case 0x12: return TV(VK_FORMAT_R8G8B8A8_UNORM, 2, VKC_RGBA4); /* R in the low bits */
        case 0x13: return TV(VK_FORMAT_R8G8B8A8_UNORM, 2, VKC_A5B5G5R1);
        case 0x14: return TV(VK_FORMAT_R8G8B8A8_UNORM, 2, VKC_RGB5A1);
        case 0x15: return T(VK_FORMAT_B5G6R5_UNORM_PACK16, 2, 0, 0); /* R in the low bits */
        case 0x18:
            PICK(VK_FORMAT_R8G8_UNORM, VK_FORMAT_R8G8_SNORM, VK_FORMAT_R8G8_UINT, VK_FORMAT_R8G8_SINT,
                 VK_FORMAT_R8G8_UNORM, 2);
        case 0x1B:
            PICK(VK_FORMAT_R16_SFLOAT, VK_FORMAT_R16_SNORM, VK_FORMAT_R16_UINT, VK_FORMAT_R16_SINT, VK_FORMAT_R16_UNORM,
                 2);
        case 0x1C:
        case 0x1D:
            PICK(VK_FORMAT_R8_UNORM, VK_FORMAT_R8_SNORM, VK_FORMAT_R8_UINT, VK_FORMAT_R8_SINT, VK_FORMAT_R8_UNORM, 1);
        case 0x20: return T(VK_FORMAT_E5B9G9R9_UFLOAT_PACK32, 4, 0, 0);
        case 0x21: return T(VK_FORMAT_B10G11R11_UFLOAT_PACK32, 4, 0, 0);
        /* BCn as ASTC 4x4 where the GPU samples that (TB): BC1 (until memory runs short), BC2, BC3 and BC7. Else as ETC2
           and EAC where the GPU samples those: BC1 as RGB8A1, whose punch-through alpha is BC1's
           transparent black; BC2, BC3 and BC7 as RGBA8; BC4 and BC5 as R11 and RG11. Else to RGBA8, BC4 and BC5 to 16
           bit channels and BC6H to half floats, so their interpolants keep the precision a GPU decodes them in */
        case 0x24:
            return TB(srgb ? VK_FORMAT_BC1_RGBA_SRGB_BLOCK : VK_FORMAT_BC1_RGBA_UNORM_BLOCK, astc4,
                      srgb ? VK_FORMAT_ETC2_R8G8B8A1_SRGB_BLOCK : VK_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK,
                      srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM, 8, VKC_BC1, bc, etc2, bc1_astc);
        case 0x25:
            return TB(srgb ? VK_FORMAT_BC2_SRGB_BLOCK : VK_FORMAT_BC2_UNORM_BLOCK, astc4,
                      srgb ? VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK : VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK,
                      srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM, 16, VKC_BC2, bc, etc2, as_astc);
        case 0x26:
            return TB(srgb ? VK_FORMAT_BC3_SRGB_BLOCK : VK_FORMAT_BC3_UNORM_BLOCK, astc4,
                      srgb ? VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK : VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK,
                      srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM, 16, VKC_BC3, bc, etc2, as_astc);
        case 0x27:
            return sn ? TB(VK_FORMAT_BC4_SNORM_BLOCK, no, VK_FORMAT_EAC_R11_SNORM_BLOCK, VK_FORMAT_R16_SNORM, 8,
                           VKC_BC4_SNORM, bc, etc2, as_astc)
                      : TB(VK_FORMAT_BC4_UNORM_BLOCK, no, VK_FORMAT_EAC_R11_UNORM_BLOCK, VK_FORMAT_R16_UNORM, 8, VKC_BC4,
                           bc, etc2, as_astc);
        case 0x28:
            return sn ? TB(VK_FORMAT_BC5_SNORM_BLOCK, no, VK_FORMAT_EAC_R11G11_SNORM_BLOCK, VK_FORMAT_R16G16_SNORM, 16,
                           VKC_BC5_SNORM, bc, etc2, as_astc)
                      : TB(VK_FORMAT_BC5_UNORM_BLOCK, no, VK_FORMAT_EAC_R11G11_UNORM_BLOCK, VK_FORMAT_R16G16_UNORM, 16,
                           VKC_BC5, bc, etc2, as_astc);
        case 0x17:
            return TB(srgb ? VK_FORMAT_BC7_SRGB_BLOCK : VK_FORMAT_BC7_UNORM_BLOCK, astc4,
                      srgb ? VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK : VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK,
                      srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM, 16, VKC_BC7, bc, etc2, as_astc);
        case 0x10:
            return TB(VK_FORMAT_BC6H_SFLOAT_BLOCK, no, VK_FORMAT_UNDEFINED, VK_FORMAT_R16G16B16A16_SFLOAT, 16, VKC_BC6H_SF,
                      bc, etc2, as_astc);
        case 0x11:
            return TB(VK_FORMAT_BC6H_UFLOAT_BLOCK, no, VK_FORMAT_UNDEFINED, VK_FORMAT_R16G16B16A16_SFLOAT, 16, VKC_BC6H_UF,
                      bc, etc2, as_astc);
        case 0x40: return TA(4, 4, srgb, native);
        case 0x50: return TA(5, 4, srgb, native);
        case 0x41: return TA(5, 5, srgb, native);
        case 0x51: return TA(6, 5, srgb, native);
        case 0x42: return TA(6, 6, srgb, native);
        case 0x55: return TA(8, 5, srgb, native);
        case 0x52: return TA(8, 6, srgb, native);
        case 0x44: return TA(8, 8, srgb, native);
        case 0x56: return TA(10, 5, srgb, native);
        case 0x57: return TA(10, 6, srgb, native);
        case 0x53: return TA(10, 8, srgb, native);
        case 0x45: return TA(10, 10, srgb, native);
        case 0x54: return TA(12, 10, srgb, native);
        case 0x46: return TA(12, 12, srgb, native);
        /* depth and stencil, four bytes a texel in guest memory whatever the host depth format's size (texture.c
           unpacks each by where its depth bits are). G8R24 and G24R8 are a D24S8 target's two parts as color
           components, depth in 24 bits and stencil in 8: vk_tic_reads_stencil says which a header samples */
        case 0x0D:
        case 0x0E:
        case 0x29:
        case 0x2A:
        case 0x2B: {
            VkFmt r = vk_zt_format(0x14);
            r.raw = 0;
            r.conv = f == 0x0E || f == 0x29 ? VKC_S8D24 : f == 0x2A ? VKC_D24X8 : VKC_D24S8;
            return r;
        }
        case 0x2F: return vk_zt_format(0x0A);
        case 0x30: {
            VkFmt r = vk_zt_format(0x19); /* Zf32X24S8 (0x19 itself is EAC) */
            r.conv = VKC_D32S8;
            return r;
        }
        case 0x3A: return vk_zt_format(0x13);
    }
#undef PICK
    static u32 said[8];
    /* an empty header (word 0 nought) names no texture, not a format: the slots that read one say so, with its address
       and what they read in its place (vk_null_header_first) */
    if (w0 && first_time(said, f))
        WARN("vulkan: unsupported texture format %x, header word 0 %08x: no Vulkan format\n", f, w0);
    VkFmt r = {0};
    return r;
}

VkFmt vk_tic_format(u32 w0, int srgb) { return tic_format(w0, srgb, native_blocks()); }
VkFmt vk_tic_format_decoded(u32 w0, int srgb) { return tic_format(w0, srgb, 0); }
/* A sampled/uploadable 2D format is not a promise about a cube, a volume, or this many layers/levels. Check the
   exact image description before a BC image is created; its caller can then choose decoded pixels instead. */
int vk_bc_image_supported(const VkImageCreateInfo* ii) {
    VkImageFormatProperties p;
    if (vkGetPhysicalDeviceImageFormatProperties(g_vk.phys, ii->format, ii->imageType, ii->tiling,
                                                 ii->usage, ii->flags, &p) != VK_SUCCESS)
        return 0;
    u32 largest = ii->extent.width > ii->extent.height ? ii->extent.width : ii->extent.height, levels = 1;
    if (ii->extent.depth > largest) largest = ii->extent.depth;
    for (u32 n = largest; n > 1; n >>= 1) levels++;
    if (ii->imageType == VK_IMAGE_TYPE_3D && ii->arrayLayers != 1) return 0;
    if ((ii->flags & VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT) &&
        (ii->imageType != VK_IMAGE_TYPE_2D || ii->extent.width != ii->extent.height || ii->arrayLayers < 6))
        return 0;
    return ii->extent.width && ii->extent.height && ii->extent.depth && ii->mipLevels && ii->arrayLayers && ii->samples &&
           ii->extent.width <= p.maxExtent.width && ii->extent.height <= p.maxExtent.height &&
           ii->extent.depth <= p.maxExtent.depth && ii->mipLevels <= p.maxMipLevels && ii->mipLevels <= levels &&
           ii->arrayLayers <= p.maxArrayLayers && (p.sampleCounts & ii->samples) == ii->samples;
}
/* only 2D images are sure to take the block formats the device samples (the features promise no more) */
VkFmt vk_tic_format_3d(u32 w0, int srgb) {
    VkFmt f = vk_tic_format(w0, srgb);
    if (!is_native_block(f.vk)) return f;
    VkImageFormatProperties p;
    if (vkGetPhysicalDeviceImageFormatProperties(
            g_vk.phys, f.vk, VK_IMAGE_TYPE_3D, VK_IMAGE_TILING_OPTIMAL,
            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
            VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT, &p) == VK_SUCCESS)
        return f;
    return vk_tic_format_decoded(w0, srgb);
}

/* the name the log gives a format the block textures are held in, the BC7 and ETC2 blocks they are encoded again into
   or what they are decoded to */
static const char* held_name(VkFormat f) {
    switch (f) {
        case VK_FORMAT_R8G8B8A8_UNORM:
        case VK_FORMAT_R8G8B8A8_SRGB: return "RGBA8";
        case VK_FORMAT_R16_UNORM:
        case VK_FORMAT_R16_SNORM: return "R16";
        case VK_FORMAT_R16G16_UNORM:
        case VK_FORMAT_R16G16_SNORM: return "RG16";
        case VK_FORMAT_R16_SFLOAT: return "R16F";
        case VK_FORMAT_R16G16_SFLOAT: return "RG16F";
        case VK_FORMAT_R16G16B16A16_SFLOAT: return "RGBA16F";
        case VK_FORMAT_BC7_UNORM_BLOCK:
        case VK_FORMAT_BC7_SRGB_BLOCK: return "BC7";
        case VK_FORMAT_ASTC_4x4_UNORM_BLOCK:
        case VK_FORMAT_ASTC_4x4_SRGB_BLOCK: return "ASTC 4x4";
        case VK_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK:
        case VK_FORMAT_ETC2_R8G8B8A1_SRGB_BLOCK: return "ETC2 RGB8A1";
        case VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK:
        case VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK: return "ETC2 RGBA8";
        case VK_FORMAT_EAC_R11_UNORM_BLOCK:
        case VK_FORMAT_EAC_R11_SNORM_BLOCK: return "EAC R11";
        case VK_FORMAT_EAC_R11G11_UNORM_BLOCK:
        case VK_FORMAT_EAC_R11G11_SNORM_BLOCK: return "EAC RG11";
        default: return NULL;
    }
}
/* the log's line for a family of block textures: each of its formats (texture header word 0, name) as vk_tic_format
   holds it now, sampled as the game's blocks, encoded again on the GPU into other blocks, or decoded, and into what.
   why: what the settings say and the GPU has; warn: a setting asks for what the GPU lacks */
static void family_say(const char* family, const char* why, int warn, const u32* tic, const char* const* names, int n) {
    static const char* const heads[3] = {
        " sampled as the game's blocks:", " encoded again on the GPU:", " decoded on the GPU:"};
    char line[640];
    int at = snprintf(line, sizeof line, "vulkan: %s textures (%s):", family, why);
    for (int kind = 0, groups = 0; kind < 3; kind++)
        for (int i = 0, first = 1; i < n && at < (int)sizeof line; i++) {
            VkFmt f = vk_tic_format(tic[i], 0);
            int k = !f.conv ? 0 : is_native_block(f.vk) ? 1 : 2;
            if (k != kind) continue;
            if (first) at += snprintf(line + at, sizeof line - at, "%s%s", groups++ ? ";" : "", heads[kind]);
            const char* name = held_name(f.vk);
            at += snprintf(line + at, sizeof line - at, "%s %s", first ? "" : ",", names[i]);
            if (kind && at < (int)sizeof line && name)
                at += snprintf(line + at, sizeof line - at, " %s %s", kind == 1 ? "as" : "to", name);
            else if (kind && at < (int)sizeof line)
                at += snprintf(line + at, sizeof line - at, " %s Vulkan format %d", kind == 1 ? "as" : "to", (int)f.vk);
            first = 0;
        }
    if (warn)
        WARN("%s\n", line);
    else
        LOG("%s\n", line);
}
/* The log says once, as the device starts, how each family of the games' block textures is held, from what
   vk_tic_format picks: so any player's log answers whether their GPU samples ASTC, ETC2 and BCn as the games' blocks,
   and what the rest become. ASTC encoded again as BC7 is astc_mode's (its own line says when: between frames, or as
   each texture loads) */
void vk_blocks_say(void) {
    static const u32 astc[1] = {0x40}, etc[5] = {0x06, 0x0A, 0x0B, 0x19, 0x1A},
                     bcn[7] = {0x24, 0x25, 0x26, 0x27, 0x28, 0x11, 0x17};
    static const char* const astc_names[1] = {"ASTC"};
    static const char* const etc_names[5] = {"ETC2 RGB", "ETC2 RGB8A1", "ETC2 RGBA8", "EAC R11", "EAC RG11"};
    static const char* const bcn_names[7] = {"BC1", "BC2", "BC3", "BC4", "BC5", "BC6H", "BC7"};
    char why[160];
    u32 astc_has = g_vk.blocks_have & VK_BLOCKS_ASTC, etc2_has = g_vk.blocks_have & VK_BLOCKS_ETC2;
    u32 bc_has = g_vk.blocks_have & VK_BLOCKS_BC;
    snprintf(why, sizeof why, "native_astc=%d, the GPU samples %sASTC, astc_mode=%d", g_settings.native_astc,
             astc_has ? "" : "no ", g_settings.astc_mode);
    family_say("ASTC", why, g_settings.native_astc && !astc_has, astc, astc_names, 1);
    snprintf(why, sizeof why, "native_etc2=%d, the GPU samples %sETC2", g_settings.native_etc2, etc2_has ? "" : "no ");
    family_say("ETC2 and EAC", why, g_settings.native_etc2 && !etc2_has, etc, etc_names, 5);
    snprintf(why, sizeof why, "native_bc=%d, the GPU samples %sBCn, ETC2 %s", g_settings.native_bc,
             bc_has ? "" : "no ", g_vk.feat.textureCompressionETC2 ? "sampled" : "not sampled");
    family_say("BCn", why, g_settings.native_bc && !bc_has, bcn, bcn_names, 7);
    /* and which encoder makes those encoded again as ASTC 4x4 (texconv.c), the GPU's vendor's where it has one */
    int astc_encoded = 0;
    for (int i = 0; i < 7; i++) {
        const VkFmt f = vk_tic_format(bcn[i], 0);
        astc_encoded |= f.conv && f.vk == VK_FORMAT_ASTC_4x4_UNORM_BLOCK;
    }
    if (astc_encoded) {
        static const char* const encoders[3] = {"the generic encoder (gpu/texture/astc_encode.glsl)",
                                                "Mali's encoder (gpu/texture/astc_encode_arm.glsl)",
                                                "Adreno's encoder (gpu/texture/astc_encode_qcom.glsl)"};
        const int enc = vk_astc_encoder(g_vk.props.vendorID);
        LOG("vulkan: BCn encoded again as ASTC 4x4 by %s for vendor %04x, %s\n", encoders[enc], g_vk.props.vendorID,
            enc != VK_ASTC_ENC_GENERIC && g_vk.bc7_dot ? "with packed dot products" : "its dot products spelled out");
    }
#ifdef __OHOS__
    /* These are capability/selection records, not proof that any blocks have been decoded. texconv.c reports
       actual recorded conversions and the submissions which completed them separately. */
    static const struct {
        const char* name;
        u32 tic;
        int srgb;
        VkFormat source;
    } bc_formats[] = {
        {"BC1 UNORM", 0x24, 0, VK_FORMAT_BC1_RGBA_UNORM_BLOCK},
        {"BC1 sRGB", 0x24, 1, VK_FORMAT_BC1_RGBA_SRGB_BLOCK},
        {"BC2 UNORM", 0x25, 0, VK_FORMAT_BC2_UNORM_BLOCK},
        {"BC2 sRGB", 0x25, 1, VK_FORMAT_BC2_SRGB_BLOCK},
        {"BC3 UNORM", 0x26, 0, VK_FORMAT_BC3_UNORM_BLOCK},
        {"BC3 sRGB", 0x26, 1, VK_FORMAT_BC3_SRGB_BLOCK},
        {"BC4 UNORM", 0x27, 0, VK_FORMAT_BC4_UNORM_BLOCK},
        {"BC4 SNORM", 0x27 | 1u << 7, 0, VK_FORMAT_BC4_SNORM_BLOCK},
        {"BC5 UNORM", 0x28, 0, VK_FORMAT_BC5_UNORM_BLOCK},
        {"BC5 SNORM", 0x28 | 1u << 7, 0, VK_FORMAT_BC5_SNORM_BLOCK},
        {"BC6H UFLOAT", 0x11, 0, VK_FORMAT_BC6H_UFLOAT_BLOCK},
        {"BC6H SFLOAT", 0x10, 0, VK_FORMAT_BC6H_SFLOAT_BLOCK},
        {"BC7 UNORM", 0x17, 0, VK_FORMAT_BC7_UNORM_BLOCK},
        {"BC7 sRGB", 0x17, 1, VK_FORMAT_BC7_SRGB_BLOCK}};
    for (size_t i = 0; i < sizeof bc_formats / sizeof bc_formats[0]; i++) {
        VkFmt f = vk_tic_format(bc_formats[i].tic, bc_formats[i].srgb);
        const char* target = held_name(f.vk);
        LOG("vulkan: BC format capability %s: source=%d optimal_features=%llx usable=%d; selected=%d (%s), "
            "conversion=%u; %s\n",
            bc_formats[i].name, (int)bc_formats[i].source,
            (unsigned long long)format_features(bc_formats[i].source),
            g_vk.feat.textureCompressionBC && bc_texture_filterable(bc_formats[i].source), (int)f.vk,
            target ? target : f.bpp ? "native BC" : "unavailable", f.conv,
            !f.bpp ? "no supported upload target"
            : !f.conv ? "native blocks"
                      : "convert on upload (capability only; not a completed conversion)");
    }
#endif
}

VkFormat vk_srgb_as(VkFormat f, int srgb) {
    static const VkFormat pairs[][2] = {{VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_R8G8B8A8_SRGB},
                                        {VK_FORMAT_B8G8R8A8_UNORM, VK_FORMAT_B8G8R8A8_SRGB},
                                        {VK_FORMAT_BC1_RGBA_UNORM_BLOCK, VK_FORMAT_BC1_RGBA_SRGB_BLOCK},
                                        {VK_FORMAT_BC2_UNORM_BLOCK, VK_FORMAT_BC2_SRGB_BLOCK},
                                        {VK_FORMAT_BC3_UNORM_BLOCK, VK_FORMAT_BC3_SRGB_BLOCK},
                                        {VK_FORMAT_BC7_UNORM_BLOCK, VK_FORMAT_BC7_SRGB_BLOCK},
                                        {VK_FORMAT_ETC2_R8G8B8_UNORM_BLOCK, VK_FORMAT_ETC2_R8G8B8_SRGB_BLOCK},
                                        {VK_FORMAT_ETC2_R8G8B8A1_UNORM_BLOCK, VK_FORMAT_ETC2_R8G8B8A1_SRGB_BLOCK},
                                        {VK_FORMAT_ETC2_R8G8B8A8_UNORM_BLOCK, VK_FORMAT_ETC2_R8G8B8A8_SRGB_BLOCK}};
    for (unsigned i = 0; i < sizeof pairs / sizeof pairs[0]; i++)
        if (pairs[i][0] == f || pairs[i][1] == f) return pairs[i][srgb ? 1 : 0];
    /* ASTC's: UNORM, then SRGB, a footprint at a time */
    if (f >= VK_FORMAT_ASTC_4x4_UNORM_BLOCK && f <= VK_FORMAT_ASTC_12x12_SRGB_BLOCK)
        return (VkFormat)(VK_FORMAT_ASTC_4x4_UNORM_BLOCK + ((f - VK_FORMAT_ASTC_4x4_UNORM_BLOCK) & ~1) + (srgb ? 1 : 0));
    return f;
}

void vk_view_formats(VkImageCreateInfo* ii, VkViewFormats* vf, VkFormat raw) {
    u32 n = 0;
    vf->f[n++] = ii->format;
    VkFormat twin = vk_srgb_as(ii->format, ii->format == vk_srgb_as(ii->format, 0));
    /* A device may expose only one twin. Listing an unsupported sRGB/linear view must not undo the BC fallback's
       per-format check, or make a valid image unusable. The image's own format is always first. */
    if (twin != ii->format && has_features(twin, VK_FORMAT_FEATURE_2_SAMPLED_IMAGE_BIT)) vf->f[n++] = twin;
    if (raw != VK_FORMAT_UNDEFINED && raw != vf->f[0] && (n < 2 || raw != vf->f[1])) vf->f[n++] = raw;
    if (n == 1) return; /* one format: no MUTABLE_FORMAT, which costs compression on some GPUs */
    vf->list = (VkImageFormatListCreateInfo){.sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO,
                                             .pNext = ii->pNext,
                                             .viewFormatCount = n,
                                             .pViewFormats = vf->f};
    ii->pNext = &vf->list;
    ii->flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT;
}

VkFormat vk_raw_format(u32 bpp) {
    switch (bpp) {
        case 1: return VK_FORMAT_R8_UINT;
        case 2: return VK_FORMAT_R16_UINT;
        case 4: return VK_FORMAT_R32_UINT;
        case 8: return VK_FORMAT_R32G32_UINT;
        case 16: return VK_FORMAT_R32G32B32A32_UINT;
    }
    return VK_FORMAT_UNDEFINED;
}

int vk_ms_supported(VkFormat f, VkImageUsageFlags usage, VkImageCreateFlags flags, u32 msaa) {
    VkImageFormatProperties p;
    if (vkGetPhysicalDeviceImageFormatProperties(g_vk.phys, f, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL, usage, flags,
                                                 &p) != VK_SUCCESS)
        return 0;
    return (p.sampleCounts & ds_msaa_samples(msaa)) != 0;
}
