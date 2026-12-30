/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus-rsp-hle - neon_helpers.h                                  *
 *   Mupen64Plus homepage: https://mupen64plus.org/                        *
 *   Copyright (C) 2014 Bobby Smiles                                       *
 *                                                                         *
 *   This program is free software; you can redistribute it and/or modify  *
 *   it under the terms of the GNU General Public License as published by  *
 *   the Free Software Foundation; either version 2 of the License, or     *
 *   (at your option) any later version.                                   *
 *                                                                         *
 *   This program is distributed in the hope that it will be useful,       *
 *   but WITHOUT ANY WARRANTY; without even the implied warranty of        *
 *   MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the         *
 *   GNU General Public License for more details.                          *
 *                                                                         *
 *   You should have received a copy of the GNU General Public License     *
 *   along with this program; if not, write to the                         *
 *   Free Software Foundation, Inc.,                                       *
 *   51 Franklin Street, Fifth Floor, Boston, MA 02110-1301, USA.          *
 * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * */

#ifndef NEON_HELPERS_H
#define NEON_HELPERS_H

#if defined(__ARM_NEON) || defined(__aarch64__)

#define M64P_RSP_HLE_NEON 1

#include <arm_neon.h>
#include <stdint.h>

static inline uint32_t neon_hadd_u32(uint32x4_t v)
{
#ifdef __aarch64__
    return vaddvq_u32(v);
#else
    uint32x2_t s = vadd_u32(vget_low_u32(v), vget_high_u32(v));
    s = vpadd_u32(s, s);
    return vget_lane_u32(s, 0);
#endif
}

static inline int32_t neon_hadd_s32(int32x4_t v)
{
#ifdef __aarch64__
    return vaddvq_s32(v);
#else
    int32x2_t s = vadd_s32(vget_low_s32(v), vget_high_s32(v));
    s = vpadd_s32(s, s);
    return vget_lane_s32(s, 0);
#endif
}

static inline uint32_t neon_hadd_u16(uint16x8_t v)
{
#ifdef __aarch64__
    return vaddlvq_u16(v);
#else
    return neon_hadd_u32(vpaddlq_u16(v));
#endif
}

static inline int32x4_t neon_vpaddq_s32(int32x4_t a, int32x4_t b)
{
#ifdef __aarch64__
    return vpaddq_s32(a, b);
#else
    return vcombine_s32(vpadd_s32(vget_low_s32(a), vget_high_s32(a)),
                        vpadd_s32(vget_low_s32(b), vget_high_s32(b)));
#endif
}

static inline void neon_transpose4x4_f32(float32x4_t *r0, float32x4_t *r1,
                                         float32x4_t *r2, float32x4_t *r3)
{
    float32x4x2_t t01 = vtrnq_f32(*r0, *r1);
    float32x4x2_t t23 = vtrnq_f32(*r2, *r3);

    *r0 = vcombine_f32(vget_low_f32(t01.val[0]),  vget_low_f32(t23.val[0]));
    *r1 = vcombine_f32(vget_low_f32(t01.val[1]),  vget_low_f32(t23.val[1]));
    *r2 = vcombine_f32(vget_high_f32(t01.val[0]), vget_high_f32(t23.val[0]));
    *r3 = vcombine_f32(vget_high_f32(t01.val[1]), vget_high_f32(t23.val[1]));
}

#endif /* defined(__ARM_NEON) || defined(__aarch64__) */

#endif /* NEON_HELPERS_H */
