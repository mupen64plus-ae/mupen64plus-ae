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
    int r, g, b;

    r = (int)(((double)Y * 0.582199097) + (0.701004028 * (double)(Cr - 128)));
    g = (int)(((double)Y * 0.582199097) - (0.357070923 * (double)(Cr - 128)) - (0.172073364 * (double)(Cb - 128)));
    b = (int)(((double)Y * 0.582199097) + (0.886001587 * (double)(Cb - 128)));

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
    uint8_t Y, Cb, Cr;
    uint16_t pixel;
    uint32_t pY_1st_row, pY_2nd_row, pDest_1st_row, pDest_2nd_row;

    if (nRowsPerDMEM == 0)
        nRowsPerDMEM = 4;
    row_stride = nScreenDMAIncrement / nRowsPerDMEM;

    for (i = 0; i < nMovieHeight; i += 2)
    {
        pY_1st_row = pLuminance;
        pY_2nd_row = pLuminance + nMovieWidth;
        pDest_1st_row = pDestination;
        pDest_2nd_row = pDestination + row_stride;

        for (j = 0; j < nMovieWidth; j += 2)
        {
            dram_load_u8(hle, &Cb, pCb++, 1);
            dram_load_u8(hle, &Cr, pCr++, 1);

            /* 1st row */
            dram_load_u8(hle, &Y, pY_1st_row++, 1);
            pixel = YCbCr_to_RGBA5551(Y, Cb, Cr);
            dram_store_u16(hle, &pixel, pDest_1st_row, 1);
            pDest_1st_row += 2;

            dram_load_u8(hle, &Y, pY_1st_row++, 1);
            pixel = YCbCr_to_RGBA5551(Y, Cb, Cr);
            dram_store_u16(hle, &pixel, pDest_1st_row, 1);
            pDest_1st_row += 2;

            /* 2nd row */
            dram_load_u8(hle, &Y, pY_2nd_row++, 1);
            pixel = YCbCr_to_RGBA5551(Y, Cb, Cr);
            dram_store_u16(hle, &pixel, pDest_2nd_row, 1);
            pDest_2nd_row += 2;

            dram_load_u8(hle, &Y, pY_2nd_row++, 1);
            pixel = YCbCr_to_RGBA5551(Y, Cb, Cr);
            dram_store_u16(hle, &pixel, pDest_2nd_row, 1);
            pDest_2nd_row += 2;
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
    uint8_t Y, Cb, Cr;
    uint32_t pixel;
    uint32_t pY_1st_row, pY_2nd_row, pDest_1st_row, pDest_2nd_row;

    for (i = 0; i < nMovieHeight; i += 2)
    {
        pY_1st_row = pLuminance;
        pY_2nd_row = pLuminance + nMovieWidth;
        pDest_1st_row = pDestination;
        pDest_2nd_row = pDestination + (nScreenDMAIncrement >> 1);

        for (j = 0; j < nMovieWidth; j += 2)
        {
            dram_load_u8(hle, &Cb, pCb++, 1);
            dram_load_u8(hle, &Cr, pCr++, 1);

            /*1st row*/
            dram_load_u8(hle, &Y, pY_1st_row++, 1);
            pixel = YCbCr_to_RGBA(Y, Cb, Cr);
            dram_store_u32(hle, &pixel, pDest_1st_row, 1);
            pDest_1st_row += 4;

            dram_load_u8(hle, &Y, pY_1st_row++, 1);
            pixel = YCbCr_to_RGBA(Y, Cb, Cr);
            dram_store_u32(hle, &pixel, pDest_1st_row, 1);
            pDest_1st_row += 4;

            /*2nd row*/
            dram_load_u8(hle, &Y, pY_2nd_row++, 1);
            pixel = YCbCr_to_RGBA(Y, Cb, Cr);
            dram_store_u32(hle, &pixel, pDest_2nd_row, 1);
            pDest_2nd_row += 4;

            dram_load_u8(hle, &Y, pY_2nd_row++, 1);
            pixel = YCbCr_to_RGBA(Y, Cb, Cr);
            dram_store_u32(hle, &pixel, pDest_2nd_row, 1);
            pDest_2nd_row += 4;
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
        for (j = 0; j < width; j += 2)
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
        for (j = 0; j < width; j += 4)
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
