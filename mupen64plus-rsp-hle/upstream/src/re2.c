/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus-rsp-hle - re2.c                                           *
 *   Mupen64Plus homepage: https://mupen64plus.org/                        *
 *   Copyright (C) 2016 Gilles Siberlin                                    *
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

#include <stdint.h>
#include <stdlib.h>

#include "hle_external.h"
#include "hle_internal.h"
#include "memory.h"
#include "neon_helpers.h"

#define SATURATE8(x) ((unsigned int) x <= 255 ? x : (x < 0 ? 0: 255))

/**************************************************************************
 * Resident evil 2 ucodes
 **************************************************************************/
void resize_bilinear_task(struct hle_t* hle)
{
    uint32_t data_ptr = *dmem_u32(hle, TASK_UCODE_DATA);

    uint32_t src_addr = *dram_u32(hle, data_ptr);
    uint32_t dst_addr = *dram_u32(hle, data_ptr + 4);
    uint32_t dst_width = *dram_u32(hle, data_ptr + 8);
    uint32_t dst_height = *dram_u32(hle, data_ptr + 12);
    uint32_t x_ratio = *dram_u32(hle, data_ptr + 16);
    uint32_t y_ratio = *dram_u32(hle, data_ptr + 20);
    uint32_t dst_stride = *dram_u32(hle, data_ptr + 24);
    uint32_t src_x_acc = *dram_u32(hle, data_ptr + 32);
    uint32_t src_y_acc = *dram_u32(hle, data_ptr + 36);
    uint32_t asset_key = *dram_u32(hle, data_ptr + 96);

    uint32_t src_stride = (asset_key >> 16);
    int dither_thresh = (int)(asset_key & 0xffff);
    uint32_t i, j;
    uint64_t x, y;
    int prev_b = 0, prev_g = 0, prev_r = 0;

    if (dst_stride == 0)
        dst_stride = dst_width * 2;
    if (src_stride == 0)
        src_stride = 320 * 3;

    y = src_y_acc;

    if (dst_width > 0 && dst_height > 0 && dst_width <= 1024) {
        uint64_t max_x = (uint64_t)src_x_acc + (uint64_t)(dst_width - 1) * x_ratio;
        uint64_t max_y = (uint64_t)src_y_acc + (uint64_t)(dst_height - 1) * y_ratio;
        uint32_t min_xr = (uint32_t)(src_x_acc >> 16);
        uint32_t max_xr = (uint32_t)(max_x >> 16);
        uint64_t row_bytes64 = ((uint64_t)(max_xr - min_xr) + 2u) * 3u;
        uint32_t min_yr = (uint32_t)(src_y_acc >> 16);
        uint32_t max_yr = (uint32_t)(max_y >> 16);
        uint64_t src_s = (uint64_t)((src_addr + min_yr * src_stride + min_xr * 3) & 0xffffff);
        uint64_t src_e = src_s + (uint64_t)(max_yr - min_yr + 1u) * src_stride + row_bytes64;
        uint64_t dst_s = (uint64_t)(dst_addr & 0xffffff);
        uint64_t dst_e = dst_s + (uint64_t)(dst_height - 1u) * dst_stride + (uint64_t)dst_width * 2u;

        if (row_bytes64 <= 2048 && src_e <= 0x1000000 && dst_e <= 0x1000000 &&
            (dst_e <= src_s || dst_s >= src_e)) {
            uint8_t row_buf_a[2048];
            uint8_t row_buf_b[2048];
            uint8_t *cur_r0 = row_buf_a;
            uint8_t *cur_r1 = row_buf_b;
            uint16_t out_row[1024];
            uint32_t row_bytes = (uint32_t)row_bytes64;
            uint32_t cached_yr = UINT32_MAX;

            for (i = 0; i < dst_height; i++) {
                uint32_t yr = (uint32_t)(y >> 16);
                uint64_t y_diff = y & 0xffff;
                uint64_t one_min_y_diff = 65536 - y_diff;
                uint32_t row_src = src_addr + yr * src_stride + min_xr * 3;
                uint32_t row_dst = dst_addr + i * dst_stride;

                if (yr != cached_yr) {
                    if (cached_yr != UINT32_MAX && yr == cached_yr + 1) {
                        uint8_t *tmp = cur_r0;
                        cur_r0 = cur_r1;
                        cur_r1 = tmp;
                        dram_load_u8(hle, cur_r1, row_src + src_stride, row_bytes);
                    } else {
                        dram_load_u8(hle, cur_r0, row_src, row_bytes);
                        dram_load_u8(hle, cur_r1, row_src + src_stride, row_bytes);
                    }
                    cached_yr = yr;
                }

                x = src_x_acc;
                for (j = 0; j < dst_width; j++) {
                    uint32_t xr = (uint32_t)(x >> 16);
                    uint32_t off = (xr - min_xr) * 3;
                    uint64_t x_diff = x & 0xffff;
                    uint64_t one_min_x_diff = 65536 - x_diff;
                    const uint8_t *a = cur_r0 + off;
                    const uint8_t *b = a + 3;
                    const uint8_t *c = cur_r1 + off;
                    const uint8_t *d = c + 3;
                    uint64_t w00 = one_min_x_diff * one_min_y_diff;
                    uint64_t w01 = x_diff * one_min_y_diff;
                    uint64_t w10 = one_min_x_diff * y_diff;
                    uint64_t w11 = x_diff * y_diff;
                    int blue  = (int)((a[0] * w00 + b[0] * w01 + c[0] * w10 + d[0] * w11) >> 32);
                    int green = (int)((a[1] * w00 + b[1] * w01 + c[1] * w10 + d[1] * w11) >> 32);
                    int red   = (int)((a[2] * w00 + b[2] * w01 + c[2] * w10 + d[2] * w11) >> 32);
                    int db = abs(blue - prev_b);
                    int dg = abs(green - prev_g);
                    int dr = abs(red - prev_r);
                    int err_b, err_g, err_r;

                    if (db < dither_thresh && dg < dither_thresh && dr < dither_thresh) {
                        err_b = prev_b & 7;
                        err_g = prev_g & 7;
                        err_r = prev_r & 7;
                    } else {
                        err_b = err_g = err_r = 4;
                    }

                    blue  = SATURATE8(blue + err_b);
                    green = SATURATE8(green + err_g);
                    red   = SATURATE8(red + err_r);

                    prev_b = blue;
                    prev_g = green;
                    prev_r = red;

                    out_row[j] = (uint16_t)(((red >> 3) << 11) | ((green >> 3) << 6) | ((blue >> 3) << 1) | 1);
                    x += x_ratio;
                }

                dram_store_u16(hle, out_row, row_dst, dst_width);
                y += y_ratio;
            }

            rsp_break(hle, SP_STATUS_TASKDONE);
            return;
        }
    }

    for (i = 0; i < dst_height; i++)
    {
        uint32_t yr = (uint32_t)(y >> 16);
        uint64_t y_diff = y & 0xffff;
        uint64_t one_min_y_diff = 65536 - y_diff;
        uint32_t row_src = src_addr + yr * src_stride;
        uint32_t row_dst = dst_addr + i * dst_stride;

        x = src_x_acc;

        for (j = 0; j < dst_width; j++)
        {
            uint32_t xr = (uint32_t)(x >> 16);
            uint64_t x_diff = x & 0xffff;
            uint64_t one_min_x_diff = 65536 - x_diff;
            uint32_t addr = row_src + xr * 3;
            uint8_t a[3], b[3], c[3], d[3];
            uint64_t w00 = one_min_x_diff * one_min_y_diff;
            uint64_t w01 = x_diff * one_min_y_diff;
            uint64_t w10 = one_min_x_diff * y_diff;
            uint64_t w11 = x_diff * y_diff;
            int blue, green, red;
            int db, dg, dr;
            int err_b, err_g, err_r;
            uint16_t pixel;

            dram_load_u8(hle, a, addr, 3);
            dram_load_u8(hle, b, addr + 3, 3);
            dram_load_u8(hle, c, addr + src_stride, 3);
            dram_load_u8(hle, d, addr + src_stride + 3, 3);

            blue  = (int)((a[0] * w00 + b[0] * w01 + c[0] * w10 + d[0] * w11) >> 32);
            green = (int)((a[1] * w00 + b[1] * w01 + c[1] * w10 + d[1] * w11) >> 32);
            red   = (int)((a[2] * w00 + b[2] * w01 + c[2] * w10 + d[2] * w11) >> 32);

            /* 1D edge-aware horizontal error-diffusion dither matching retail scale_blit */
            db = abs(blue - prev_b);
            dg = abs(green - prev_g);
            dr = abs(red - prev_r);
            if (db < dither_thresh && dg < dither_thresh && dr < dither_thresh) {
                err_b = prev_b & 7;
                err_g = prev_g & 7;
                err_r = prev_r & 7;
            } else {
                err_b = err_g = err_r = 4;
            }

            blue  = SATURATE8(blue + err_b);
            green = SATURATE8(green + err_g);
            red   = SATURATE8(red + err_r);

            prev_b = blue;
            prev_g = green;
            prev_r = red;

            pixel = (uint16_t)(((red >> 3) << 11) | ((green >> 3) << 6) | ((blue >> 3) << 1) | 1);

            dram_store_u16(hle, &pixel, row_dst, 1);
            row_dst += 2;

            x += x_ratio;
        }
        y += y_ratio;
    }

    rsp_break(hle, SP_STATUS_TASKDONE);
}

static void YCbCr_to_RGB(uint8_t Y, uint8_t Cb, uint8_t Cr,
                         int *out_r, int *out_g, int *out_b)
{
    /* Exact Q16 fixed-point coefficients matching RSP hardware:
     * 38155/65536=0.582199097, 45941/65536=0.701004028,
     * 23401/65536=0.357070923, 11277/65536=0.172073364,
     * 58065/65536=0.886001587 */
    int y_term = (int)Y * 38155;
    int cr = (int)Cr - 128;
    int cb = (int)Cb - 128;
    int r = (y_term + cr * 45941) >> 16;
    int g = (y_term - cr * 23401 - cb * 11277) >> 16;
    int b = (y_term + cb * 58065) >> 16;

    *out_r = SATURATE8(r);
    *out_g = SATURATE8(g);
    *out_b = SATURATE8(b);
}

static uint32_t YCbCr_to_RGBA(uint8_t Y, uint8_t Cb, uint8_t Cr)
{
    int r, g, b;
    YCbCr_to_RGB(Y, Cb, Cr, &r, &g, &b);
    return ((uint32_t)r << 24) | ((uint32_t)g << 16) | ((uint32_t)b << 8) | 0;
}

static uint16_t YCbCr_to_RGBA5551(uint8_t Y, uint8_t Cb, uint8_t Cr)
{
    int r, g, b;
    YCbCr_to_RGB(Y, Cb, Cr, &r, &g, &b);
    return (uint16_t)(((r >> 3) << 11) | ((g >> 3) << 6) | ((b >> 3) << 1) | 1);
}

#ifdef M64P_RSP_HLE_NEON
static inline void re2_ycbcr_8px_neon(const uint8_t *y_ptr,
                                      int32x4_t cr_r_lo, int32x4_t cr_r_hi,
                                      int32x4_t g_uv_lo, int32x4_t g_uv_hi,
                                      int32x4_t cb_b_lo, int32x4_t cb_b_hi,
                                      uint8x8_t *out_r, uint8x8_t *out_g, uint8x8_t *out_b)
{
    uint16x8_t y16 = vmovl_u8(vld1_u8(y_ptr));
    int32x4_t y_lo = vmulq_n_s32(vreinterpretq_s32_u32(vmovl_u16(vget_low_u16(y16))), 38155);
    int32x4_t y_hi = vmulq_n_s32(vreinterpretq_s32_u32(vmovl_u16(vget_high_u16(y16))), 38155);

    *out_r = vqmovn_u16(vcombine_u16(vqshrun_n_s32(vaddq_s32(y_lo, cr_r_lo), 16),
                                     vqshrun_n_s32(vaddq_s32(y_hi, cr_r_hi), 16)));
    *out_g = vqmovn_u16(vcombine_u16(vqshrun_n_s32(vsubq_s32(y_lo, g_uv_lo), 16),
                                     vqshrun_n_s32(vsubq_s32(y_hi, g_uv_hi), 16)));
    *out_b = vqmovn_u16(vcombine_u16(vqshrun_n_s32(vaddq_s32(y_lo, cb_b_lo), 16),
                                     vqshrun_n_s32(vaddq_s32(y_hi, cb_b_hi), 16)));
}

static inline void re2_pack_rgba5551_8px_neon(uint16_t *dst,
                                              uint8x8_t r8, uint8x8_t g8, uint8x8_t b8)
{
    uint16x8_t r5 = vshlq_n_u16(vmovl_u8(vshr_n_u8(r8, 3)), 11);
    uint16x8_t g5 = vshlq_n_u16(vmovl_u8(vshr_n_u8(g8, 3)), 6);
    uint16x8_t b5 = vshlq_n_u16(vmovl_u8(vshr_n_u8(b8, 3)), 1);
    vst1q_u16(dst, vorrq_u16(vorrq_u16(r5, g5), vorrq_u16(b5, vdupq_n_u16(1))));
}

static inline void re2_pack_rgba8888_8px_neon(uint32_t *dst,
                                              uint8x8_t r8, uint8x8_t g8, uint8x8_t b8)
{
    uint8x8_t z8 = vdup_n_u8(0);
    uint8x8x4_t rgba;
#ifdef M64P_BIG_ENDIAN
    rgba.val[0] = r8;
    rgba.val[1] = g8;
    rgba.val[2] = b8;
    rgba.val[3] = z8;
#else
    rgba.val[0] = z8;
    rgba.val[1] = b8;
    rgba.val[2] = g8;
    rgba.val[3] = r8;
#endif
    vst4_u8((uint8_t *)dst, rgba);
}
#endif

void decode_video_frame_16_task(struct hle_t* hle)
{
    uint32_t data_ptr = *dmem_u32(hle, TASK_UCODE_DATA);

    uint32_t pLuminance = *dram_u32(hle, data_ptr);
    uint32_t pCb = *dram_u32(hle, data_ptr + 4);
    uint32_t pCr = *dram_u32(hle, data_ptr + 8);
    uint32_t pDestination = *dram_u32(hle, data_ptr + 12);
    uint32_t nMovieWidth = *dram_u32(hle, data_ptr + 16);
    uint32_t nMovieHeight = *dram_u32(hle, data_ptr + 20);
    uint32_t nRowsPerDMEM = *dram_u32(hle, data_ptr + 24);
    uint32_t nScreenDMAIncrement = *dram_u32(hle, data_ptr + 36);

    uint32_t row_stride;
    uint32_t i, j;
    uint32_t pY_1st_row, pY_2nd_row, pDest_1st_row, pDest_2nd_row;

    if (nRowsPerDMEM == 0)
        nRowsPerDMEM = 4;
    row_stride = nScreenDMAIncrement / nRowsPerDMEM;

    for (i = 0; i < nMovieHeight; i += 2)
    {
        uint32_t total_pairs = (nMovieWidth + 1) >> 1;
        uint32_t pairs_left = total_pairs;

        pY_1st_row = pLuminance;
        pY_2nd_row = pLuminance + nMovieWidth;
        pDest_1st_row = pDestination;
        pDest_2nd_row = pDestination + row_stride;

        while (pairs_left > 0) {
            uint32_t chunk_pairs = (pairs_left >= 8) ? 8 : pairs_left;
            uint32_t chunk_px = chunk_pairs * 2;
            uint8_t cb_buf[8], cr_buf[8];
            uint8_t y1_buf[16], y2_buf[16];
            uint16_t out1[16], out2[16];

            dram_load_u8(hle, cb_buf, pCb, chunk_pairs);
            dram_load_u8(hle, cr_buf, pCr, chunk_pairs);
            dram_load_u8(hle, y1_buf, pY_1st_row, chunk_px);
            dram_load_u8(hle, y2_buf, pY_2nd_row, chunk_px);

#ifdef M64P_RSP_HLE_NEON
            if (chunk_pairs == 8) {
                int16x8_t cb16 = vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(vld1_u8(cb_buf))), vdupq_n_s16(128));
                int16x8_t cr16 = vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(vld1_u8(cr_buf))), vdupq_n_s16(128));
                int32x4_t cb_lo = vmovl_s16(vget_low_s16(cb16));
                int32x4_t cb_hi = vmovl_s16(vget_high_s16(cb16));
                int32x4_t cr_lo = vmovl_s16(vget_low_s16(cr16));
                int32x4_t cr_hi = vmovl_s16(vget_high_s16(cr16));

                int32x4_t cr_r_0 = vmulq_n_s32(cr_lo, 45941);
                int32x4_t cr_r_1 = vmulq_n_s32(cr_hi, 45941);
                int32x4_t g_uv_0 = vaddq_s32(vmulq_n_s32(cr_lo, 23401), vmulq_n_s32(cb_lo, 11277));
                int32x4_t g_uv_1 = vaddq_s32(vmulq_n_s32(cr_hi, 23401), vmulq_n_s32(cb_hi, 11277));
                int32x4_t cb_b_0 = vmulq_n_s32(cb_lo, 58065);
                int32x4_t cb_b_1 = vmulq_n_s32(cb_hi, 58065);

                int32x4x2_t cr_r_0z = vzipq_s32(cr_r_0, cr_r_0);
                int32x4x2_t g_uv_0z = vzipq_s32(g_uv_0, g_uv_0);
                int32x4x2_t cb_b_0z = vzipq_s32(cb_b_0, cb_b_0);
                int32x4x2_t cr_r_1z = vzipq_s32(cr_r_1, cr_r_1);
                int32x4x2_t g_uv_1z = vzipq_s32(g_uv_1, g_uv_1);
                int32x4x2_t cb_b_1z = vzipq_s32(cb_b_1, cb_b_1);

                uint8x8_t r8, g8, b8;
                re2_ycbcr_8px_neon(y1_buf + 0, cr_r_0z.val[0], cr_r_0z.val[1],
                                   g_uv_0z.val[0], g_uv_0z.val[1], cb_b_0z.val[0], cb_b_0z.val[1],
                                   &r8, &g8, &b8);
                re2_pack_rgba5551_8px_neon(out1 + 0, r8, g8, b8);

                re2_ycbcr_8px_neon(y1_buf + 8, cr_r_1z.val[0], cr_r_1z.val[1],
                                   g_uv_1z.val[0], g_uv_1z.val[1], cb_b_1z.val[0], cb_b_1z.val[1],
                                   &r8, &g8, &b8);
                re2_pack_rgba5551_8px_neon(out1 + 8, r8, g8, b8);

                re2_ycbcr_8px_neon(y2_buf + 0, cr_r_0z.val[0], cr_r_0z.val[1],
                                   g_uv_0z.val[0], g_uv_0z.val[1], cb_b_0z.val[0], cb_b_0z.val[1],
                                   &r8, &g8, &b8);
                re2_pack_rgba5551_8px_neon(out2 + 0, r8, g8, b8);

                re2_ycbcr_8px_neon(y2_buf + 8, cr_r_1z.val[0], cr_r_1z.val[1],
                                   g_uv_1z.val[0], g_uv_1z.val[1], cb_b_1z.val[0], cb_b_1z.val[1],
                                   &r8, &g8, &b8);
                re2_pack_rgba5551_8px_neon(out2 + 8, r8, g8, b8);
            } else
#endif
            for (j = 0; j < chunk_pairs; ++j) {
                uint8_t Cb = cb_buf[j];
                uint8_t Cr = cr_buf[j];
                out1[j * 2 + 0] = YCbCr_to_RGBA5551(y1_buf[j * 2 + 0], Cb, Cr);
                out1[j * 2 + 1] = YCbCr_to_RGBA5551(y1_buf[j * 2 + 1], Cb, Cr);
                out2[j * 2 + 0] = YCbCr_to_RGBA5551(y2_buf[j * 2 + 0], Cb, Cr);
                out2[j * 2 + 1] = YCbCr_to_RGBA5551(y2_buf[j * 2 + 1], Cb, Cr);
            }

            dram_store_u16(hle, out1, pDest_1st_row, chunk_px);
            dram_store_u16(hle, out2, pDest_2nd_row, chunk_px);

            pCb += chunk_pairs;
            pCr += chunk_pairs;
            pY_1st_row += chunk_px;
            pY_2nd_row += chunk_px;
            pDest_1st_row += chunk_px * 2;
            pDest_2nd_row += chunk_px * 2;
            pairs_left -= chunk_pairs;
        }

        pLuminance += (nMovieWidth << 1);
        pDestination += (row_stride << 1);
    }

    rsp_break(hle, SP_STATUS_TASKDONE);
}

void decode_video_frame_task(struct hle_t* hle)
{
    uint32_t data_ptr = *dmem_u32(hle, TASK_UCODE_DATA);

    uint32_t pLuminance = *dram_u32(hle, data_ptr);
    uint32_t pCb = *dram_u32(hle, data_ptr + 4);
    uint32_t pCr = *dram_u32(hle, data_ptr + 8);
    uint32_t pDestination = *dram_u32(hle, data_ptr + 12);
    uint32_t nMovieWidth = *dram_u32(hle, data_ptr + 16);
    uint32_t nMovieHeight = *dram_u32(hle, data_ptr + 20);
#if 0 /* unused, but keep it for documentation purpose */
    uint32_t nRowsPerDMEM = *dram_u32(hle, data_ptr + 24);
    uint32_t nDMEMPerFrame = *dram_u32(hle, data_ptr + 28);
    uint32_t nLengthSkipCount = *dram_u32(hle, data_ptr + 32);
#endif
    uint32_t nScreenDMAIncrement = *dram_u32(hle, data_ptr + 36);

    uint32_t i, j;
    uint32_t pY_1st_row, pY_2nd_row, pDest_1st_row, pDest_2nd_row;

    for (i = 0; i < nMovieHeight; i += 2)
    {
        uint32_t total_pairs = (nMovieWidth + 1) >> 1;
        uint32_t pairs_left = total_pairs;

        pY_1st_row = pLuminance;
        pY_2nd_row = pLuminance + nMovieWidth;
        pDest_1st_row = pDestination;
        pDest_2nd_row = pDestination + (nScreenDMAIncrement >> 1);

        while (pairs_left > 0) {
            uint32_t chunk_pairs = (pairs_left >= 8) ? 8 : pairs_left;
            uint32_t chunk_px = chunk_pairs * 2;
            uint8_t cb_buf[8], cr_buf[8];
            uint8_t y1_buf[16], y2_buf[16];
            uint32_t out1[16], out2[16];

            dram_load_u8(hle, cb_buf, pCb, chunk_pairs);
            dram_load_u8(hle, cr_buf, pCr, chunk_pairs);
            dram_load_u8(hle, y1_buf, pY_1st_row, chunk_px);
            dram_load_u8(hle, y2_buf, pY_2nd_row, chunk_px);

#ifdef M64P_RSP_HLE_NEON
            if (chunk_pairs == 8) {
                int16x8_t cb16 = vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(vld1_u8(cb_buf))), vdupq_n_s16(128));
                int16x8_t cr16 = vsubq_s16(vreinterpretq_s16_u16(vmovl_u8(vld1_u8(cr_buf))), vdupq_n_s16(128));
                int32x4_t cb_lo = vmovl_s16(vget_low_s16(cb16));
                int32x4_t cb_hi = vmovl_s16(vget_high_s16(cb16));
                int32x4_t cr_lo = vmovl_s16(vget_low_s16(cr16));
                int32x4_t cr_hi = vmovl_s16(vget_high_s16(cr16));

                int32x4_t cr_r_0 = vmulq_n_s32(cr_lo, 45941);
                int32x4_t cr_r_1 = vmulq_n_s32(cr_hi, 45941);
                int32x4_t g_uv_0 = vaddq_s32(vmulq_n_s32(cr_lo, 23401), vmulq_n_s32(cb_lo, 11277));
                int32x4_t g_uv_1 = vaddq_s32(vmulq_n_s32(cr_hi, 23401), vmulq_n_s32(cb_hi, 11277));
                int32x4_t cb_b_0 = vmulq_n_s32(cb_lo, 58065);
                int32x4_t cb_b_1 = vmulq_n_s32(cb_hi, 58065);

                int32x4x2_t cr_r_0z = vzipq_s32(cr_r_0, cr_r_0);
                int32x4x2_t g_uv_0z = vzipq_s32(g_uv_0, g_uv_0);
                int32x4x2_t cb_b_0z = vzipq_s32(cb_b_0, cb_b_0);
                int32x4x2_t cr_r_1z = vzipq_s32(cr_r_1, cr_r_1);
                int32x4x2_t g_uv_1z = vzipq_s32(g_uv_1, g_uv_1);
                int32x4x2_t cb_b_1z = vzipq_s32(cb_b_1, cb_b_1);

                uint8x8_t r8, g8, b8;
                re2_ycbcr_8px_neon(y1_buf + 0, cr_r_0z.val[0], cr_r_0z.val[1],
                                   g_uv_0z.val[0], g_uv_0z.val[1], cb_b_0z.val[0], cb_b_0z.val[1],
                                   &r8, &g8, &b8);
                re2_pack_rgba8888_8px_neon(out1 + 0, r8, g8, b8);

                re2_ycbcr_8px_neon(y1_buf + 8, cr_r_1z.val[0], cr_r_1z.val[1],
                                   g_uv_1z.val[0], g_uv_1z.val[1], cb_b_1z.val[0], cb_b_1z.val[1],
                                   &r8, &g8, &b8);
                re2_pack_rgba8888_8px_neon(out1 + 8, r8, g8, b8);

                re2_ycbcr_8px_neon(y2_buf + 0, cr_r_0z.val[0], cr_r_0z.val[1],
                                   g_uv_0z.val[0], g_uv_0z.val[1], cb_b_0z.val[0], cb_b_0z.val[1],
                                   &r8, &g8, &b8);
                re2_pack_rgba8888_8px_neon(out2 + 0, r8, g8, b8);

                re2_ycbcr_8px_neon(y2_buf + 8, cr_r_1z.val[0], cr_r_1z.val[1],
                                   g_uv_1z.val[0], g_uv_1z.val[1], cb_b_1z.val[0], cb_b_1z.val[1],
                                   &r8, &g8, &b8);
                re2_pack_rgba8888_8px_neon(out2 + 8, r8, g8, b8);
            } else
#endif
            for (j = 0; j < chunk_pairs; ++j) {
                uint8_t Cb = cb_buf[j];
                uint8_t Cr = cr_buf[j];
                out1[j * 2 + 0] = YCbCr_to_RGBA(y1_buf[j * 2 + 0], Cb, Cr);
                out1[j * 2 + 1] = YCbCr_to_RGBA(y1_buf[j * 2 + 1], Cb, Cr);
                out2[j * 2 + 0] = YCbCr_to_RGBA(y2_buf[j * 2 + 0], Cb, Cr);
                out2[j * 2 + 1] = YCbCr_to_RGBA(y2_buf[j * 2 + 1], Cb, Cr);
            }

            dram_store_u32(hle, out1, pDest_1st_row, chunk_px);
            dram_store_u32(hle, out2, pDest_2nd_row, chunk_px);

            pCb += chunk_pairs;
            pCr += chunk_pairs;
            pY_1st_row += chunk_px;
            pY_2nd_row += chunk_px;
            pDest_1st_row += chunk_px * 4;
            pDest_2nd_row += chunk_px * 4;
            pairs_left -= chunk_pairs;
        }

        pLuminance += (nMovieWidth << 1);
        pDestination += nScreenDMAIncrement;
    }

    rsp_break(hle, SP_STATUS_TASKDONE);
}

void fill_video_double_buffer_16_task(struct hle_t* hle)
{
    uint32_t data_ptr = *dmem_u32(hle, TASK_UCODE_DATA);

    uint32_t pSrc = *dram_u32(hle, data_ptr);
    uint32_t pDest = *dram_u32(hle, data_ptr + 0x4);
    uint32_t src_slice_bytes = *dram_u32(hle, data_ptr + 0x8);
    uint32_t lines_per_slice = *dram_u32(hle, data_ptr + 0xc);
    uint32_t slice_count = *dram_u32(hle, data_ptr + 0x10);
    uint32_t dst_slice_bytes = *dram_u32(hle, data_ptr + 0x1c);

    uint32_t width, height, stride, i, j;

    if (lines_per_slice == 0) {
        rsp_break(hle, SP_STATUS_TASKDONE);
        return;
    }

    width = src_slice_bytes / lines_per_slice;
    height = slice_count * lines_per_slice;
    stride = dst_slice_bytes / lines_per_slice;

    for (i = 0; i < height; i++)
    {
        j = 0;
#ifdef M64P_RSP_HLE_NEON
        if ((pSrc & 3) == (pDest & 3) &&
            (pSrc & 0xffffff) + width <= 0x1000000 &&
            (pDest & 0xffffff) + width <= 0x1000000) {
            if (j < width && ((pSrc + j) & 3) != 0) {
                uint16_t pixel1 = *dram_u16(hle, pSrc + j);
                uint16_t pixel2 = *dram_u16(hle, pDest + j);
                uint16_t pixel = (uint16_t)((((pixel1 | pixel2) | 1u) -
                                             (((pixel1 ^ pixel2) & 0xf7bcu) >> 1)));
                dram_store_u16(hle, &pixel, pDest + j, 1);
                j += 2;
            }
            {
                const uint16x8_t vmask = vdupq_n_u16(0xf7bc);
                const uint16x8_t vone  = vdupq_n_u16(1);
                const uint16_t *src_ptr = (const uint16_t *)(hle->dram + ((pSrc + j) & 0xffffff));
                uint16_t *dst_ptr = (uint16_t *)(hle->dram + ((pDest + j) & 0xffffff));

                while (j + 16 <= width) {
                    uint16x8_t p1 = vld1q_u16(src_ptr);
                    uint16x8_t p2 = vld1q_u16(dst_ptr);
                    uint16x8_t hi = vorrq_u16(vorrq_u16(p1, p2), vone);
                    uint16x8_t diff = vshrq_n_u16(vandq_u16(veorq_u16(p1, p2), vmask), 1);
                    vst1q_u16(dst_ptr, vsubq_u16(hi, diff));
                    src_ptr += 8;
                    dst_ptr += 8;
                    j += 16;
                }
            }
        }
#endif
        for (; j < width; j += 2)
        {
            uint16_t pixel1 = *dram_u16(hle, pSrc + j);
            uint16_t pixel2 = *dram_u16(hle, pDest + j);

            uint16_t r = (uint16_t)((((pixel1 >> 11) & 0x1f) + ((pixel2 >> 11) & 0x1f) + 1) >> 1);
            uint16_t g = (uint16_t)((((pixel1 >> 6)  & 0x1f) + ((pixel2 >> 6)  & 0x1f) + 1) >> 1);
            uint16_t b = (uint16_t)((((pixel1 >> 1)  & 0x1f) + ((pixel2 >> 1)  & 0x1f) + 1) >> 1);

            uint16_t pixel = (uint16_t)((r << 11) | (g << 6) | (b << 1) | 1);
            dram_store_u16(hle, &pixel, pDest + j, 1);
        }
        pSrc += stride;
        pDest += stride;
    }

    rsp_break(hle, SP_STATUS_TASKDONE);
}

void fill_video_double_buffer_task(struct hle_t* hle)
{
    uint32_t data_ptr = *dmem_u32(hle, TASK_UCODE_DATA);

    uint32_t pSrc = *dram_u32(hle, data_ptr);
    uint32_t pDest = *dram_u32(hle, data_ptr + 0x4);
    uint32_t src_slice_bytes = *dram_u32(hle, data_ptr + 0x8);
    uint32_t lines_per_slice = *dram_u32(hle, data_ptr + 0xc);
    uint32_t slice_count = *dram_u32(hle, data_ptr + 0x10);
    uint32_t dst_slice_bytes = *dram_u32(hle, data_ptr + 0x1c);

    uint32_t width, height, stride, i, j;
    uint32_t r, g, b;
    uint32_t pixel, pixel1, pixel2;

    if (lines_per_slice == 0) {
        rsp_break(hle, SP_STATUS_TASKDONE);
        return;
    }

    width = src_slice_bytes / lines_per_slice;
    height = slice_count * lines_per_slice;
    stride = dst_slice_bytes / lines_per_slice;

    for (i = 0; i < height; i++)
    {
        j = 0;
#ifdef M64P_RSP_HLE_NEON
        if ((pSrc & 3) == 0 && (pDest & 3) == 0 &&
            (pSrc & 0xffffff) + width <= 0x1000000 &&
            (pDest & 0xffffff) + width <= 0x1000000) {
            const uint32x4_t alpha_mask = vdupq_n_u32(0xffffff00u);
            const uint8_t *src_ptr = hle->dram + (pSrc & 0xffffff);
            uint8_t *dst_ptr = hle->dram + (pDest & 0xffffff);

            while (j + 16 <= width) {
                uint8x16_t avg = vhaddq_u8(vld1q_u8(src_ptr), vld1q_u8(dst_ptr));
                uint32x4_t masked = vandq_u32(vreinterpretq_u32_u8(avg), alpha_mask);
                vst1q_u32((uint32_t *)dst_ptr, masked);
                src_ptr += 16;
                dst_ptr += 16;
                j += 16;
            }
        }
#endif
        for (; j < width; j += 4)
        {
            pixel1 = *dram_u32(hle, pSrc + j);
            pixel2 = *dram_u32(hle, pDest + j);

            r = (((pixel1 >> 24) & 0xff) + ((pixel2 >> 24) & 0xff)) >> 1;
            g = (((pixel1 >> 16) & 0xff) + ((pixel2 >> 16) & 0xff)) >> 1;
            b = (((pixel1 >> 8)  & 0xff) + ((pixel2 >> 8)  & 0xff)) >> 1;

            pixel = (r << 24) | (g << 16) | (b << 8) | 0;

            dram_store_u32(hle, &pixel, pDest + j, 1);
        }
        pSrc += stride;
        pDest += stride;
    }

    rsp_break(hle, SP_STATUS_TASKDONE);
}
