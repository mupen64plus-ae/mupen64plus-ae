/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus-rsp-hle - alist.c                                         *
 *   Mupen64Plus homepage: https://mupen64plus.org/                        *
 *   Copyright (C) 2014 Bobby Smiles                                       *
 *   Copyright (C) 2009 Richard Goedeken                                   *
 *   Copyright (C) 2002 Hacktarux                                          *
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

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "alist.h"
#include "arithmetics.h"
#include "audio.h"
#include "hle_external.h"
#include "hle_internal.h"
#include "memory.h"
#include "neon_helpers.h"

struct ramp_t
{
    int64_t value;
    int64_t step;
    int64_t target;
};

/* local functions */
static int16_t* sample(struct hle_t* hle, unsigned pos)
{
    return (int16_t*)hle->alist_buffer + ((pos ^ S) & 0x7ff);
}

static uint8_t* alist_u8(struct hle_t* hle, uint16_t dmem)
{
    return (uint8_t*)(hle->alist_buffer + ((dmem ^ S8) & 0xfff));
}

static int16_t* alist_s16(struct hle_t* hle, uint16_t dmem)
{
    return (int16_t*)(hle->alist_buffer + (((dmem & ~1u) ^ S16) & 0xfff));
}


static void sample_mix(int16_t* dst, int16_t src, int16_t gain)
{
    *dst = clamp_s16(*dst + ((src * gain) >> 15));
}

static void alist_envmix_mix(size_t n, int16_t** dst, const int16_t* gains, int16_t src)
{
    size_t i;

    for(i = 0; i < n; ++i)
        sample_mix(dst[i], src, gains[i]);
}

static inline int16_t buf_read_s16(const uint8_t* p)
{
    int16_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline int32_t buf_read_s32(const uint8_t* p)
{
    int32_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline void buf_write_s16(uint8_t* p, int16_t v)
{
    memcpy(p, &v, sizeof(v));
}

static inline void buf_write_s32(uint8_t* p, int32_t v)
{
    memcpy(p, &v, sizeof(v));
}

static inline int64_t clamp_q16(int64_t v)
{
    const int64_t lo = -((int64_t)32768 * 65536);
    const int64_t hi = ((int64_t)32767 * 65536) + 65535;
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
}

static int16_t ramp_step(struct ramp_t* ramp, unsigned shift)
{
    if (ramp->step != 0)
    {
        bool target_reached;

        ramp->value += ramp->step;

        target_reached = (ramp->step < 0)
            ? (ramp->value <= ramp->target)
            : (ramp->value >= ramp->target);

        if (target_reached)
        {
            ramp->value = ramp->target;
            ramp->step  = 0;
        }
    }

    return (int16_t)(ramp->value >> shift);
}

#ifdef M64P_RSP_HLE_NEON
static inline bool ptrs_have_partial_overlap8(const int16_t* a, const int16_t* b)
{
    ptrdiff_t diff = a - b;
    if (diff < 0)
        diff = -diff;
    return (diff > 0 && diff < 8);
}

static inline bool envmix_ptrs_safe8(const int16_t* in,
                                     const int16_t* dl, const int16_t* dr,
                                     const int16_t* wl, const int16_t* wr,
                                     bool aux)
{
    if (ptrs_have_partial_overlap8(dl, in) ||
        ptrs_have_partial_overlap8(dr, in) ||
        ptrs_have_partial_overlap8(dl, dr))
        return false;

    if (aux) {
        if (ptrs_have_partial_overlap8(wl, in) ||
            ptrs_have_partial_overlap8(wr, in) ||
            ptrs_have_partial_overlap8(wl, dl) ||
            ptrs_have_partial_overlap8(wl, dr) ||
            ptrs_have_partial_overlap8(wr, dl) ||
            ptrs_have_partial_overlap8(wr, dr) ||
            ptrs_have_partial_overlap8(wl, wr))
            return false;
    }

    return true;
}

static inline void envmix_block8_const_neon(const int16_t* in,
                                            int16_t* dl, int16_t* dr,
                                            int16_t* wl, int16_t* wr,
                                            bool aux,
                                            int16_t g0, int16_t g1,
                                            int16_t g2, int16_t g3,
                                            int16_t mask_l, int16_t mask_r)
{
    int16x8_t vin = vld1q_s16(in);
    int16x8_t vin_l = (mask_l != 0) ? veorq_s16(vin, vdupq_n_s16(mask_l)) : vin;
    int16x8_t vin_r = (mask_r != 0) ? veorq_s16(vin, vdupq_n_s16(mask_r)) : vin;

    /* gains produced by clamp_s16((vol * dry/wet + 0x4000) >> 15) are always
     * in [-32767, 32767] (never -32768), so vqdmulhq_n_s16 is 100% bit-exact. */
    vst1q_s16(dl, vqaddq_s16(vld1q_s16(dl), vqdmulhq_n_s16(vin_l, g0)));
    vst1q_s16(dr, vqaddq_s16(vld1q_s16(dr), vqdmulhq_n_s16(vin_r, g1)));
    if (aux) {
        vst1q_s16(wl, vqaddq_s16(vld1q_s16(wl), vqdmulhq_n_s16(vin_l, g2)));
        vst1q_s16(wr, vqaddq_s16(vld1q_s16(wr), vqdmulhq_n_s16(vin_r, g3)));
    }
}

static inline void envmix_block8_ramp_neon(const int16_t* in,
                                           int16_t* dl, int16_t* dr,
                                           int16_t* wl, int16_t* wr,
                                           bool aux,
                                           int16_t dry, int16_t wet,
                                           struct ramp_t* ramps,
                                           unsigned ramp_shift,
                                           int16_t mask_l, int16_t mask_r)
{
    int16_t l_vols[8];
    int16_t r_vols[8];
    int x;
    int16x8_t vl_vol, vr_vol, vin, vin_l, vin_r, g0, g1;

    for (x = 0; x < 8; ++x) {
        l_vols[x ^ S] = ramp_step(&ramps[0], ramp_shift);
        r_vols[x ^ S] = ramp_step(&ramps[1], ramp_shift);
    }

    vl_vol = vld1q_s16(l_vols);
    vr_vol = vld1q_s16(r_vols);
    vin = vld1q_s16(in);
    vin_l = (mask_l != 0) ? veorq_s16(vin, vdupq_n_s16(mask_l)) : vin;
    vin_r = (mask_r != 0) ? veorq_s16(vin, vdupq_n_s16(mask_r)) : vin;

    g0 = vqrdmulhq_n_s16(vl_vol, dry);
    g1 = vqrdmulhq_n_s16(vr_vol, dry);
    vst1q_s16(dl, vqaddq_s16(vld1q_s16(dl), vqdmulhq_s16(vin_l, g0)));
    vst1q_s16(dr, vqaddq_s16(vld1q_s16(dr), vqdmulhq_s16(vin_r, g1)));
    if (aux) {
        int16x8_t g2 = vqrdmulhq_n_s16(vl_vol, wet);
        int16x8_t g3 = vqrdmulhq_n_s16(vr_vol, wet);
        vst1q_s16(wl, vqaddq_s16(vld1q_s16(wl), vqdmulhq_s16(vin_l, g2)));
        vst1q_s16(wr, vqaddq_s16(vld1q_s16(wr), vqdmulhq_s16(vin_r, g3)));
    }
}
#endif

/* global functions */
void alist_process(struct hle_t* hle, const acmd_callback_t abi[], unsigned int abi_size)
{
    uint32_t w1, w2;
    unsigned int acmd;
    uint32_t data_ptr  = *dmem_u32(hle, TASK_DATA_PTR) & 0xffffff;
    uint32_t data_size = *dmem_u32(hle, TASK_DATA_SIZE);
    const uint32_t *alist;
    const uint32_t *alist_end;

    if ((data_ptr & 3) != 0 || data_ptr >= 0x800000)
        return;

    if (data_size > 0x800000 - data_ptr)
        data_size = 0x800000 - data_ptr;

    alist = dram_u32(hle, data_ptr);
    alist_end = alist + ((data_size & ~7u) >> 2);

    while (alist < alist_end) {
        w1 = *(alist++);
        w2 = *(alist++);

        acmd = (w1 >> 24) & 0x7f;

        if (acmd < abi_size)
            (*abi[acmd])(hle, w1, w2);
        else
            HleWarnMessage(hle->user_defined, "Invalid ABI command %u", acmd);
    }
}

uint32_t alist_get_address(struct hle_t* hle, uint32_t so, const uint32_t *segments, size_t n)
{
    uint8_t  segment = (so >> 24) & 0x3f;
    uint32_t offset  = (so & 0xffffff);

    if (segment >= n) {
        HleWarnMessage(hle->user_defined, "Invalid segment %u", segment);
        return offset;
    }

    return (segments[segment] + offset) & 0xffffff;
}

void alist_set_address(struct hle_t* hle, uint32_t so, uint32_t *segments, size_t n)
{
    uint8_t  segment = (so >> 24) & 0x3f;
    uint32_t offset  = (so & 0xffffff);

    if (segment >= n) {
        HleWarnMessage(hle->user_defined, "Invalid segment %u", segment);
        return;
    }

    segments[segment] = offset;
}

void alist_clear(struct hle_t* hle, uint16_t dmem, uint16_t count)
{
    while (count != 0 && (dmem & 3) != 0) {
        *alist_u8(hle, dmem++) = 0;
        --count;
    }

    while (count >= 4) {
        uint16_t off = dmem & 0xfff;
        uint16_t avail = (uint16_t)(0x1000 - off);
        uint16_t chunk = (count < avail) ? (count & (uint16_t)~3u) : avail;

        memset(hle->alist_buffer + off, 0, chunk);
        dmem += chunk;
        count -= chunk;
    }

    while (count != 0) {
        *alist_u8(hle, dmem++) = 0;
        --count;
    }
}

void alist_load(struct hle_t* hle, uint16_t dmem, uint32_t address, uint16_t count)
{
    uint32_t len;

    if (count == 0)
        return;

    /* enforce DMA alignment constraints */
    dmem    &= 0xffc;
    address  = (address & 0xffffff) & ~7u;
    len      = align(count, 8);
    if (len > 0x1000)
        len = 0x1000;
    if (address >= 0x800000)
        return;
    if (len > 0x800000 - address)
        len = (0x800000 - address) & ~3u;

    while (len != 0) {
        uint32_t avail = 0x1000 - dmem;
        uint32_t chunk = (len < avail) ? len : avail;
        memcpy(hle->alist_buffer + dmem, hle->dram + address, chunk);
        dmem = (uint16_t)((dmem + chunk) & 0xfff);
        address += chunk;
        len -= chunk;
    }
}

void alist_save(struct hle_t* hle, uint16_t dmem, uint32_t address, uint16_t count)
{
    uint32_t len;

    if (count == 0)
        return;

    /* enforce DMA alignment constraints */
    dmem    &= 0xffc;
    address  = (address & 0xffffff) & ~7u;
    len      = align(count, 8);
    if (len > 0x1000)
        len = 0x1000;
    if (address >= 0x800000)
        return;
    if (len > 0x800000 - address)
        len = (0x800000 - address) & ~3u;

    while (len != 0) {
        uint32_t avail = 0x1000 - dmem;
        uint32_t chunk = (len < avail) ? len : avail;
        memcpy(hle->dram + address, hle->alist_buffer + dmem, chunk);
        dmem = (uint16_t)((dmem + chunk) & 0xfff);
        address += chunk;
        len -= chunk;
    }
}

void alist_move(struct hle_t* hle, uint16_t dmemo, uint16_t dmemi, uint16_t count)
{
    if ((dmemo & 3) == (dmemi & 3) && count >= 4) {
        while (count != 0 && (dmemo & 3) != 0) {
            *alist_u8(hle, dmemo++) = *alist_u8(hle, dmemi++);
            --count;
        }

        if (count >= 4) {
            uint16_t chunk = count & (uint16_t)~3u;
            uint32_t out_s = dmemo & 0xfff;
            uint32_t in_s  = dmemi & 0xfff;

            if (out_s + chunk <= 0x1000 && in_s + chunk <= 0x1000 &&
                (out_s + chunk <= in_s || out_s >= in_s + chunk)) {
                memcpy(hle->alist_buffer + out_s, hle->alist_buffer + in_s, chunk);
                dmemo += chunk;
                dmemi += chunk;
                count -= chunk;
            }
        }
    }

    while (count != 0) {
        *alist_u8(hle, dmemo++) = *alist_u8(hle, dmemi++);
        --count;
    }
}

void alist_copy_every_other_sample(struct hle_t* hle, uint16_t dmemo, uint16_t dmemi, uint16_t count)
{
#if defined(M64P_RSP_HLE_NEON) && !defined(M64P_BIG_ENDIAN)
    if (count != 0 && (dmemo & 3) != 0) {
        *alist_s16(hle, dmemo) = *alist_s16(hle, dmemi);
        dmemo += 2;
        dmemi += 4;
        --count;
    }

    if (count >= 8 && (dmemo & 3) == 0 && (dmemi & 1) == 0) {
        uint16_t n = count & (uint16_t)~7u;
        uint32_t out_s = dmemo & 0xfff;
        uint32_t out_e = out_s + (uint32_t)n * 2;
        uint32_t in_s  = dmemi & 0xffc;
        uint32_t in_e  = in_s + (uint32_t)n * 4;

        if (out_e <= 0x1000 && in_e <= 0x1000 &&
            (out_e <= in_s || out_s >= in_e || out_s <= in_s)) {
            uint16_t* dst = (uint16_t*)(hle->alist_buffer + out_s);
            const uint16_t* src = (const uint16_t*)(hle->alist_buffer + in_s);
            bool pick_odd = ((dmemi & 3) == 0);
            uint16_t rem = n;

            while (rem != 0) {
                uint16x8x2_t pair = vld2q_u16(src);
                uint16x8_t picked = pick_odd ? pair.val[1] : pair.val[0];
                vst1q_u16(dst, vrev32q_u16(picked));
                src += 16;
                dst += 8;
                rem -= 8;
            }

            dmemo += (uint16_t)(n * 2);
            dmemi += (uint16_t)(n * 4);
            count -= n;
        }
    }
#endif
    while (count != 0) {
        *alist_s16(hle, dmemo) = *alist_s16(hle, dmemi);
        dmemo += 2;
        dmemi += 4;
        --count;
    }
}

void alist_repeat64(struct hle_t* hle, uint16_t dmemo, uint16_t dmemi, uint8_t count)
{
    uint16_t buffer[64];
    unsigned i;

    if (count == 0)
        return;

    if ((dmemi & 3) == 0 && (dmemi & 0xfff) + 128 <= 0x1000 && (dmemo & 3) == 0) {
        memcpy(buffer, hle->alist_buffer + (dmemi & 0xfff), 128);

        while (count != 0) {
            uint16_t off = dmemo & 0xfff;
            if (off + 128 <= 0x1000) {
                memcpy(hle->alist_buffer + off, buffer, 128);
            } else {
                uint16_t first = (uint16_t)(0x1000 - off);
                memcpy(hle->alist_buffer + off, buffer, first);
                memcpy(hle->alist_buffer, (const uint8_t*)buffer + first, 128 - first);
            }
            dmemo += 128;
            --count;
        }
    } else {
        for (i = 0; i < 64; ++i)
            buffer[i] = (uint16_t)*alist_s16(hle, (uint16_t)(dmemi + i * 2));

        while (count != 0) {
            for (i = 0; i < 64; ++i, dmemo += 2)
                *alist_s16(hle, dmemo) = (int16_t)buffer[i];
            --count;
        }
    }
}

void alist_copy_blocks(struct hle_t* hle, uint16_t dmemo, uint16_t dmemi, uint16_t block_size, uint8_t count)
{
    int block_left = count;

    if (count == 0 || block_size == 0)
        return;

    do
    {
        int bytes_left = block_size;

        do
        {
            uint16_t out_off = dmemo & 0xfff;
            uint16_t in_off  = dmemi & 0xfff;

            if ((dmemo & 3) == 0 && (dmemi & 3) == 0 &&
                out_off + 0x20 <= 0x1000 && in_off + 0x20 <= 0x1000) {
                memcpy(hle->alist_buffer + out_off, hle->alist_buffer + in_off, 0x20);
            } else {
                unsigned i;
                for (i = 0; i < 0x20; ++i)
                    *alist_u8(hle, (uint16_t)(dmemo + i)) = *alist_u8(hle, (uint16_t)(dmemi + i));
            }
            bytes_left -= 0x20;

            dmemi += 0x20;
            dmemo += 0x20;

        } while(bytes_left > 0);

        --block_left;
    } while(block_left > 0);
}

void alist_interleave(struct hle_t* hle, uint16_t dmemo, uint16_t left, uint16_t right, uint16_t count)
{
    uint32_t pairs = count >> 2;
    uint32_t out_off = dmemo & 0xffe;
    uint32_t l_off   = left  & 0xffe;
    uint32_t r_off   = right & 0xffe;

    if (pairs == 0)
        return;

    if ((out_off & 3) == 0 && (l_off & 3) == 0 && (r_off & 3) == 0 &&
        out_off + pairs * 8 <= 0x1000 &&
        l_off   + pairs * 4 <= 0x1000 &&
        r_off   + pairs * 4 <= 0x1000) {
        uint16_t       *dst  = (uint16_t*)(hle->alist_buffer + out_off);
        const uint16_t *srcL = (uint16_t*)(hle->alist_buffer + l_off);
        const uint16_t *srcR = (uint16_t*)(hle->alist_buffer + r_off);

#ifdef M64P_RSP_HLE_NEON
        if (pairs >= 4 &&
            (dst + (size_t)pairs * 4 <= srcL || dst >= srcL + (size_t)pairs * 2) &&
            (dst + (size_t)pairs * 4 <= srcR || dst >= srcR + (size_t)pairs * 2)) {
            while (pairs >= 4) {
                uint16x8_t vL = vld1q_u16(srcL);
                uint16x8_t vR = vld1q_u16(srcR);
                uint16x8x2_t out;
#ifdef M64P_BIG_ENDIAN
                out.val[0] = vL;
                out.val[1] = vR;
#else
                out.val[0] = vrev32q_u16(vR);
                out.val[1] = vrev32q_u16(vL);
#endif
                vst2q_u16(dst, out);
                srcL += 8;
                srcR += 8;
                dst += 16;
                pairs -= 4;
            }
        }
#endif

        while(pairs != 0) {
            uint16_t l1 = *(srcL++);
            uint16_t l2 = *(srcL++);
            uint16_t r1 = *(srcR++);
            uint16_t r2 = *(srcR++);

#ifdef M64P_BIG_ENDIAN
            *(dst++) = l1;
            *(dst++) = r1;
            *(dst++) = l2;
            *(dst++) = r2;
#else
            *(dst++) = r2;
            *(dst++) = l2;
            *(dst++) = r1;
            *(dst++) = l1;
#endif
            --pairs;
        }
    } else {
        uint32_t samples = pairs * 2;
        while (samples != 0) {
            int16_t l = *alist_s16(hle, left);
            int16_t r = *alist_s16(hle, right);
            *alist_s16(hle, dmemo)     = l;
            *alist_s16(hle, dmemo + 2) = r;
            left  += 2;
            right += 2;
            dmemo += 4;
            --samples;
        }
    }
}


void alist_envmix_exp(
        struct hle_t* hle,
        bool init,
        bool aux,
        uint16_t dmem_dl, uint16_t dmem_dr,
        uint16_t dmem_wl, uint16_t dmem_wr,
        uint16_t dmemi, uint16_t count,
        int16_t dry, int16_t wet,
        const int16_t *vol,
        const int16_t *target,
        const int32_t *rate,
        uint32_t address)
{
    size_t n = (aux) ? 4 : 2;
    uint32_t in_off = dmemi   & 0xffe;
    uint32_t dl_off = dmem_dl & 0xffe;
    uint32_t dr_off = dmem_dr & 0xffe;
    uint32_t wl_off = dmem_wl & 0xffe;
    uint32_t wr_off = dmem_wr & 0xffe;
    uint32_t block_bytes = align(count, 16);
    bool fast_dmem;

    struct ramp_t ramps[2];
    int64_t exp_seq[2];
    int32_t exp_rates[2];

    uint32_t ptr = 0;
    int x;
    uint32_t y;
    uint8_t save_buffer[80];

    address &= 0xffffff;
    if (address > 0x800000 - sizeof(save_buffer))
        return;

    memcpy(save_buffer, hle->dram + address, sizeof(save_buffer));
    if (init) {
        ramps[0].value  = (int64_t)vol[0] * 65536;
        ramps[1].value  = (int64_t)vol[1] * 65536;
        ramps[0].target = (int64_t)target[0] * 65536;
        ramps[1].target = (int64_t)target[1] * 65536;
        exp_rates[0]    = rate[0];
        exp_rates[1]    = rate[1];
        /* Hardware multiplies by rate once on block 0 (sm64_aspMain 0x1c08..0x1c34) */
        exp_seq[0]      = ramps[0].value;
        exp_seq[1]      = ramps[1].value;
    } else {
        wet             = buf_read_s16(save_buffer +  0);
        dry             = buf_read_s16(save_buffer +  4);
        ramps[0].target = buf_read_s32(save_buffer +  8);
        ramps[1].target = buf_read_s32(save_buffer + 12);
        exp_rates[0]    = buf_read_s32(save_buffer + 16);
        exp_rates[1]    = buf_read_s32(save_buffer + 20);
        exp_seq[0]      = buf_read_s32(save_buffer + 24);
        exp_seq[1]      = buf_read_s32(save_buffer + 28);
        ramps[0].value  = buf_read_s32(save_buffer + 32);
        ramps[1].value  = buf_read_s32(save_buffer + 36);
    }

    /* init which ensures ramp.step != 0 iff ramp.value != ramp.target */
    ramps[0].step = ramps[0].target - ramps[0].value;
    ramps[1].step = ramps[1].target - ramps[1].value;

    fast_dmem = (in_off & 3) == 0 && (dl_off & 3) == 0 && (dr_off & 3) == 0 &&
                in_off + block_bytes <= 0x1000 &&
                dl_off + block_bytes <= 0x1000 &&
                dr_off + block_bytes <= 0x1000 &&
                (!aux || ((wl_off & 3) == 0 && (wr_off & 3) == 0 &&
                          wl_off + block_bytes <= 0x1000 &&
                          wr_off + block_bytes <= 0x1000));

    if (fast_dmem) {
        const int16_t* const in = (int16_t*)(hle->alist_buffer + in_off);
        int16_t* const dl = (int16_t*)(hle->alist_buffer + dl_off);
        int16_t* const dr = (int16_t*)(hle->alist_buffer + dr_off);
        int16_t* const wl = (int16_t*)(hle->alist_buffer + wl_off);
        int16_t* const wr = (int16_t*)(hle->alist_buffer + wr_off);

#ifdef M64P_RSP_HLE_NEON
        if (envmix_ptrs_safe8(in, dl, dr, wl, wr, aux)) {
            for (y = 0; y < count; y += 16) {
                if (ramps[0].step != 0) {
                    exp_seq[0] = clamp_q16((exp_seq[0] * (int64_t)exp_rates[0]) >> 16);
                    ramps[0].step = (exp_seq[0] - ramps[0].value) >> 3;
                }

                if (ramps[1].step != 0) {
                    exp_seq[1] = clamp_q16((exp_seq[1] * (int64_t)exp_rates[1]) >> 16);
                    ramps[1].step = (exp_seq[1] - ramps[1].value) >> 3;
                }

                if (ramps[0].step == 0 && ramps[1].step == 0) {
                    int16_t l_vol = ramp_step(&ramps[0], 16);
                    int16_t r_vol = ramp_step(&ramps[1], 16);
                    int16_t g0 = clamp_s16((l_vol * dry + 0x4000) >> 15);
                    int16_t g1 = clamp_s16((r_vol * dry + 0x4000) >> 15);
                    int16_t g2 = clamp_s16((l_vol * wet + 0x4000) >> 15);
                    int16_t g3 = clamp_s16((r_vol * wet + 0x4000) >> 15);

                    envmix_block8_const_neon(in + ptr, dl + ptr, dr + ptr,
                                             wl + ptr, wr + ptr, aux,
                                             g0, g1, g2, g3, 0, 0);
                } else {
                    envmix_block8_ramp_neon(in + ptr, dl + ptr, dr + ptr,
                                            wl + ptr, wr + ptr, aux,
                                            dry, wet, ramps, 16, 0, 0);
                }
                ptr += 8;
            }
            goto save_exp;
        }
#endif
        for (y = 0; y < count; y += 16) {
            if (ramps[0].step != 0) {
                exp_seq[0] = clamp_q16((exp_seq[0] * (int64_t)exp_rates[0]) >> 16);
                ramps[0].step = (exp_seq[0] - ramps[0].value) >> 3;
            }

            if (ramps[1].step != 0) {
                exp_seq[1] = clamp_q16((exp_seq[1] * (int64_t)exp_rates[1]) >> 16);
                ramps[1].step = (exp_seq[1] - ramps[1].value) >> 3;
            }

            for (x = 0; x < 8; ++x) {
                int16_t  gains[4];
                int16_t* buffers[4];
                int16_t l_vol = ramp_step(&ramps[0], 16);
                int16_t r_vol = ramp_step(&ramps[1], 16);

                buffers[0] = dl + (ptr^S);
                buffers[1] = dr + (ptr^S);
                buffers[2] = wl + (ptr^S);
                buffers[3] = wr + (ptr^S);

                gains[0] = clamp_s16((l_vol * dry + 0x4000) >> 15);
                gains[1] = clamp_s16((r_vol * dry + 0x4000) >> 15);
                gains[2] = clamp_s16((l_vol * wet + 0x4000) >> 15);
                gains[3] = clamp_s16((r_vol * wet + 0x4000) >> 15);

                alist_envmix_mix(n, buffers, gains, in[ptr^S]);
                ++ptr;
            }
        }
    } else {
        for (y = 0; y < count; y += 16) {
            if (ramps[0].step != 0) {
                exp_seq[0] = clamp_q16((exp_seq[0] * (int64_t)exp_rates[0]) >> 16);
                ramps[0].step = (exp_seq[0] - ramps[0].value) >> 3;
            }

            if (ramps[1].step != 0) {
                exp_seq[1] = clamp_q16((exp_seq[1] * (int64_t)exp_rates[1]) >> 16);
                ramps[1].step = (exp_seq[1] - ramps[1].value) >> 3;
            }

            for (x = 0; x < 8; ++x) {
                int16_t  gains[4];
                int16_t* buffers[4];
                int16_t l_vol = ramp_step(&ramps[0], 16);
                int16_t r_vol = ramp_step(&ramps[1], 16);

                buffers[0] = alist_s16(hle, (uint16_t)dl_off);
                buffers[1] = alist_s16(hle, (uint16_t)dr_off);
                buffers[2] = alist_s16(hle, (uint16_t)wl_off);
                buffers[3] = alist_s16(hle, (uint16_t)wr_off);

                gains[0] = clamp_s16((l_vol * dry + 0x4000) >> 15);
                gains[1] = clamp_s16((r_vol * dry + 0x4000) >> 15);
                gains[2] = clamp_s16((l_vol * wet + 0x4000) >> 15);
                gains[3] = clamp_s16((r_vol * wet + 0x4000) >> 15);

                alist_envmix_mix(n, buffers, gains, *alist_s16(hle, (uint16_t)in_off));

                in_off = (in_off + 2) & 0xfff;
                dl_off = (dl_off + 2) & 0xfff;
                dr_off = (dr_off + 2) & 0xfff;
                wl_off = (wl_off + 2) & 0xfff;
                wr_off = (wr_off + 2) & 0xfff;
            }
        }
    }

#ifdef M64P_RSP_HLE_NEON
save_exp:
#endif
    buf_write_s16(save_buffer +  0, wet);
    buf_write_s16(save_buffer +  4, dry);
    buf_write_s32(save_buffer +  8, (int32_t)ramps[0].target);
    buf_write_s32(save_buffer + 12, (int32_t)ramps[1].target);
    buf_write_s32(save_buffer + 16, exp_rates[0]);
    buf_write_s32(save_buffer + 20, exp_rates[1]);
    buf_write_s32(save_buffer + 24, (int32_t)exp_seq[0]);
    buf_write_s32(save_buffer + 28, (int32_t)exp_seq[1]);
    buf_write_s32(save_buffer + 32, (int32_t)ramps[0].value);
    buf_write_s32(save_buffer + 36, (int32_t)ramps[1].value);
    memcpy(hle->dram + address, save_buffer, sizeof(save_buffer));
}

void alist_envmix_ge(
        struct hle_t* hle,
        bool init,
        bool aux,
        uint16_t dmem_dl, uint16_t dmem_dr,
        uint16_t dmem_wl, uint16_t dmem_wr,
        uint16_t dmemi, uint16_t count,
        int16_t dry, int16_t wet,
        const int16_t *vol,
        const int16_t *target,
        const int32_t *rate,
        uint32_t address)
{
    unsigned k;
    size_t n = (aux) ? 4 : 2;
    uint32_t samples = count >> 1;
    uint32_t in_off = dmemi   & 0xffe;
    uint32_t dl_off = dmem_dl & 0xffe;
    uint32_t dr_off = dmem_dr & 0xffe;
    uint32_t wl_off = dmem_wl & 0xffe;
    uint32_t wr_off = dmem_wr & 0xffe;
    bool fast_dmem;

    struct ramp_t ramps[2];
    uint8_t save_buffer[80];

    address &= 0xffffff;
    if (address > 0x800000 - sizeof(save_buffer))
        return;

    /* Represent linear ramps in Q16.19 so step = full Q16.16 rate (= rate/8 in Q16.16)
     * with zero truncation drift (matches ge_aspMain/dkr_aspMain 8-lane stepping). */
    memcpy(save_buffer, hle->dram + address, sizeof(save_buffer));
    if (init) {
        ramps[0].value  = (int64_t)vol[0] * (1LL << 19);
        ramps[1].value  = (int64_t)vol[1] * (1LL << 19);
        ramps[0].target = (int64_t)target[0] * (1LL << 19);
        ramps[1].target = (int64_t)target[1] * (1LL << 19);
        ramps[0].step   = rate[0];
        ramps[1].step   = rate[1];
    } else {
        wet             = buf_read_s16(save_buffer +  0);
        dry             = buf_read_s16(save_buffer +  4);
        ramps[0].target = (int64_t)buf_read_s32(save_buffer +  8) * 8;
        ramps[1].target = (int64_t)buf_read_s32(save_buffer + 12) * 8;
        ramps[0].step   = buf_read_s32(save_buffer + 16);
        ramps[1].step   = buf_read_s32(save_buffer + 20);
        ramps[0].value  = (int64_t)buf_read_s32(save_buffer + 32) * 8 + (buf_read_s32(save_buffer + 24) & 7);
        ramps[1].value  = (int64_t)buf_read_s32(save_buffer + 36) * 8 + (buf_read_s32(save_buffer + 28) & 7);
    }

    fast_dmem = (in_off & 3) == 0 && (dl_off & 3) == 0 && (dr_off & 3) == 0 &&
                in_off + samples * 2 <= 0x1000 &&
                dl_off + samples * 2 <= 0x1000 &&
                dr_off + samples * 2 <= 0x1000 &&
                (!aux || ((wl_off & 3) == 0 && (wr_off & 3) == 0 &&
                          wl_off + samples * 2 <= 0x1000 &&
                          wr_off + samples * 2 <= 0x1000));

    k = 0;
    if (fast_dmem) {
        const int16_t* const in = (int16_t*)(hle->alist_buffer + in_off);
        int16_t* const dl = (int16_t*)(hle->alist_buffer + dl_off);
        int16_t* const dr = (int16_t*)(hle->alist_buffer + dr_off);
        int16_t* const wl = (int16_t*)(hle->alist_buffer + wl_off);
        int16_t* const wr = (int16_t*)(hle->alist_buffer + wr_off);

#ifdef M64P_RSP_HLE_NEON
        if (envmix_ptrs_safe8(in, dl, dr, wl, wr, aux)) {
            while (k + 8 <= samples && (ramps[0].step != 0 || ramps[1].step != 0)) {
                envmix_block8_ramp_neon(in + k, dl + k, dr + k,
                                        wl + k, wr + k, aux,
                                        dry, wet, ramps, 19, 0, 0);
                k += 8;
            }

            if (k + 8 <= samples && ramps[0].step == 0 && ramps[1].step == 0) {
                int16_t l_vol = ramp_step(&ramps[0], 19);
                int16_t r_vol = ramp_step(&ramps[1], 19);
                int16_t g0 = clamp_s16((l_vol * dry + 0x4000) >> 15);
                int16_t g1 = clamp_s16((r_vol * dry + 0x4000) >> 15);
                int16_t g2 = clamp_s16((l_vol * wet + 0x4000) >> 15);
                int16_t g3 = clamp_s16((r_vol * wet + 0x4000) >> 15);

                for (; k + 8 <= samples; k += 8) {
                    envmix_block8_const_neon(in + k, dl + k, dr + k,
                                             wl + k, wr + k, aux,
                                             g0, g1, g2, g3, 0, 0);
                }
            }
        }
#endif
        for (; k < samples; ++k) {
            int16_t  gains[4];
            int16_t* buffers[4];
            int16_t l_vol = ramp_step(&ramps[0], 19);
            int16_t r_vol = ramp_step(&ramps[1], 19);

            buffers[0] = dl + (k^S);
            buffers[1] = dr + (k^S);
            buffers[2] = wl + (k^S);
            buffers[3] = wr + (k^S);

            gains[0] = clamp_s16((l_vol * dry + 0x4000) >> 15);
            gains[1] = clamp_s16((r_vol * dry + 0x4000) >> 15);
            gains[2] = clamp_s16((l_vol * wet + 0x4000) >> 15);
            gains[3] = clamp_s16((r_vol * wet + 0x4000) >> 15);

            alist_envmix_mix(n, buffers, gains, in[k^S]);
        }
    } else {
        for (; k < samples; ++k) {
            int16_t  gains[4];
            int16_t* buffers[4];
            int16_t l_vol = ramp_step(&ramps[0], 19);
            int16_t r_vol = ramp_step(&ramps[1], 19);

            buffers[0] = alist_s16(hle, (uint16_t)dl_off);
            buffers[1] = alist_s16(hle, (uint16_t)dr_off);
            buffers[2] = alist_s16(hle, (uint16_t)wl_off);
            buffers[3] = alist_s16(hle, (uint16_t)wr_off);

            gains[0] = clamp_s16((l_vol * dry + 0x4000) >> 15);
            gains[1] = clamp_s16((r_vol * dry + 0x4000) >> 15);
            gains[2] = clamp_s16((l_vol * wet + 0x4000) >> 15);
            gains[3] = clamp_s16((r_vol * wet + 0x4000) >> 15);

            alist_envmix_mix(n, buffers, gains, *alist_s16(hle, (uint16_t)in_off));

            in_off = (in_off + 2) & 0xfff;
            dl_off = (dl_off + 2) & 0xfff;
            dr_off = (dr_off + 2) & 0xfff;
            wl_off = (wl_off + 2) & 0xfff;
            wr_off = (wr_off + 2) & 0xfff;
        }
    }

    buf_write_s16(save_buffer +  0, wet);
    buf_write_s16(save_buffer +  4, dry);
    buf_write_s32(save_buffer +  8, (int32_t)(ramps[0].target >> 3));
    buf_write_s32(save_buffer + 12, (int32_t)(ramps[1].target >> 3));
    buf_write_s32(save_buffer + 16, (int32_t)ramps[0].step);
    buf_write_s32(save_buffer + 20, (int32_t)ramps[1].step);
    buf_write_s32(save_buffer + 24, (int32_t)(ramps[0].value & 7));
    buf_write_s32(save_buffer + 28, (int32_t)(ramps[1].value & 7));
    buf_write_s32(save_buffer + 32, (int32_t)(ramps[0].value >> 3));
    buf_write_s32(save_buffer + 36, (int32_t)(ramps[1].value >> 3));
    memcpy(hle->dram + address, save_buffer, sizeof(save_buffer));
}

void alist_envmix_lin(
        struct hle_t* hle,
        bool init,
        bool surround,
        uint16_t dmem_dl, uint16_t dmem_dr,
        uint16_t dmem_wl, uint16_t dmem_wr,
        uint16_t dmemi, uint16_t count,
        int16_t dry, int16_t wet,
        const int16_t *vol,
        const int16_t *target,
        const int32_t *rate,
        uint32_t address)
{
    size_t k;
    uint32_t samples = count >> 1;
    uint32_t in_off = dmemi   & 0xffe;
    uint32_t dl_off = dmem_dl & 0xffe;
    uint32_t dr_off = dmem_dr & 0xffe;
    uint32_t wl_off = dmem_wl & 0xffe;
    uint32_t wr_off = dmem_wr & 0xffe;
    bool fast_dmem;
    struct ramp_t ramps[2];
    uint8_t save_buffer[80];
    int16_t mask_l, mask_r;

    address &= 0xffffff;
    if (address > 0x800000 - sizeof(save_buffer))
        return;

    /* Q16.19 linear ramp: step = full Q16.16 rate (= rate/8 in Q16.16), zero drift */
    memcpy(save_buffer, hle->dram + address, sizeof(save_buffer));
    if (init) {
        ramps[0].step   = rate[0];
        ramps[0].value  = (int64_t)vol[0] * (1LL << 19);
        ramps[0].target = (int64_t)target[0] * (1LL << 19);
        ramps[1].step   = rate[1];
        ramps[1].value  = (int64_t)vol[1] * (1LL << 19);
        ramps[1].target = (int64_t)target[1] * (1LL << 19);
    }
    else {
        wet             = buf_read_s16(save_buffer +  0);
        dry             = buf_read_s16(save_buffer +  4);
        ramps[0].target = (int64_t)buf_read_s16(save_buffer +  8) * (1LL << 19);
        ramps[1].target = (int64_t)buf_read_s16(save_buffer + 12) * (1LL << 19);
        ramps[0].step   = buf_read_s32(save_buffer + 16);
        ramps[1].step   = buf_read_s32(save_buffer + 20);
        ramps[0].value  = (int64_t)buf_read_s32(save_buffer + 32) * 8 + (buf_read_s32(save_buffer + 24) & 7);
        ramps[1].value  = (int64_t)buf_read_s32(save_buffer + 36) * 8 + (buf_read_s32(save_buffer + 28) & 7);
    }

    /* Dolby Pro Logic surround phase inversion (DK64/PD/CBFD n_aspMain):
     * dry & 1 inverts Left (dry_L, wet_L); wet & 1 inverts Right (dry_R, wet_R). */
    mask_l = surround ? (int16_t)(0 - (dry & 1)) : 0;
    mask_r = surround ? (int16_t)(0 - (wet & 1)) : 0;

    fast_dmem = (in_off & 3) == 0 && (dl_off & 3) == 0 && (dr_off & 3) == 0 &&
                (wl_off & 3) == 0 && (wr_off & 3) == 0 &&
                in_off + samples * 2 <= 0x1000 &&
                dl_off + samples * 2 <= 0x1000 &&
                dr_off + samples * 2 <= 0x1000 &&
                wl_off + samples * 2 <= 0x1000 &&
                wr_off + samples * 2 <= 0x1000;

    k = 0;
    if (fast_dmem) {
        const int16_t * const in = (int16_t*)(hle->alist_buffer + in_off);
        int16_t* const dl = (int16_t*)(hle->alist_buffer + dl_off);
        int16_t* const dr = (int16_t*)(hle->alist_buffer + dr_off);
        int16_t* const wl = (int16_t*)(hle->alist_buffer + wl_off);
        int16_t* const wr = (int16_t*)(hle->alist_buffer + wr_off);

#ifdef M64P_RSP_HLE_NEON
        if (envmix_ptrs_safe8(in, dl, dr, wl, wr, true)) {
            while (k + 8 <= samples && (ramps[0].step != 0 || ramps[1].step != 0)) {
                envmix_block8_ramp_neon(in + k, dl + k, dr + k,
                                        wl + k, wr + k, true,
                                        dry, wet, ramps, 19, mask_l, mask_r);
                k += 8;
            }

            if (k + 8 <= samples && ramps[0].step == 0 && ramps[1].step == 0) {
                int16_t l_vol = ramp_step(&ramps[0], 19);
                int16_t r_vol = ramp_step(&ramps[1], 19);
                int16_t g0 = clamp_s16((l_vol * dry + 0x4000) >> 15);
                int16_t g1 = clamp_s16((r_vol * dry + 0x4000) >> 15);
                int16_t g2 = clamp_s16((l_vol * wet + 0x4000) >> 15);
                int16_t g3 = clamp_s16((r_vol * wet + 0x4000) >> 15);

                for (; k + 8 <= samples; k += 8) {
                    envmix_block8_const_neon(in + k, dl + k, dr + k,
                                             wl + k, wr + k, true,
                                             g0, g1, g2, g3, mask_l, mask_r);
                }
            }
        }
#endif
        for (; k < samples; ++k) {
            int16_t l_vol = ramp_step(&ramps[0], 19);
            int16_t r_vol = ramp_step(&ramps[1], 19);
            int16_t s = in[k^S];
            int16_t sl = (int16_t)(s ^ mask_l);
            int16_t sr = (int16_t)(s ^ mask_r);

            int16_t g0 = clamp_s16((l_vol * dry + 0x4000) >> 15);
            int16_t g1 = clamp_s16((r_vol * dry + 0x4000) >> 15);
            int16_t g2 = clamp_s16((l_vol * wet + 0x4000) >> 15);
            int16_t g3 = clamp_s16((r_vol * wet + 0x4000) >> 15);

            sample_mix(dl + (k^S), sl, g0);
            sample_mix(dr + (k^S), sr, g1);
            sample_mix(wl + (k^S), sl, g2);
            sample_mix(wr + (k^S), sr, g3);
        }
    } else {
        for (; k < samples; ++k) {
            int16_t l_vol = ramp_step(&ramps[0], 19);
            int16_t r_vol = ramp_step(&ramps[1], 19);
            int16_t s = *alist_s16(hle, (uint16_t)in_off);
            int16_t sl = (int16_t)(s ^ mask_l);
            int16_t sr = (int16_t)(s ^ mask_r);

            int16_t g0 = clamp_s16((l_vol * dry + 0x4000) >> 15);
            int16_t g1 = clamp_s16((r_vol * dry + 0x4000) >> 15);
            int16_t g2 = clamp_s16((l_vol * wet + 0x4000) >> 15);
            int16_t g3 = clamp_s16((r_vol * wet + 0x4000) >> 15);

            sample_mix(alist_s16(hle, (uint16_t)dl_off), sl, g0);
            sample_mix(alist_s16(hle, (uint16_t)dr_off), sr, g1);
            sample_mix(alist_s16(hle, (uint16_t)wl_off), sl, g2);
            sample_mix(alist_s16(hle, (uint16_t)wr_off), sr, g3);

            in_off = (in_off + 2) & 0xfff;
            dl_off = (dl_off + 2) & 0xfff;
            dr_off = (dr_off + 2) & 0xfff;
            wl_off = (wl_off + 2) & 0xfff;
            wr_off = (wr_off + 2) & 0xfff;
        }
    }

    buf_write_s16(save_buffer +  0, wet);
    buf_write_s16(save_buffer +  4, dry);
    buf_write_s16(save_buffer +  8, (int16_t)(ramps[0].target >> 19));
    buf_write_s16(save_buffer + 12, (int16_t)(ramps[1].target >> 19));
    buf_write_s32(save_buffer + 16, (int32_t)ramps[0].step);
    buf_write_s32(save_buffer + 20, (int32_t)ramps[1].step);
    buf_write_s32(save_buffer + 24, (int32_t)(ramps[0].value & 7));
    buf_write_s32(save_buffer + 28, (int32_t)(ramps[1].value & 7));
    buf_write_s32(save_buffer + 32, (int32_t)(ramps[0].value >> 3));
    buf_write_s32(save_buffer + 36, (int32_t)(ramps[1].value >> 3));
    memcpy(hle->dram + address, save_buffer, sizeof(save_buffer));
}

void alist_envmix_nead(
        struct hle_t* hle,
        bool swap_wet_LR,
        uint16_t dmem_dl,
        uint16_t dmem_dr,
        uint16_t dmem_wl,
        uint16_t dmem_wr,
        uint16_t dmemi,
        unsigned count,
        uint16_t *env_values,
        uint16_t *env_steps,
        const int16_t *xors)
{
    uint32_t in_off = dmemi   & 0xffe;
    uint32_t dl_off = dmem_dl & 0xffe;
    uint32_t dr_off = dmem_dr & 0xffe;
    uint32_t wl_off = dmem_wl & 0xffe;
    uint32_t wr_off = dmem_wr & 0xffe;

    /* make sure count is a multiple of 8 */
    count = align(count, 8);
    if (count == 0)
        return;

    if (swap_wet_LR) {
        uint32_t tmp = wl_off;
        wl_off = wr_off;
        wr_off = tmp;
    }

    if ((in_off & 3) == 0 && (dl_off & 3) == 0 && (dr_off & 3) == 0 &&
        (wl_off & 3) == 0 && (wr_off & 3) == 0 &&
        in_off + count * 2 <= 0x1000 &&
        dl_off + count * 2 <= 0x1000 &&
        dr_off + count * 2 <= 0x1000 &&
        wl_off + count * 2 <= 0x1000 &&
        wr_off + count * 2 <= 0x1000) {
        int16_t *in = (int16_t*)(hle->alist_buffer + in_off);
        int16_t *dl = (int16_t*)(hle->alist_buffer + dl_off);
        int16_t *dr = (int16_t*)(hle->alist_buffer + dr_off);
        int16_t *wl = (int16_t*)(hle->alist_buffer + wl_off);
        int16_t *wr = (int16_t*)(hle->alist_buffer + wr_off);

#ifdef M64P_RSP_HLE_NEON
        if (envmix_ptrs_safe8(in, dl, dr, wl, wr, true)) {
            const int16x8_t vxor0 = vdupq_n_s16(xors[0]);
            const int16x8_t vxor1 = vdupq_n_s16(xors[1]);
            const int16x8_t vxor2 = vdupq_n_s16(xors[2]);
            const int16x8_t vxor3 = vdupq_n_s16(xors[3]);

            while (count != 0) {
                int32_t e0 = (int32_t)env_values[0];
                int32_t e1 = (int32_t)env_values[1];
                int32_t e2 = (int32_t)env_values[2];

                int16x8_t vin = vld1q_s16(in);
                int32x4_t in_lo = vmovl_s16(vget_low_s16(vin));
                int32x4_t in_hi = vmovl_s16(vget_high_s16(vin));

                int16x8_t vl = veorq_s16(vcombine_s16(vshrn_n_s32(vmulq_n_s32(in_lo, e0), 16),
                                                      vshrn_n_s32(vmulq_n_s32(in_hi, e0), 16)), vxor0);
                int16x8_t vr = veorq_s16(vcombine_s16(vshrn_n_s32(vmulq_n_s32(in_lo, e1), 16),
                                                      vshrn_n_s32(vmulq_n_s32(in_hi, e1), 16)), vxor1);
                int16x8_t vl2 = veorq_s16(vcombine_s16(vshrn_n_s32(vmulq_n_s32(vmovl_s16(vget_low_s16(vl)), e2), 16),
                                                       vshrn_n_s32(vmulq_n_s32(vmovl_s16(vget_high_s16(vl)), e2), 16)), vxor2);
                int16x8_t vr2 = veorq_s16(vcombine_s16(vshrn_n_s32(vmulq_n_s32(vmovl_s16(vget_low_s16(vr)), e2), 16),
                                                       vshrn_n_s32(vmulq_n_s32(vmovl_s16(vget_high_s16(vr)), e2), 16)), vxor3);

                vst1q_s16(dl, vqaddq_s16(vld1q_s16(dl), vl));
                vst1q_s16(dr, vqaddq_s16(vld1q_s16(dr), vr));
                vst1q_s16(wl, vqaddq_s16(vld1q_s16(wl), vl2));
                vst1q_s16(wr, vqaddq_s16(vld1q_s16(wr), vr2));

                env_values[0] += env_steps[0];
                env_values[1] += env_steps[1];
                env_values[2] += env_steps[2];

                dl += 8;
                dr += 8;
                wl += 8;
                wr += 8;
                in += 8;
                count -= 8;
            }
            return;
        }
#endif

        while (count != 0) {
            size_t i;
            for(i = 0; i < 8; ++i) {
                int16_t l  = (((int32_t)in[i^S] * (uint32_t)env_values[0]) >> 16) ^ xors[0];
                int16_t r  = (((int32_t)in[i^S] * (uint32_t)env_values[1]) >> 16) ^ xors[1];
                int16_t l2 = (((int32_t)l * (uint32_t)env_values[2]) >> 16) ^ xors[2];
                int16_t r2 = (((int32_t)r * (uint32_t)env_values[2]) >> 16) ^ xors[3];

                dl[i^S] = clamp_s16(dl[i^S] + l);
                dr[i^S] = clamp_s16(dr[i^S] + r);
                wl[i^S] = clamp_s16(wl[i^S] + l2);
                wr[i^S] = clamp_s16(wr[i^S] + r2);
            }

            env_values[0] += env_steps[0];
            env_values[1] += env_steps[1];
            env_values[2] += env_steps[2];

            dl += 8;
            dr += 8;
            wl += 8;
            wr += 8;
            in += 8;
            count -= 8;
        }
        return;
    }

    while (count != 0) {
        size_t i;
        for (i = 0; i < 8; ++i) {
            int16_t s  = *alist_s16(hle, (uint16_t)in_off);
            int16_t l  = (((int32_t)s * (uint32_t)env_values[0]) >> 16) ^ xors[0];
            int16_t r  = (((int32_t)s * (uint32_t)env_values[1]) >> 16) ^ xors[1];
            int16_t l2 = (((int32_t)l * (uint32_t)env_values[2]) >> 16) ^ xors[2];
            int16_t r2 = (((int32_t)r * (uint32_t)env_values[2]) >> 16) ^ xors[3];

            *alist_s16(hle, (uint16_t)dl_off) = clamp_s16(*alist_s16(hle, (uint16_t)dl_off) + l);
            *alist_s16(hle, (uint16_t)dr_off) = clamp_s16(*alist_s16(hle, (uint16_t)dr_off) + r);
            *alist_s16(hle, (uint16_t)wl_off) = clamp_s16(*alist_s16(hle, (uint16_t)wl_off) + l2);
            *alist_s16(hle, (uint16_t)wr_off) = clamp_s16(*alist_s16(hle, (uint16_t)wr_off) + r2);

            in_off = (in_off + 2) & 0xfff;
            dl_off = (dl_off + 2) & 0xfff;
            dr_off = (dr_off + 2) & 0xfff;
            wl_off = (wl_off + 2) & 0xfff;
            wr_off = (wr_off + 2) & 0xfff;
        }

        env_values[0] += env_steps[0];
        env_values[1] += env_steps[1];
        env_values[2] += env_steps[2];
        count -= 8;
    }
}


void alist_mix(struct hle_t* hle, uint16_t dmemo, uint16_t dmemi, uint16_t count, int16_t gain)
{
    uint32_t samples = count >> 1;
    uint32_t out_off = dmemo & 0xffe;
    uint32_t in_off  = dmemi & 0xffe;

    if (samples == 0)
        return;

    if ((out_off & 3) == 0 && (in_off & 3) == 0 &&
        out_off + samples * 2 <= 0x1000 && in_off + samples * 2 <= 0x1000) {
        int16_t       *dst = (int16_t*)(hle->alist_buffer + out_off);
        const int16_t *src = (int16_t*)(hle->alist_buffer + in_off);

#ifdef M64P_RSP_HLE_NEON
        if (gain != INT16_MIN && !(dst > src && (size_t)(dst - src) < 8)) {
            while (samples >= 8) {
                int16x8_t vsrc = vld1q_s16(src);
                int16x8_t vdst = vld1q_s16(dst);
                vst1q_s16(dst, vqaddq_s16(vdst, vqdmulhq_n_s16(vsrc, gain)));
                dst += 8;
                src += 8;
                samples -= 8;
            }
        }
#endif

        while(samples != 0) {
            sample_mix(dst, *src, gain);

            ++dst;
            ++src;
            --samples;
        }
    } else {
        while (samples != 0) {
            sample_mix(alist_s16(hle, (uint16_t)out_off), *alist_s16(hle, (uint16_t)in_off), gain);
            out_off = (out_off + 2) & 0xfff;
            in_off  = (in_off  + 2) & 0xfff;
            --samples;
        }
    }
}

void alist_multQ44(struct hle_t* hle, uint16_t dmem, uint16_t count, uint8_t gain)
{
    uint32_t samples = count >> 1;
    uint32_t off = dmem & 0xffe;

    if (samples == 0)
        return;

    if (samples > 0x800)
        samples = 0x800;

    if ((off & 3) == 0 && off + samples * 2 <= 0x1000) {
        int16_t *dst = (int16_t*)(hle->alist_buffer + off);

#ifdef M64P_RSP_HLE_NEON
        {
            int16_t g16 = (int16_t)(uint16_t)gain;
            while (samples >= 8) {
                int16x8_t v = vld1q_s16(dst);
                int32x4_t lo = vmull_n_s16(vget_low_s16(v), g16);
                int32x4_t hi = vmull_n_s16(vget_high_s16(v), g16);
                vst1q_s16(dst, vcombine_s16(vqshrn_n_s32(lo, 4), vqshrn_n_s32(hi, 4)));
                dst += 8;
                samples -= 8;
            }
        }
#endif

        while(samples != 0) {
            *dst = clamp_s16(((int32_t)(*dst) * (int32_t)gain) >> 4);

            ++dst;
            --samples;
        }
    } else {
        while (samples != 0) {
            int16_t *p = alist_s16(hle, (uint16_t)off);
            *p = clamp_s16(((int32_t)(*p) * (int32_t)gain) >> 4);
            off = (off + 2) & 0xfff;
            --samples;
        }
    }
}

void alist_unk19(struct hle_t* hle, uint16_t dmem, uint16_t gain_dmem, uint16_t count)
{
    int16_t mul[32];
    uint32_t rem;
    uint32_t off = dmem & 0xffe;
    unsigned i;

    for (i = 0; i < 32; ++i)
        mul[i] = *alist_s16(hle, (uint16_t)(gain_dmem + i * 2));

    rem = (count == 0) ? 64 : align(count, 64);
    if (rem > 0x1000)
        rem = 0x1000;

    while (rem != 0) {
        for (i = 0; i < 32; ++i) {
            int16_t *p = alist_s16(hle, (uint16_t)off);
            *p = clamp_s16((int32_t)(*p) * (int32_t)mul[i]);
            off = (off + 2) & 0xfff;
        }
        rem -= 64;
    }
}

void alist_add(struct hle_t* hle, uint16_t dmemo, uint16_t dmemi, uint16_t count)
{
    uint32_t samples = count >> 1;
    uint32_t out_off = dmemo & 0xffe;
    uint32_t in_off  = dmemi & 0xffe;

    if (samples == 0)
        return;

    if ((out_off & 3) == 0 && (in_off & 3) == 0 &&
        out_off + samples * 2 <= 0x1000 && in_off + samples * 2 <= 0x1000) {
        int16_t       *dst = (int16_t*)(hle->alist_buffer + out_off);
        const int16_t *src = (int16_t*)(hle->alist_buffer + in_off);

#ifdef M64P_RSP_HLE_NEON
        if (!(dst > src && (size_t)(dst - src) < 8)) {
            while (samples >= 8) {
                vst1q_s16(dst, vqaddq_s16(vld1q_s16(dst), vld1q_s16(src)));
                dst += 8;
                src += 8;
                samples -= 8;
            }
        }
#endif

        while(samples != 0) {
            *dst = clamp_s16(*dst + *src);

            ++dst;
            ++src;
            --samples;
        }
    } else {
        while (samples != 0) {
            int16_t *p = alist_s16(hle, (uint16_t)out_off);
            *p = clamp_s16(*p + *alist_s16(hle, (uint16_t)in_off));
            out_off = (out_off + 2) & 0xfff;
            in_off  = (in_off  + 2) & 0xfff;
            --samples;
        }
    }
}

static void alist_resample_reset(struct hle_t* hle, uint16_t pos, uint32_t* pitch_accu)
{
    unsigned k;

    for(k = 0; k < 4; ++k)
        *sample(hle, pos + k) = 0;

    *pitch_accu = 0;
}

static void alist_resample_load(struct hle_t* hle, uint32_t address, uint16_t pos, uint32_t* pitch_accu)
{
    *sample(hle, pos + 0) = *dram_u16(hle, address + 0);
    *sample(hle, pos + 1) = *dram_u16(hle, address + 2);
    *sample(hle, pos + 2) = *dram_u16(hle, address + 4);
    *sample(hle, pos + 3) = *dram_u16(hle, address + 6);

    *pitch_accu = *dram_u16(hle, address + 8);
}

static void alist_resample_save(struct hle_t* hle, uint32_t address, uint16_t pos, uint32_t pitch_accu)
{
    *dram_u16(hle, address + 0) = *sample(hle, pos + 0);
    *dram_u16(hle, address + 2) = *sample(hle, pos + 1);
    *dram_u16(hle, address + 4) = *sample(hle, pos + 2);
    *dram_u16(hle, address + 6) = *sample(hle, pos + 3);

    *dram_u16(hle, address + 8) = pitch_accu;
}

static void alist_resample_core(
        struct hle_t* hle,
        uint16_t opos,
        uint16_t ipos,
        uint16_t count,
        uint32_t pitch,     /* Q16.16 */
        uint32_t pitch_accu,
        uint32_t address)
{
#ifdef M64P_RSP_HLE_NEON
    if (count >= 4 && ipos < 0x800 && (opos & 1) == 0 &&
        (uint32_t)opos + count <= 0x800) {
        uint64_t total_adv = (uint64_t)(count - 1) * (uint64_t)pitch + (uint64_t)(pitch_accu & 0xffff);
        uint64_t max_ipos = (uint64_t)ipos + (total_adv >> 16) + 3;

        if (max_ipos < 0x800 &&
            ((uint32_t)opos + count <= (uint32_t)ipos || (uint32_t)opos > (uint32_t)max_ipos)) {
            uint32_t in_base = (uint32_t)ipos & ~1u;
            uint32_t pos = ((uint32_t)ipos << 16) | (pitch_accu & 0xffff);
            int16_t *out_dst = (int16_t*)hle->alist_buffer + opos;
#ifndef M64P_BIG_ENDIAN
            uint32_t in_end  = ((uint32_t)max_ipos + 2u) & ~1u;
            uint32_t in_len  = in_end - in_base;
            int16_t linear_in[0x800];
            const int16_t *src_s16 = (const int16_t*)hle->alist_buffer + in_base;
            uint32_t idx = 0;

            while (idx + 8 <= in_len) {
                vst1q_s16(linear_in + idx, vrev32q_s16(vld1q_s16(src_s16 + idx)));
                idx += 8;
            }
            for (; idx < in_len; ++idx)
                linear_in[idx] = src_s16[idx ^ S];
            const int16_t *in_base_ptr = linear_in;
#else
            const int16_t *in_base_ptr = (const int16_t*)hle->alist_buffer + in_base;
#endif

            while (count >= 4) {
                uint32_t p0 = pos; pos += pitch;
                uint32_t p1 = pos; pos += pitch;
                uint32_t p2 = pos; pos += pitch;
                uint32_t p3 = pos; pos += pitch;

                int32x4_t d0 = vmull_s16(vld1_s16(in_base_ptr + ((p0 >> 16) - in_base)),
                                         vld1_s16(RESAMPLE_LUT + ((p0 & 0xfc00u) >> 8)));
                int32x4_t d1 = vmull_s16(vld1_s16(in_base_ptr + ((p1 >> 16) - in_base)),
                                         vld1_s16(RESAMPLE_LUT + ((p1 & 0xfc00u) >> 8)));
                int32x4_t d2 = vmull_s16(vld1_s16(in_base_ptr + ((p2 >> 16) - in_base)),
                                         vld1_s16(RESAMPLE_LUT + ((p2 & 0xfc00u) >> 8)));
                int32x4_t d3 = vmull_s16(vld1_s16(in_base_ptr + ((p3 >> 16) - in_base)),
                                         vld1_s16(RESAMPLE_LUT + ((p3 & 0xfc00u) >> 8)));

                int32x4_t s01 = neon_vpaddq_s32(d0, d1);
                int32x4_t s23 = neon_vpaddq_s32(d2, d3);
                int32x4_t sums = neon_vpaddq_s32(s01, s23);
                int16x4_t out4 = vqshrn_n_s32(sums, 15);
#ifdef M64P_BIG_ENDIAN
                vst1_s16(out_dst, out4);
#else
                vst1_s16(out_dst, vrev32_s16(out4));
#endif
                out_dst += 4;
                opos += 4;
                count -= 4;
            }

            ipos = (uint16_t)(pos >> 16);
            pitch_accu = pos & 0xffff;
        }
    }
#endif

    while (count != 0) {
        const int16_t* lut = RESAMPLE_LUT + ((pitch_accu & 0xfc00) >> 8);

        *sample(hle, opos++) = clamp_s16( (
            (*sample(hle, ipos    ) * lut[0]) +
            (*sample(hle, ipos + 1) * lut[1]) +
            (*sample(hle, ipos + 2) * lut[2]) +
            (*sample(hle, ipos + 3) * lut[3]) ) >> 15);

        pitch_accu += pitch;
        ipos += (pitch_accu >> 16);
        pitch_accu &= 0xffff;
        --count;
    }

    alist_resample_save(hle, address, ipos, pitch_accu);
}

void alist_resample(
        struct hle_t* hle,
        bool init,
        bool flag2,
        uint16_t dmemo,
        uint16_t dmemi,
        uint16_t count,
        uint32_t pitch,     /* Q16.16 */
        uint32_t address)
{
    uint32_t pitch_accu;
    uint16_t ipos = (uint16_t)((dmemi >> 1) - 4);
    uint16_t opos = dmemo >> 1;

    if (flag2)
        HleWarnMessage(hle->user_defined, "alist_resample: flag2 is not implemented");

    if (init)
        alist_resample_reset(hle, ipos, &pitch_accu);
    else
        alist_resample_load(hle, address, ipos, &pitch_accu);

    alist_resample_core(hle, opos, ipos, count >> 1, pitch, pitch_accu, address);
}

void alist_resample_nead(
        struct hle_t* hle,
        uint8_t flags,
        uint16_t dmemo,
        uint16_t dmemi,
        uint16_t count,
        uint32_t pitch,     /* Q16.16 */
        uint32_t address)
{
    int16_t hist[4];
    uint32_t pitch_accu;
    uint16_t ipos;
    uint16_t opos = dmemo >> 1;

    if (flags & A_INIT) {
        hist[0] = hist[1] = hist[2] = hist[3] = 0;
        pitch_accu = 0;
    } else {
        hist[0] = (int16_t)*dram_u16(hle, address + 0);
        hist[1] = (int16_t)*dram_u16(hle, address + 2);
        hist[2] = (int16_t)*dram_u16(hle, address + 4);
        hist[3] = (int16_t)*dram_u16(hle, address + 6);
        pitch_accu = *dram_u16(hle, address + 8);
    }

    /* Per sf64_aspMain 0x15ac..0x1608 and oot_aspMain 0x1540..0x159c:
     * - flags & 2: 2x-decimated history [s0, s2] at dmemi - 4 (ipos - 2)
     * - flags & 4: 2x-duplicated history [s0,s0,s1,s1,s2,s2,s3,s3] at dmemi - 16 (ipos - 8)
     * - default:   4-sample history [s0, s1, s2, s3] at dmemi - 8 (ipos - 4) */
    if (flags & 0x2) {
        ipos = (uint16_t)((dmemi >> 1) - 2);
        *sample(hle, ipos + 0) = hist[0];
        *sample(hle, ipos + 1) = hist[2];
    } else if (flags & 0x4) {
        ipos = (uint16_t)((dmemi >> 1) - 8);
        *sample(hle, ipos + 0) = hist[0];
        *sample(hle, ipos + 1) = hist[0];
        *sample(hle, ipos + 2) = hist[1];
        *sample(hle, ipos + 3) = hist[1];
        *sample(hle, ipos + 4) = hist[2];
        *sample(hle, ipos + 5) = hist[2];
        *sample(hle, ipos + 6) = hist[3];
        *sample(hle, ipos + 7) = hist[3];
    } else {
        ipos = (uint16_t)((dmemi >> 1) - 4);
        *sample(hle, ipos + 0) = hist[0];
        *sample(hle, ipos + 1) = hist[1];
        *sample(hle, ipos + 2) = hist[2];
        *sample(hle, ipos + 3) = hist[3];
    }

    alist_resample_core(hle, opos, ipos, count >> 1, pitch, pitch_accu, address);
}

void alist_resample_zoh(
        struct hle_t* hle,
        uint16_t dmemo,
        uint16_t dmemi,
        uint16_t count,
        uint32_t pitch,
        uint32_t pitch_accu)
{
    uint16_t ipos = dmemi >> 1;
    uint16_t opos = dmemo >> 1;
    count >>= 1;

    while(count != 0) {

        *sample(hle, opos++) = *sample(hle, ipos);

        pitch_accu += pitch;
        ipos += (pitch_accu >> 16);
        pitch_accu &= 0xffff;
        --count;
    }
}

static unsigned int adpcm_predict_frame_4bits(struct hle_t* hle,
                                              int16_t* dst, uint16_t dmemi, unsigned char scale)
{
    unsigned int rshift = (scale < 12) ? 12 - scale : 0;

#ifdef M64P_RSP_HLE_NEON
    uint8x8_t bytes;
#ifndef M64P_BIG_ENDIAN
    if ((dmemi & 0xfff) <= 0xff0) {
        uint8_t tmp[16];
        vst1q_u8(tmp, vrev32q_u8(vld1q_u8(hle->alist_buffer + (dmemi & 0xffc))));
        bytes = vld1_u8(tmp + (dmemi & 3));
    } else
#endif
    {
        uint8_t raw[8];
        unsigned int i;
        for (i = 0; i < 8; ++i)
            raw[i] = *alist_u8(hle, (uint16_t)(dmemi + i));
        bytes = vld1_u8(raw);
    }

    {
        uint8x8_t hi_nib = vand_u8(bytes, vdup_n_u8(0xf0));
        uint8x8_t lo_nib = vshl_n_u8(bytes, 4);
        uint8x8x2_t zipped = vzip_u8(hi_nib, lo_nib);
        int16x8_t vshift = vdupq_n_s16(-(int16_t)rshift);
        int16x8_t s0 = vshlq_s16(vreinterpretq_s16_u16(vshll_n_u8(zipped.val[0], 8)), vshift);
        int16x8_t s1 = vshlq_s16(vreinterpretq_s16_u16(vshll_n_u8(zipped.val[1], 8)), vshift);
        vst1q_s16(dst, s0);
        vst1q_s16(dst + 8, s1);
    }
#else
    unsigned int i;

    for(i = 0; i < 8; ++i) {
        uint8_t byte = *alist_u8(hle, dmemi++);

        *(dst++) = adpcm_predict_sample(byte, 0xf0,  8, rshift);
        *(dst++) = adpcm_predict_sample(byte, 0x0f, 12, rshift);
    }
#endif

    return 8;
}

static unsigned int adpcm_predict_frame_2bits(struct hle_t* hle,
                                              int16_t* dst, uint16_t dmemi, unsigned char scale)
{
    unsigned int i;
    unsigned int rshift = (scale < 14) ? 14 - scale : 0;

    for(i = 0; i < 4; ++i) {
        uint8_t byte = *alist_u8(hle, dmemi++);

        *(dst++) = adpcm_predict_sample(byte, 0xc0,  8, rshift);
        *(dst++) = adpcm_predict_sample(byte, 0x30, 10, rshift);
        *(dst++) = adpcm_predict_sample(byte, 0x0c, 12, rshift);
        *(dst++) = adpcm_predict_sample(byte, 0x03, 14, rshift);
    }

    return 4;
}

static inline uint16_t adpcm_store_frame16(struct hle_t* hle, uint16_t dmemo, const int16_t* frame)
{
#if defined(M64P_RSP_HLE_NEON) && !defined(M64P_BIG_ENDIAN)
    if ((dmemo & 3) == 0 && (dmemo & 0xfff) <= 0xfe0) {
        int16_t* out = (int16_t*)(hle->alist_buffer + (dmemo & 0xfff));
        vst1q_s16(out,     vrev32q_s16(vld1q_s16(frame)));
        vst1q_s16(out + 8, vrev32q_s16(vld1q_s16(frame + 8)));
        return (uint16_t)(dmemo + 32);
    }
#endif
    {
        size_t i;
        for (i = 0; i < 16; ++i, dmemo += 2)
            *alist_s16(hle, dmemo) = frame[i];
        return dmemo;
    }
}

void alist_adpcm(
        struct hle_t* hle,
        bool init,
        bool loop,
        bool two_bit_per_sample,
        uint16_t dmemo,
        uint16_t dmemi,
        uint16_t count,
        const int16_t* codebook,
        uint32_t loop_address,
        uint32_t last_frame_address)
{
    int16_t last_frame[16];

    assert((count & 0x1f) == 0);

    if (init)
        memset(last_frame, 0, 16*sizeof(last_frame[0]));
    else
        dram_load_u16(hle, (uint16_t*)last_frame, (loop) ? loop_address : last_frame_address, 16);

    dmemo = adpcm_store_frame16(hle, dmemo, last_frame);

    if (two_bit_per_sample) {
        while (count != 0) {
            int16_t frame[16];
            uint8_t code = *alist_u8(hle, dmemi++);
            unsigned char scale = (code & 0xf0) >> 4;
            const int16_t* const cb_entry = codebook + ((code & 0x7) << 4);

            dmemi += adpcm_predict_frame_2bits(hle, frame, dmemi, scale);

            adpcm_compute_residuals(last_frame    , frame    , cb_entry, last_frame + 14, 8);
            adpcm_compute_residuals(last_frame + 8, frame + 8, cb_entry, last_frame + 6 , 8);

            dmemo = adpcm_store_frame16(hle, dmemo, last_frame);
            count -= 32;
        }
    } else {
        while (count != 0) {
            int16_t frame[16];
            uint8_t code = *alist_u8(hle, dmemi++);
            unsigned char scale = (code & 0xf0) >> 4;
            const int16_t* const cb_entry = codebook + ((code & 0x7) << 4);

            dmemi += adpcm_predict_frame_4bits(hle, frame, dmemi, scale);

            adpcm_compute_residuals(last_frame    , frame    , cb_entry, last_frame + 14, 8);
            adpcm_compute_residuals(last_frame + 8, frame + 8, cb_entry, last_frame + 6 , 8);

            dmemo = adpcm_store_frame16(hle, dmemo, last_frame);
            count -= 32;
        }
    }

    dram_store_u16(hle, (uint16_t*)last_frame, last_frame_address, 16);
}

void alist_s8dec(
        struct hle_t* hle,
        bool init,
        bool loop,
        uint16_t dmemo,
        uint16_t dmemi,
        uint16_t count,
        uint32_t loop_address,
        uint32_t last_frame_address)
{
    int16_t last_frame[16];
    uint32_t rem;

    if (init)
        memset(last_frame, 0, sizeof(last_frame));
    else
        dram_load_u16(hle, (uint16_t*)last_frame, (loop) ? loop_address : last_frame_address, 16);

    dmemo = adpcm_store_frame16(hle, dmemo, last_frame);

    if (count != 0) {
        rem = align(count, 32);
        if (rem > 0x1000)
            rem = 0x1000;

        while (rem != 0) {
            unsigned i;
            for (i = 0; i < 16; ++i) {
                uint8_t byte = *alist_u8(hle, dmemi++);
                last_frame[i] = (int16_t)((uint16_t)byte << 8);
            }
            dmemo = adpcm_store_frame16(hle, dmemo, last_frame);
            rem -= 32;
        }
    }

    dram_store_u16(hle, (uint16_t*)last_frame, last_frame_address, 16);
}


void alist_filter(
        struct hle_t* hle,
        bool init,
        uint16_t dmem,
        uint16_t count,
        uint32_t address,
        int16_t* filter_lut)
{
    int16_t prev[8];
    int16_t prev_taps[8];
    uint32_t rem;
    uint32_t off = dmem & 0xffe;
    unsigned x;

    address &= 0xffffff;
    if ((address & 1) != 0 || address > 0x800000 - 32)
        return;

    /* Per oot_aspMain 0x1cb0..0x1e28:
     * - On A_INIT (flags == 1), prev samples and prev taps are zeroed (no DRAM read).
     * - On A_CONTINUE (flags == 0), 32 bytes (prev samples + prev taps) are read from address.
     * - Blended taps use round-half-up (lut + prev_taps + 1) >> 1, updating the internal
     *   DMEM copy (filter_lut) and writing state back to address; source LUT in DRAM is NEVER modified. */
    if (init) {
        memset(prev, 0, sizeof(prev));
        memset(prev_taps, 0, sizeof(prev_taps));
    } else {
        dram_load_u16(hle, (uint16_t*)prev, address, 8);
        dram_load_u16(hle, (uint16_t*)prev_taps, address + 0x10, 8);
    }

    for (x = 0; x < 8; ++x)
        filter_lut[x] = clamp_s16(((int32_t)filter_lut[x] + (int32_t)prev_taps[x] + 1) >> 1);

    if (count == 0) {
        dram_store_u16(hle, (uint16_t*)prev, address, 8);
        dram_store_u16(hle, (uint16_t*)filter_lut, address + 0x10, 8);
        return;
    }

    rem = align(count, 16);
    if (rem > 0x1000)
        rem = 0x1000;

#ifdef M64P_RSP_HLE_NEON
    if ((off & 3) == 0 && off + rem <= 0x1000) {
        const int16_t c0 = filter_lut[7], c1 = filter_lut[6], c2 = filter_lut[5], c3 = filter_lut[4];
        const int16_t c4 = filter_lut[3], c5 = filter_lut[2], c6 = filter_lut[1], c7 = filter_lut[0];
        int16_t* in2 = (int16_t*)(hle->alist_buffer + off);
        int16x8_t vprev = vld1q_s16(prev);
        uint32_t b;

        for (b = 0; b < rem; b += 16) {
            int16x8_t raw_curr = vld1q_s16(in2);
#ifdef M64P_BIG_ENDIAN
            int16x8_t curr = raw_curr;
#else
            int16x8_t curr = vrev32q_s16(raw_curr);
#endif
            int16x8_t w0 = vextq_s16(vprev, curr, 1);
            int16x8_t w1 = vextq_s16(vprev, curr, 2);
            int16x8_t w2 = vextq_s16(vprev, curr, 3);
            int16x8_t w3 = vextq_s16(vprev, curr, 4);
            int16x8_t w4 = vextq_s16(vprev, curr, 5);
            int16x8_t w5 = vextq_s16(vprev, curr, 6);
            int16x8_t w6 = vextq_s16(vprev, curr, 7);

            int32x4_t acc_lo = vmull_n_s16(vget_low_s16(w0), c0);
            int32x4_t acc_hi = vmull_n_s16(vget_high_s16(w0), c0);
            acc_lo = vmlal_n_s16(acc_lo, vget_low_s16(w1), c1);
            acc_hi = vmlal_n_s16(acc_hi, vget_high_s16(w1), c1);
            acc_lo = vmlal_n_s16(acc_lo, vget_low_s16(w2), c2);
            acc_hi = vmlal_n_s16(acc_hi, vget_high_s16(w2), c2);
            acc_lo = vmlal_n_s16(acc_lo, vget_low_s16(w3), c3);
            acc_hi = vmlal_n_s16(acc_hi, vget_high_s16(w3), c3);
            acc_lo = vmlal_n_s16(acc_lo, vget_low_s16(w4), c4);
            acc_hi = vmlal_n_s16(acc_hi, vget_high_s16(w4), c4);
            acc_lo = vmlal_n_s16(acc_lo, vget_low_s16(w5), c5);
            acc_hi = vmlal_n_s16(acc_hi, vget_high_s16(w5), c5);
            acc_lo = vmlal_n_s16(acc_lo, vget_low_s16(w6), c6);
            acc_hi = vmlal_n_s16(acc_hi, vget_high_s16(w6), c6);
            acc_lo = vmlal_n_s16(acc_lo, vget_low_s16(curr), c7);
            acc_hi = vmlal_n_s16(acc_hi, vget_high_s16(curr), c7);

            {
                int16x8_t out = vcombine_s16(vqrshrn_n_s32(acc_lo, 15),
                                             vqrshrn_n_s32(acc_hi, 15));
#ifdef M64P_BIG_ENDIAN
                vst1q_s16(in2, out);
#else
                vst1q_s16(in2, vrev32q_s16(out));
#endif
            }

            vprev = curr;
            in2 += 8;
        }

        vst1q_s16(prev, vprev);
        dram_store_u16(hle, (uint16_t*)prev, address, 8);
        dram_store_u16(hle, (uint16_t*)filter_lut, address + 0x10, 8);
        return;
    }
#endif

    {
        uint32_t b;
        for (b = 0; b < rem; b += 16) {
            int16_t win[16];
            int16_t out[8];
            unsigned i;

            memcpy(win, prev, sizeof(prev));
            for (i = 0; i < 8; ++i)
                win[8 + i] = *alist_s16(hle, (uint16_t)((off + i * 2) & 0xfff));

            for (i = 0; i < 8; ++i) {
                int64_t sum = (int64_t)win[i + 1] * filter_lut[7]
                            + (int64_t)win[i + 2] * filter_lut[6]
                            + (int64_t)win[i + 3] * filter_lut[5]
                            + (int64_t)win[i + 4] * filter_lut[4]
                            + (int64_t)win[i + 5] * filter_lut[3]
                            + (int64_t)win[i + 6] * filter_lut[2]
                            + (int64_t)win[i + 7] * filter_lut[1]
                            + (int64_t)win[i + 8] * filter_lut[0];
                int64_t scaled = (sum + 0x4000) >> 15;
                if (scaled > 32767) scaled = 32767;
                else if (scaled < -32768) scaled = -32768;
                out[i] = (int16_t)scaled;
            }

            for (i = 0; i < 8; ++i)
                *alist_s16(hle, (uint16_t)((off + i * 2) & 0xfff)) = out[i];

            memcpy(prev, win + 8, sizeof(prev));
            off = (off + 16) & 0xfff;
        }
    }

    dram_store_u16(hle, (uint16_t*)prev, address, 8);
    dram_store_u16(hle, (uint16_t*)filter_lut, address + 0x10, 8);
}

void alist_polef(
        struct hle_t* hle,
        bool init,
        uint16_t dmemo,
        uint16_t dmemi,
        uint16_t count,
        int16_t gain,
        int16_t* table,
        uint32_t address)
{
    uint32_t out_off = dmemo & 0xffe;
    uint32_t rem;

    const int16_t* const h1 = table;
          int16_t* const h2 = table + 8;

    unsigned i;
    int16_t l1, l2;
    int16_t h2_before[8];
    int16_t last_out[4] = { 0, 0, 0, 0 };

    if (count == 0)
        return;

    rem = align(count, 16);
    if (rem > 0x1000)
        rem = 0x1000;

    if (init) {
        l1 = 0;
        l2 = 0;
    }
    else {
        l1 = *dram_u16(hle, address + 4);
        l2 = *dram_u16(hle, address + 6);
    }

    for(i = 0; i < 8; ++i) {
        h2_before[i] = h2[i];
        h2[i] = (((int32_t)h2[i] * gain) >> 14);
    }

#ifdef M64P_RSP_HLE_NEON
    if ((out_off & 3) == 0 && out_off + rem <= 0x1000) {
        int16_t *dst = (int16_t*)(hle->alist_buffer + out_off);
        const int32_t gain32 = (int32_t)gain;
        const int16x8_t vh1 = vld1q_s16(h1);
        const int16x8_t vh2_before = vld1q_s16(h2_before);
        const int16x8_t vh2 = vld1q_s16(h2);
        const int16x8_t zero = vdupq_n_s16(0);
        const int16x4_t z4 = vget_low_s16(zero);
        const int16x4_t vh2_lo = vget_low_s16(vh2);
        const int16x8_t s1 = vextq_s16(zero, vh2, 7);
        const int16x8_t s2 = vextq_s16(zero, vh2, 6);
        const int16x8_t s3 = vextq_s16(zero, vh2, 5);
        const int16x4_t s5_hi = vext_s16(z4, vh2_lo, 3);
        const int16x4_t s6_hi = vext_s16(z4, vh2_lo, 2);
        const int16x4_t s7_hi = vext_s16(z4, vh2_lo, 1);

        do {
            int16x8_t vsrc;
#ifndef M64P_BIG_ENDIAN
            if ((dmemi & 3) == 0 && (dmemi & 0xfff) <= 0xff0) {
                vsrc = vrev32q_s16(vld1q_s16((const int16_t*)(hle->alist_buffer + (dmemi & 0xfff))));
                dmemi += 16;
            } else
#endif
            {
                int16_t frame[8];
                for (i = 0; i < 8; ++i, dmemi += 2)
                    frame[i] = *alist_s16(hle, dmemi);
                vsrc = vld1q_s16(frame);
            }

            {
                int16x4_t vsrc_lo = vget_low_s16(vsrc);
                int16x4_t vsrc_hi = vget_high_s16(vsrc);
                int32x4_t accu_lo = vmulq_n_s32(vmovl_s16(vsrc_lo), gain32);
                int32x4_t accu_hi = vmulq_n_s32(vmovl_s16(vsrc_hi), gain32);
                int16x8_t res;

                accu_lo = vmlal_n_s16(accu_lo, vget_low_s16(vh1), l1);
                accu_hi = vmlal_n_s16(accu_hi, vget_high_s16(vh1), l1);

                accu_lo = vmlal_n_s16(accu_lo, vget_low_s16(vh2_before), l2);
                accu_hi = vmlal_n_s16(accu_hi, vget_high_s16(vh2_before), l2);

                accu_lo = vmlal_lane_s16(accu_lo, vget_low_s16(s1), vsrc_lo, 0);
                accu_hi = vmlal_lane_s16(accu_hi, vget_high_s16(s1), vsrc_lo, 0);

                accu_lo = vmlal_lane_s16(accu_lo, vget_low_s16(s2), vsrc_lo, 1);
                accu_hi = vmlal_lane_s16(accu_hi, vget_high_s16(s2), vsrc_lo, 1);

                accu_lo = vmlal_lane_s16(accu_lo, vget_low_s16(s3), vsrc_lo, 2);
                accu_hi = vmlal_lane_s16(accu_hi, vget_high_s16(s3), vsrc_lo, 2);

                accu_hi = vmlal_lane_s16(accu_hi, vh2_lo, vsrc_lo, 3);
                accu_hi = vmlal_lane_s16(accu_hi, s5_hi,  vsrc_hi, 0);
                accu_hi = vmlal_lane_s16(accu_hi, s6_hi,  vsrc_hi, 1);
                accu_hi = vmlal_lane_s16(accu_hi, s7_hi,  vsrc_hi, 2);

                res = vcombine_s16(vqshrn_n_s32(accu_lo, 14),
                                   vqshrn_n_s32(accu_hi, 14));
                l1 = vgetq_lane_s16(res, 6);
                l2 = vgetq_lane_s16(res, 7);
#ifdef M64P_BIG_ENDIAN
                vst1q_s16(dst, res);
#else
                vst1q_s16(dst, vrev32q_s16(res));
#endif
            }

            dst += 8;
            rem -= 16;
        } while (rem != 0);

        dram_store_u32(hle, (uint32_t*)(dst - 4), address, 2);
        return;
    }
#endif
    do
    {
        int16_t frame[8];
        int16_t out[8];

        for(i = 0; i < 8; ++i, dmemi += 2)
            frame[i] = *alist_s16(hle, dmemi);

        for(i = 0; i < 8; ++i) {
            int64_t accu = (int64_t)frame[i] * gain;
            int64_t shifted;
            accu += (int64_t)h1[i] * l1 + (int64_t)h2_before[i] * l2 + rdot(i, h2, frame);
            shifted = accu >> 14;
            if (shifted > 32767) shifted = 32767;
            else if (shifted < -32768) shifted = -32768;
            out[i] = (int16_t)shifted;
            *alist_s16(hle, (uint16_t)out_off) = out[i];
            out_off = (out_off + 2) & 0xfff;
        }

        last_out[0] = out[4];
        last_out[1] = out[5];
        last_out[2] = out[6];
        last_out[3] = out[7];
        l1 = out[6];
        l2 = out[7];

        rem -= 16;
    } while (rem != 0);

    dram_store_u16(hle, (uint16_t*)last_out, address, 4);
}

void alist_iirf(
        struct hle_t* hle,
        bool init,
        uint16_t dmemo,
        uint16_t dmemi,
        uint16_t count,
        int16_t* table,
        uint32_t address)
{
    uint32_t out_off = dmemo & 0xffe;
    uint32_t rem;
    int32_t i, prev;
    int16_t frame[8];
    int16_t ibuf[4];
    uint16_t index = 7;

    if (count == 0)
        return;

    rem = align(count, 16);
    if (rem > 0x1000)
        rem = 0x1000;

    if (init)
    {
        for (i = 0; i < 8; ++i)
            frame[i] = 0;
        ibuf[1] = 0;
        ibuf[2] = 0;
    }
    else
    {
        /* Hardware DMA is 8 bytes: x[n-2], x[n-1] at +0/+2; y[n-2], y[n-1] at +4/+6 */
        ibuf[1]  = (int16_t)*dram_u16(hle, address + 0);
        ibuf[2]  = (int16_t)*dram_u16(hle, address + 2);
        frame[6] = (int16_t)*dram_u16(hle, address + 4);
        frame[7] = (int16_t)*dram_u16(hle, address + 6);
    }

    prev = vmulf(table[9], frame[6]) * 2;
    do
    {
        for (i = 0; i < 8; ++i)
        {
            int32_t accu;
            int16_t out_s;
            ibuf[index & 3] = *alist_s16(hle, dmemi);

            accu = prev + vmulf(table[0], ibuf[index & 3])
                        + vmulf(table[1], ibuf[(index - 1) & 3])
                        + vmulf(table[0], ibuf[(index - 2) & 3]);
            accu += vmulf(table[8], frame[index]) * 2;
            prev = vmulf(table[9], frame[index]) * 2;
            out_s = clamp_s16(accu);
            frame[i] = out_s;
            *alist_s16(hle, (uint16_t)out_off) = out_s;

            index = (index + 1) & 7;
            dmemi += 2;
            out_off = (out_off + 2) & 0xfff;
        }
        rem -= 0x10;
    } while (rem != 0);

    dram_store_u16(hle, (uint16_t*)&ibuf[(index - 2) & 3], address + 0, 1);
    dram_store_u16(hle, (uint16_t*)&ibuf[(index - 1) & 3], address + 2, 1);
    dram_store_u16(hle, (uint16_t*)&frame[6],              address + 4, 2);
}

/* Perform a clamped gain, then attenuate it back by an amount */
void alist_overload(struct hle_t* hle, uint16_t dmem, uint16_t count, int16_t gain, uint16_t attenuation)
{
    uint32_t samples = count >> 1;
    uint32_t off = dmem & 0xffe;

#ifdef M64P_RSP_HLE_NEON
    if ((off & 3) == 0 && off + samples * 2 <= 0x1000) {
        int16_t *dst = (int16_t*)(hle->alist_buffer + off);
        const int32_t att32 = (int32_t)(uint32_t)attenuation;

        while (samples >= 8) {
            int16x8_t v = vld1q_s16(dst);
            int16x4_t acc_lo = vqmovn_s32(vmull_n_s16(vget_low_s16(v), gain));
            int16x4_t acc_hi = vqmovn_s32(vmull_n_s16(vget_high_s16(v), gain));
            int32x4_t res_lo = vmulq_n_s32(vmovl_s16(acc_lo), att32);
            int32x4_t res_hi = vmulq_n_s32(vmovl_s16(acc_hi), att32);
            vst1q_s16(dst, vcombine_s16(vshrn_n_s32(res_lo, 16), vshrn_n_s32(res_hi, 16)));
            dst += 8;
            off += 16;
            samples -= 8;
        }
    }
#endif

    while (samples != 0)
    {
        int16_t *p = alist_s16(hle, (uint16_t)off);
        int16_t accu = clamp_s16((int32_t)(*p) * gain);
        *p = (int16_t)(((int32_t)accu * attenuation) >> 16);
        off = (off + 2) & 0xfff;
        --samples;
    }
}
