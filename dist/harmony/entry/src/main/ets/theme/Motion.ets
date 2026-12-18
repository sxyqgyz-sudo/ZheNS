// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright 2026 the ScarletNX contributors
import { curves } from '@kit.ArkUI';

export const MOTION_PRESS: number = 160;
export const MOTION_SWITCH: number = 240;
export const MOTION_SETTLE: number = 360;
export const CURVE_STANDARD: Curve = Curve.FastOutSlowIn;
export const SPRING_SETTLE: ICurve = curves.springMotion(0.32, 0.78);
