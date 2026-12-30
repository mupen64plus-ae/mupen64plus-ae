/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus-rsp-hle - hvqm.c                                          *
 *   Mupen64Plus homepage: https://mupen64plus.org/                        *
 *   Copyright (C) 2020 Gilles Siberlin                                    *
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

#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <stdlib.h>

#include "arithmetics.h"
#include "hle_external.h"
#include "hle_internal.h"
#include "memory.h"
#include "neon_helpers.h"

 /* Nest size  */
#define HVQM2_NESTSIZE_L 70	/* Number of elements on long side */
#define HVQM2_NESTSIZE_S 38	/* Number of elements on short side */
#define HVQM2_NESTSIZE (HVQM2_NESTSIZE_L * HVQM2_NESTSIZE_S)

struct HVQM2Block {
    uint8_t nbase;
    uint8_t dc;
    uint8_t dc_l;
    uint8_t dc_r;
    uint8_t dc_u;
    uint8_t dc_d;
};

struct HVQM2Basis {
    uint8_t sx;
    uint8_t sy;
    int16_t scale;
    uint16_t offset;
    uint16_t lineskip;
};

struct HVQM2Arg {
    uint32_t info;
    uint32_t buf;
    uint16_t buf_width;
    uint8_t chroma_step_h;
    uint8_t chroma_step_v;
    uint16_t hmcus;
    uint16_t vmcus;
    uint8_t alpha;
    uint32_t nest;
};

struct RGBA {
    uint8_t r;
    uint8_t g;
    uint8_t b;
    uint8_t a;
};

static const int16_t constant[5][16] = {
{0x0006,0x0008,0x0008,0x0006,0x0008,0x000A,0x000A,0x0008,0x0008,0x000A,0x000A,0x0008,0x0006,0x0008,0x0008,0x0006},
{0x0002,0x0000,0xFFFF,0xFFFF,0x0002,0x0000,0xFFFF,0xFFFF,0x0002,0x0000,0xFFFF,0xFFFF,0x0002,0x0000,0xFFFF,0xFFFF},
{0xFFFF,0xFFFF,0x0000,0x0002,0xFFFF,0xFFFF,0x0000,0x0002,0xFFFF,0xFFFF,0x0000,0x0002,0xFFFF,0xFFFF,0x0000,0x0002},
{0x0002,0x0002,0x0002,0x0002,0x0000,0x0000,0x0000,0x0000,0xFFFF,0xFFFF,0xFFFF,0xFFFF,0xFFFF,0xFFFF,0xFFFF,0xFFFF},
{0xFFFF,0xFFFF,0xFFFF,0xFFFF,0xFFFF,0xFFFF,0xFFFF,0xFFFF,0x0000,0x0000,0x0000,0x0000,0x0002,0x0002,0x0002,0x0002}
};

static int process_info(struct hle_t* hle, struct HVQM2Arg* arg, uint8_t* base, int16_t* out)
{
    struct HVQM2Block block;
    uint8_t nbase = *base;

    dram_load_u8(hle, (uint8_t*)&block, arg->info, sizeof(struct HVQM2Block));
    arg->info += 8;

    *base = block.nbase & 0x7;

    if ((block.nbase & nbase) != 0)
        return 0;

    if (block.nbase == 0)
    {
        //LABEL8
        for (int i = 0; i < 16; i++)
        {
            int32_t v = constant[0][i] * block.dc
                      + constant[1][i] * block.dc_l
                      + constant[2][i] * block.dc_r
                      + constant[3][i] * block.dc_u
                      + constant[4][i] * block.dc_d
                      + 4;
            out[i] = (int16_t)(v >> 3);
        }
    }
    else if ((block.nbase & 0xf) == 0)
    {
        //LABEL7
        for (int i = 0; i < 16; i++)
        {
            out[i] = *dram_u8(hle, arg->info);
            arg->info++;
        }
    }
    else if (*base == 0)
    {
        //LABEL6
        for (int i = 0; i < 16; i++)
        {
            out[i] = (int16_t)(*(int8_t*)dram_u8(hle, arg->info) + block.dc);
            arg->info++;
        }
    }
    else
    {
        //LABEL5
        struct HVQM2Basis basis;

        for (int i = 0; i < 16; i++)
            out[i] = block.dc;

        for (; *base != 0; (*base)--)
        {
            basis.sx = *dram_u8(hle, arg->info);
            arg->info++;
            basis.sy = *dram_u8(hle, arg->info);
            arg->info++;
            basis.scale = (int16_t)*dram_u16(hle, arg->info);
            arg->info += 2;
            basis.offset = *dram_u16(hle, arg->info);
            arg->info += 2;
            basis.lineskip = *dram_u16(hle, arg->info);
            arg->info += 2;

            int16_t vec[16];
            uint32_t addr = arg->nest + basis.offset;
            int shift = (basis.sx != 0) ? 1 : 0;

            //LABEL9
            //LABEL10
            for (int i = 0; i < 16; i += 4)
            {
                vec[i] = *dram_u8(hle, addr);
                vec[i + 1] = *dram_u8(hle, addr + (1 << shift));
                vec[i + 2] = *dram_u8(hle, addr + (2 << shift));
                vec[i + 3] = *dram_u8(hle, addr + (3 << shift));
                addr += basis.lineskip;
            }

            //LABEL11
            int16_t sum = 0x8;
            for (int i = 0; i < 16; i++)
                sum += vec[i];

            sum >>= 4;

            int16_t max = 0;
            for (int i = 0; i < 16; i++)
            {
                vec[i] -= sum;
                max = (abs(vec[i]) > max) ? abs(vec[i]) : max;
            }

            double dmax = 0.0;
            if (max > 0)
                dmax = ((double)basis.scale * 4.0) / (double)max;

            for (int i = 0; i < 16; i++) {
                int32_t delta = (vec[i] < 0) ? (int32_t)((double)vec[i] * dmax - 0.5)
                                             : (int32_t)((double)vec[i] * dmax + 0.5);
                out[i] = clamp_s16((int32_t)out[i] + delta);
            }
        }

        /* LABEL6 fall-through (hvqm2sp1 0x13a0..0x13d4): add 16 signed residual deltas */
        if ((block.nbase & 8) != 0)
        {
            for (int i = 0; i < 16; i++)
            {
                out[i] = clamp_s16((int32_t)out[i] + *(int8_t*)dram_u8(hle, arg->info));
                arg->info++;
            }
        }
    }

    return 1;
}

#ifndef M64P_RSP_HLE_NEON
#define SATURATE8(x) ((unsigned int)(x) <= 255 ? (x) : ((x) < 0 ? 0 : 255))
static struct RGBA YCbCr_to_RGBA(int16_t Y, int16_t Cb, int16_t Cr, uint8_t alpha)
{
    struct RGBA color;

    /* Exact S10.6 fixed-point: 1.765625=113/64, 0.34375=22/64, 0.71875=46/64, 1.40625=90/64 */
    int y64 = (int)Y * 64 + 32;
    int cr  = (int)Cr - 128;
    int cb  = (int)Cb - 128;
    int r = (y64 + 113 * cr) >> 6;
    int g = (y64 - 22 * cr - 46 * cb) >> 6;
    int b = (y64 + 90 * cb) >> 6;

    color.r = SATURATE8(r);
    color.g = SATURATE8(g);
    color.b = SATURATE8(b);
    color.a = alpha;

    return color;
}
#endif

static void hvqm_store_row8(struct hle_t* hle,
                            const int16_t* pY1, const int16_t* pY2,
                            const int16_t* pCb, const int16_t* pCr,
                            uint8_t alpha, int is32, uint32_t addr)
{
#ifdef M64P_RSP_HLE_NEON
    const int32x4_t c32 = vdupq_n_s32(32);
    int16x4_t y_lo = vld1_s16(pY1);
    int16x4_t y_hi = vld1_s16(pY2);
    int16x4_t cb4 = vsub_s16(vld1_s16(pCb), vdup_n_s16(128));
    int16x4_t cr4 = vsub_s16(vld1_s16(pCr), vdup_n_s16(128));
    int16x4x2_t cb_dup = vzip_s16(cb4, cb4);
    int16x4x2_t cr_dup = vzip_s16(cr4, cr4);

    int32x4_t y64_lo = vaddq_s32(vshll_n_s16(y_lo, 6), c32);
    int32x4_t y64_hi = vaddq_s32(vshll_n_s16(y_hi, 6), c32);

    int32x4_t r_lo = vmlal_n_s16(y64_lo, cr_dup.val[0], 113);
    int32x4_t r_hi = vmlal_n_s16(y64_hi, cr_dup.val[1], 113);

    int32x4_t g_lo = vmlsl_n_s16(vmlsl_n_s16(y64_lo, cr_dup.val[0], 22), cb_dup.val[0], 46);
    int32x4_t g_hi = vmlsl_n_s16(vmlsl_n_s16(y64_hi, cr_dup.val[1], 22), cb_dup.val[1], 46);

    int32x4_t b_lo = vmlal_n_s16(y64_lo, cb_dup.val[0], 90);
    int32x4_t b_hi = vmlal_n_s16(y64_hi, cb_dup.val[1], 90);

    uint8x8_t r8 = vqmovn_u16(vcombine_u16(vqshrun_n_s32(r_lo, 6), vqshrun_n_s32(r_hi, 6)));
    uint8x8_t g8 = vqmovn_u16(vcombine_u16(vqshrun_n_s32(g_lo, 6), vqshrun_n_s32(g_hi, 6)));
    uint8x8_t b8 = vqmovn_u16(vcombine_u16(vqshrun_n_s32(b_lo, 6), vqshrun_n_s32(b_hi, 6)));

    if (is32) {
        uint32_t row32[8];
        uint8x8_t a8 = vdup_n_u8(alpha);
        uint8x8x4_t rgba;
#ifdef M64P_BIG_ENDIAN
        rgba.val[0] = b8;
        rgba.val[1] = g8;
        rgba.val[2] = r8;
        rgba.val[3] = a8;
#else
        rgba.val[0] = a8;
        rgba.val[1] = r8;
        rgba.val[2] = g8;
        rgba.val[3] = b8;
#endif
        vst4_u8((uint8_t *)row32, rgba);
        dram_store_u32(hle, row32, addr, 8);
    } else {
        uint16_t row16[8];
        uint16x8_t b5 = vshlq_n_u16(vmovl_u8(vshr_n_u8(b8, 3)), 11);
        uint16x8_t g5 = vshlq_n_u16(vmovl_u8(vshr_n_u8(g8, 3)), 6);
        uint16x8_t r5 = vshlq_n_u16(vmovl_u8(vshr_n_u8(r8, 3)), 1);
        uint16x8_t a1 = vdupq_n_u16((alpha >> 7) & 1);
        vst1q_u16(row16, vorrq_u16(vorrq_u16(b5, g5), vorrq_u16(r5, a1)));
        dram_store_u16(hle, row16, addr, 8);
    }
#else
    if (is32) {
        uint32_t row32[8];
        int l;
        for (l = 0; l < 4; l++) {
            struct RGBA c = YCbCr_to_RGBA(pY1[l], pCb[l >> 1], pCr[l >> 1], alpha);
            row32[l] = ((uint32_t)c.b << 24) | ((uint32_t)c.g << 16) | ((uint32_t)c.r << 8) | c.a;
        }
        for (l = 0; l < 4; l++) {
            struct RGBA c = YCbCr_to_RGBA(pY2[l], pCb[(l + 4) >> 1], pCr[(l + 4) >> 1], alpha);
            row32[l + 4] = ((uint32_t)c.b << 24) | ((uint32_t)c.g << 16) | ((uint32_t)c.r << 8) | c.a;
        }
        dram_store_u32(hle, row32, addr, 8);
    } else {
        uint16_t row16[8];
        uint16_t a1 = (uint16_t)((alpha >> 7) & 1);
        int l;
        for (l = 0; l < 4; l++) {
            struct RGBA c = YCbCr_to_RGBA(pY1[l], pCb[l >> 1], pCr[l >> 1], alpha);
            row16[l] = (uint16_t)(((c.b >> 3) << 11) | ((c.g >> 3) << 6) | ((c.r >> 3) << 1) | a1);
        }
        for (l = 0; l < 4; l++) {
            struct RGBA c = YCbCr_to_RGBA(pY2[l], pCb[(l + 4) >> 1], pCr[(l + 4) >> 1], alpha);
            row16[l + 4] = (uint16_t)(((c.b >> 3) << 11) | ((c.g >> 3) << 6) | ((c.r >> 3) << 1) | a1);
        }
        dram_store_u16(hle, row16, addr, 8);
    }
#endif
}

static void hvqm2_decode(struct hle_t* hle, int is32)
{
    struct HVQM2Arg arg;
    uint32_t data_ptr = *dmem_u32(hle, TASK_DATA_PTR) & 0xffffff;
    uint32_t mcu_row_stride;
    uint32_t length, skip;

    if ((*dmem_u32(hle, TASK_FLAGS) & 0x1) != 0 || (*hle->sp_status & 0x80) != 0) {
        HleWarnMessage(hle->user_defined, "hvqm2_decode: task yielding not implemented");
        rsp_break(hle, SP_STATUS_TASKDONE);
        return;
    }

    if ((data_ptr & 3) != 0 || data_ptr > 0x800000 - 0x12) {
        rsp_break(hle, SP_STATUS_TASKDONE);
        return;
    }

    /* Fill HVQM2Arg struct */
    arg.info = *dram_u32(hle, data_ptr);
    data_ptr += 4;
    arg.buf = *dram_u32(hle, data_ptr);
    data_ptr += 4;
    arg.buf_width = *dram_u16(hle, data_ptr);
    data_ptr += 2;
    arg.chroma_step_h = *dram_u8(hle, data_ptr);
    data_ptr++;
    arg.chroma_step_v = *dram_u8(hle, data_ptr);
    data_ptr++;
    arg.hmcus = *dram_u16(hle, data_ptr);
    data_ptr += 2;
    arg.vmcus = *dram_u16(hle, data_ptr);
    data_ptr += 2;
    arg.alpha = *dram_u8(hle, data_ptr);
    arg.nest = data_ptr + 1;

    if (arg.chroma_step_h != 2 ||
        (arg.chroma_step_v != 1 && arg.chroma_step_v != 2)) {
        HleWarnMessage(hle->user_defined,
                       "Unsupported HVQM chroma steps: %u, %u",
                       arg.chroma_step_h, arg.chroma_step_v);
        rsp_break(hle, SP_STATUS_TASKDONE);
        return;
    }

    if (is32)
    {
        length = 0x20;
        skip = (uint32_t)arg.buf_width << 2;
        mcu_row_stride = (uint32_t)arg.buf_width << 4;
    }
    else
    {
        length = 0x10;
        skip = (uint32_t)arg.buf_width << 1;
        mcu_row_stride = (uint32_t)arg.buf_width << 3;
    }

    if (arg.chroma_step_v == 2)
        mcu_row_stride <<= 1;

    for (int i = arg.vmcus; i != 0; i--)
    {
        uint32_t out;
        int j;

        for (j = arg.hmcus, out = arg.buf; j != 0; j--, out += length)
        {
            uint8_t base = 0x80;
            int16_t Cb[16], Cr[16], Y1[32], Y2[32];
            int16_t* pCb = Cb;
            int16_t* pCr = Cr;
            int16_t* pY1 = Y1;
            int16_t* pY2 = Y2;

            if (arg.chroma_step_v == 2)
            {
                if (process_info(hle, &arg, &base, pY1) == 0)
                    continue;
                if (process_info(hle, &arg, &base, pY2) == 0)
                    continue;

                pY1 = &Y1[16];
                pY2 = &Y2[16];
            }

            if (process_info(hle, &arg, &base, pY1) == 0)
                continue;
            if (process_info(hle, &arg, &base, pY2) == 0)
                continue;
            if (process_info(hle, &arg, &base, Cr) == 0)
                continue;
            if (process_info(hle, &arg, &base, Cb) == 0)
                continue;

            pY1 = Y1;
            pY2 = Y2;

            uint32_t out_buf = out;
            for (int k = 0; k < 4; k++)
            {
                for (int m = 0; m < arg.chroma_step_v; m++)
                {
                    hvqm_store_row8(hle, pY1, pY2, pCb, pCr, arg.alpha, is32, out_buf);
                    out_buf += skip;
                    pY1 += 4;
                    pY2 += 4;
                }
                pCr += 4;
                pCb += 4;
            }
        }
        arg.buf += mcu_row_stride;
    }
    rsp_break(hle, SP_STATUS_TASKDONE);
}

void hvqm2_decode_sp1_task(struct hle_t* hle)
{
    hvqm2_decode(hle, 0);
}

void hvqm2_decode_sp2_task(struct hle_t* hle)
{
    hvqm2_decode(hle, 1);
}
