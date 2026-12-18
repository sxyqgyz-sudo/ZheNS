/* SPDX-License-Identifier: GPL-3.0-or-later
   Copyright 2026 the ScarletNX contributors */
/* HarmonyOS built-in gyroscope & accelerometer bridge (libohsensor.so, API 11+).
   Feeds the phone/tablet's six-axis motion into Player 1's PadMotion when no external controller supplies motion. */
#ifndef SNX_OHOS_MOTION_H
#define SNX_OHOS_MOTION_H

#include "nx/hle/services/hid.h"

enum {
    SNX_OHOS_ORIENT_UNKNOWN = 0,
    SNX_OHOS_ORIENT_LANDSCAPE = 1,
    SNX_OHOS_ORIENT_LANDSCAPE_FLIPPED = 2,
    SNX_OHOS_ORIENT_PORTRAIT = 3,
    SNX_OHOS_ORIENT_PORTRAIT_FLIPPED = 4,
};

/* Update HarmonyOS display.rotation (0=0deg, 1=90deg CW, 2=180deg, 3=270deg CW) from ArkTS. */
void snx_ohos_motion_set_display_rotation(int rotation);

/* Start or stop subscribing to HarmonyOS built-in gyroscope and accelerometer (no-op on non-OHOS). */
void snx_ohos_motion_set_enabled(int enabled);

/* Stop subscriptions unconditionally (called on backend shutdown). */
void snx_ohos_motion_shutdown(void);

/* Read latest motion sample mapped to Horizon's SixAxis coordinate frame.
   display_orient is one of SNX_OHOS_ORIENT_*; window_w/window_h provide a landscape fallback when UNKNOWN.
   Returns 1 when valid samples are available and writes out[0] (and mirrors out[1]). */
int snx_ohos_motion_read(int display_orient, int window_w, int window_h, PadMotion out[2]);

#endif /* SNX_OHOS_MOTION_H */
