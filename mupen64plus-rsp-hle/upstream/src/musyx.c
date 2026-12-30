/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus-rsp-hle - musyx.c                                         *
 *   Mupen64Plus homepage: https://mupen64plus.org/                        *
 *   Copyright (C) 2013 Bobby Smiles                                       *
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

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "arithmetics.h"
#include "audio.h"
#include "common.h"
#include "hle_external.h"
#include "hle_internal.h"
#include "memory.h"
#include "neon_helpers.h"

/* various constants */
enum { SUBFRAME_SIZE = 192 };
enum { MAX_VOICES = 32 };

enum { SAMPLE_BUFFER_SIZE = 0x200 };


enum {
    SFD_VOICE_COUNT     = 0x0,
    SFD_SFX_INDEX       = 0x2,
    SFD_VOICE_BITMASK   = 0x4,
    SFD_STATE_PTR       = 0x8,
    SFD_SFX_PTR         = 0xc,
    SFD_VOICES          = 0x10,

    /* v2 only */
    SFD2_10_PTR         = 0x10,
    SFD2_14_BITMASK     = 0x14,
    SFD2_15_BITMASK     = 0x15,
    SFD2_16_BITMASK     = 0x16,
    SFD2_18_PTR         = 0x18,
    SFD2_1C_PTR         = 0x1c,
    SFD2_20_PTR         = 0x20,
    SFD2_24_PTR         = 0x24,
    SFD2_VOICES         = 0x28
};

enum {
    VOICE_ENV_BEGIN         = 0x00,
    VOICE_ENV_STEP          = 0x10,
    VOICE_PITCH_Q16         = 0x20,
    VOICE_PITCH_SHIFT       = 0x22,
    VOICE_CATSRC_0          = 0x24,
    VOICE_CATSRC_1          = 0x30,
    VOICE_ADPCM_FRAMES      = 0x3c,
    VOICE_SKIP_SAMPLES      = 0x3e,

    /* for PCM16 */
    VOICE_U16_40            = 0x40,
    VOICE_U16_42            = 0x42,

    /* for ADPCM */
    VOICE_ADPCM_TABLE_PTR   = 0x40,

    VOICE_INTERLEAVED_PTR   = 0x44,
    VOICE_END_POINT         = 0x48,
    VOICE_RESTART_POINT     = 0x4a,
    VOICE_U16_4C            = 0x4c,
    VOICE_U16_4E            = 0x4e,

    VOICE_SIZE              = 0x50
};

enum {
    CATSRC_PTR1     = 0x00,
    CATSRC_PTR2     = 0x04,
    CATSRC_SIZE1    = 0x08,
    CATSRC_SIZE2    = 0x0a
};

enum {
    STATE_LAST_SAMPLE   = 0x0,
    STATE_BASE_VOL      = 0x100,
    STATE_CC0           = 0x110,
    STATE_740_LAST4_V1  = 0x290,

    STATE_740_LAST4_V2  = 0x110
};

enum {
    SFX_CBUFFER_PTR     = 0x00,
    SFX_CBUFFER_LENGTH  = 0x04,
    SFX_TAP_COUNT       = 0x08,
    SFX_FIR4_HGAIN      = 0x0a,
    SFX_TAP_DELAYS      = 0x0c,
    SFX_TAP_GAINS       = 0x2c,
    SFX_U16_3C          = 0x3c,
    SFX_U16_3E          = 0x3e,
    SFX_FIR4_HCOEFFS    = 0x40
};

enum {
    MIXCMD_GAINS        = 0x00,
    MIXCMD_COEFFS       = 0x08,
    MIXCMD_BUF          = 0x10,
    MIXCMD_SIZE         = 0x18
};


/* struct definition */
typedef struct {
    /* internal subframes */
    int16_t left[SUBFRAME_SIZE];
    int16_t right[SUBFRAME_SIZE];
    int16_t cc0[SUBFRAME_SIZE];
    int16_t e50[SUBFRAME_SIZE];

    /* internal subframes base volumes */
    int32_t base_vol[4];

    /* */
    int16_t subframe_740_last4[4];
} musyx_t;

typedef void (*mix_sfx_with_main_subframes_t)(musyx_t *musyx, const int16_t *subframe,
                                              const uint16_t* gains);

/* helper functions prototypes */
static void load_base_vol(struct hle_t* hle, int32_t *base_vol, uint32_t address);
static void save_base_vol(struct hle_t* hle, const int32_t *base_vol, uint32_t address);
static void update_base_vol(struct hle_t* hle, int32_t *base_vol,
                            uint32_t voice_mask, uint32_t last_sample_ptr,
                            uint8_t mask_15, uint32_t ptr_24);

static void init_subframes_v1(musyx_t *musyx);
static void init_subframes_v2(musyx_t *musyx);
static void mix_substudios_v2(struct hle_t* hle, musyx_t *musyx,
                              uint32_t ptr_10, uint8_t mask_14, uint32_t ptr_24);

static uint32_t voice_stage(struct hle_t* hle, musyx_t *musyx,
                            uint32_t voice_ptr, uint32_t last_sample_ptr);

static void dma_cat8(struct hle_t* hle, uint8_t *dst, size_t dst_cap, uint32_t catsrc_ptr);
static void dma_cat16(struct hle_t* hle, uint16_t *dst, size_t dst_cap, uint32_t catsrc_ptr);

static void load_samples_PCM16(struct hle_t* hle, uint32_t voice_ptr, int16_t *samples,
                               unsigned *segbase, unsigned *offset);
static void load_samples_ADPCM(struct hle_t* hle, uint32_t voice_ptr, int16_t *samples,
                               unsigned *segbase, unsigned *offset);

static void adpcm_decode_frames(struct hle_t* hle,
                                int16_t *dst, const uint8_t *src, size_t src_cap,
                                const int16_t *table, uint8_t count,
                                uint8_t skip_samples);

static void adpcm_predict_frame(int16_t *dst, const uint8_t *src,
                                const uint8_t *nibbles,
                                unsigned int rshift);

static void mix_voice_samples(struct hle_t* hle, musyx_t *musyx,
                              uint32_t voice_ptr, const int16_t *samples,
                              unsigned segbase, unsigned offset, uint32_t last_sample_ptr);

static void sfx_stage(struct hle_t* hle,
                      mix_sfx_with_main_subframes_t mix_sfx_with_main_subframes,
                      musyx_t *musyx, uint32_t sfx_ptr, uint16_t idx);

static void mix_sfx_with_main_subframes_v1(musyx_t *musyx, const int16_t *subframe,
                                           const uint16_t* gains);
static void mix_sfx_with_main_subframes_v2(musyx_t *musyx, const int16_t *subframe,
                                           const uint16_t* gains);

static void mix_samples(int16_t *y, int16_t x, int16_t hgain);
static void mix_subframes(int16_t *y, const int16_t *x, int16_t hgain);
static void mix_fir4(int16_t *y, const int16_t *x, int16_t hgain, const int16_t *hcoeffs);


static void interleave_stage_v1(struct hle_t* hle, musyx_t *musyx,
                                uint32_t output_ptr);

static void interleave_stage_v2(struct hle_t* hle, musyx_t *musyx,
                                uint16_t mask_16, uint32_t ptr_18,
                                uint32_t ptr_1c, uint32_t output_ptr);

static int32_t dot4(const int16_t *x, const int16_t *y)
{
    int16_t p0 = clamp_s16(vmulf(x[0], y[0]));
    int16_t p1 = clamp_s16(vmulf(x[1], y[1]));
    int16_t p2 = clamp_s16(vmulf(x[2], y[2]));
    int16_t p3 = clamp_s16(vmulf(x[3], y[3]));

    return clamp_s16(clamp_s16(p0 + p1) + clamp_s16(p2 + p3));
}

/**************************************************************************
 * MusyX v1 audio ucode
 **************************************************************************/
void musyx_v1_task(struct hle_t* hle)
{
    uint32_t sfd_ptr   = *dmem_u32(hle, TASK_DATA_PTR);
    uint32_t sfd_count = *dmem_u32(hle, TASK_DATA_SIZE);
    uint32_t state_ptr;
    musyx_t musyx;

    HleVerboseMessage(hle->user_defined,
                      "musyx_v1_task: *data=%x, #SF=%d",
                      sfd_ptr,
                      sfd_count);

    if (sfd_count == 0) {
        rsp_break(hle, SP_STATUS_TASKDONE);
        return;
    }

    state_ptr = *dram_u32(hle, sfd_ptr + SFD_STATE_PTR);

    /* load initial state */
    load_base_vol(hle, musyx.base_vol, state_ptr + STATE_BASE_VOL);
    dram_load_u16(hle, (uint16_t *)musyx.cc0, state_ptr + STATE_CC0, SUBFRAME_SIZE);
    dram_load_u16(hle, (uint16_t *)musyx.subframe_740_last4, state_ptr + STATE_740_LAST4_V1,
             4);

    for (;;) {
        /* parse SFD structure */
        uint16_t sfx_index   = *dram_u16(hle, sfd_ptr + SFD_SFX_INDEX);
        uint32_t voice_mask  = *dram_u32(hle, sfd_ptr + SFD_VOICE_BITMASK);
        uint32_t sfx_ptr     = *dram_u32(hle, sfd_ptr + SFD_SFX_PTR);
        uint32_t voice_ptr       = sfd_ptr + SFD_VOICES;
        uint32_t last_sample_ptr = state_ptr + STATE_LAST_SAMPLE;
        uint32_t output_ptr;

        /* initialize internal subframes using updated base volumes */
        update_base_vol(hle, musyx.base_vol, voice_mask, last_sample_ptr, 0, 0);
        init_subframes_v1(&musyx);

        /* active voices get mixed into L,R,cc0,e50 subframes (optional) */
        output_ptr = voice_stage(hle, &musyx, voice_ptr, last_sample_ptr);

        /* apply delay-based effects (optional) */
        sfx_stage(hle, mix_sfx_with_main_subframes_v1,
                  &musyx, sfx_ptr, sfx_index);

        /* emit interleaved L,R subframes */
        interleave_stage_v1(hle, &musyx, output_ptr);

        --sfd_count;
        if (sfd_count == 0)
            break;

        sfd_ptr += SFD_VOICES + MAX_VOICES * VOICE_SIZE;
        state_ptr = *dram_u32(hle, sfd_ptr + SFD_STATE_PTR);
    }

    /* writeback updated state */
    save_base_vol(hle, musyx.base_vol, state_ptr + STATE_BASE_VOL);
    dram_store_u16(hle, (uint16_t *)musyx.cc0, state_ptr + STATE_CC0, SUBFRAME_SIZE);
    dram_store_u16(hle, (uint16_t *)musyx.subframe_740_last4, state_ptr + STATE_740_LAST4_V1,
              4);

    rsp_break(hle, SP_STATUS_TASKDONE);
}

/**************************************************************************
 * MusyX v2 audio ucode
 **************************************************************************/
void musyx_v2_task(struct hle_t* hle)
{
    uint32_t sfd_ptr   = *dmem_u32(hle, TASK_DATA_PTR);
    uint32_t sfd_count = *dmem_u32(hle, TASK_DATA_SIZE);
    musyx_t musyx;

    HleVerboseMessage(hle->user_defined,
                      "musyx_v2_task: *data=%x, #SF=%d",
                      sfd_ptr,
                      sfd_count);

    if (sfd_count == 0) {
        rsp_break(hle, SP_STATUS_TASKDONE);
        return;
    }

    for (;;) {
        /* parse SFD structure */
        uint16_t sfx_index       = *dram_u16(hle, sfd_ptr + SFD_SFX_INDEX);
        uint32_t voice_mask      = *dram_u32(hle, sfd_ptr + SFD_VOICE_BITMASK);
        uint32_t state_ptr       = *dram_u32(hle, sfd_ptr + SFD_STATE_PTR);
        uint32_t sfx_ptr         = *dram_u32(hle, sfd_ptr + SFD_SFX_PTR);
        uint32_t voice_ptr       = sfd_ptr + SFD2_VOICES;

        uint32_t ptr_10          = *dram_u32(hle, sfd_ptr + SFD2_10_PTR);
        uint8_t  mask_14         = *dram_u8 (hle, sfd_ptr + SFD2_14_BITMASK);
        uint8_t  mask_15         = *dram_u8 (hle, sfd_ptr + SFD2_15_BITMASK);
        uint16_t mask_16         = *dram_u16(hle, sfd_ptr + SFD2_16_BITMASK);
        uint32_t ptr_18          = *dram_u32(hle, sfd_ptr + SFD2_18_PTR);
        uint32_t ptr_1c          = *dram_u32(hle, sfd_ptr + SFD2_1C_PTR);
        uint32_t ptr_20          = *dram_u32(hle, sfd_ptr + SFD2_20_PTR);
        uint32_t ptr_24          = *dram_u32(hle, sfd_ptr + SFD2_24_PTR);

        uint32_t last_sample_ptr = state_ptr + STATE_LAST_SAMPLE;
        uint32_t output_ptr;

        /* load state */
        load_base_vol(hle, musyx.base_vol, state_ptr + STATE_BASE_VOL);
        dram_load_u16(hle, (uint16_t *)musyx.subframe_740_last4,
                state_ptr + STATE_740_LAST4_V2, 4);

        /* initialize internal subframes using updated base volumes */
        update_base_vol(hle, musyx.base_vol, voice_mask, last_sample_ptr, mask_15, ptr_24);
        init_subframes_v2(&musyx);

        if (ptr_10 != 0 && mask_14 != 0)
            mix_substudios_v2(hle, &musyx, ptr_10, mask_14, ptr_24);

        /* active voices get mixed into L,R,cc0,e50 subframes (optional) */
        output_ptr = voice_stage(hle, &musyx, voice_ptr, last_sample_ptr);

        /* apply delay-based effects (optional) */
        sfx_stage(hle, mix_sfx_with_main_subframes_v2,
                  &musyx, sfx_ptr, sfx_index);

        dram_store_u16(hle, (uint16_t*)musyx.left,  output_ptr                  , SUBFRAME_SIZE);
        dram_store_u16(hle, (uint16_t*)musyx.right, output_ptr + 2*SUBFRAME_SIZE, SUBFRAME_SIZE);
        dram_store_u16(hle, (uint16_t*)musyx.cc0,   output_ptr + 4*SUBFRAME_SIZE, SUBFRAME_SIZE);

        /* store state */
        save_base_vol(hle, musyx.base_vol, state_ptr + STATE_BASE_VOL);
        dram_store_u16(hle, (uint16_t*)musyx.subframe_740_last4,
                state_ptr + STATE_740_LAST4_V2, 4);

        if (mask_16)
            interleave_stage_v2(hle, &musyx, mask_16, ptr_18, ptr_1c, ptr_20);

        --sfd_count;
        if (sfd_count == 0)
            break;

        sfd_ptr += SFD2_VOICES + MAX_VOICES * VOICE_SIZE;
    }

    rsp_break(hle, SP_STATUS_TASKDONE);
}





static void load_base_vol(struct hle_t* hle, int32_t *base_vol, uint32_t address)
{
    base_vol[0] = ((uint32_t)(*dram_u16(hle, address))     << 16) | (*dram_u16(hle, address +  8));
    base_vol[1] = ((uint32_t)(*dram_u16(hle, address + 2)) << 16) | (*dram_u16(hle, address + 10));
    base_vol[2] = ((uint32_t)(*dram_u16(hle, address + 4)) << 16) | (*dram_u16(hle, address + 12));
    base_vol[3] = ((uint32_t)(*dram_u16(hle, address + 6)) << 16) | (*dram_u16(hle, address + 14));
}

static void save_base_vol(struct hle_t* hle, const int32_t *base_vol, uint32_t address)
{
    unsigned k;

    for (k = 0; k < 4; ++k) {
        *dram_u16(hle, address) = (uint16_t)(base_vol[k] >> 16);
        address += 2;
    }

    for (k = 0; k < 4; ++k) {
        *dram_u16(hle, address) = (uint16_t)(base_vol[k]);
        address += 2;
    }
}

static void update_base_vol(struct hle_t* hle, int32_t *base_vol,
                            uint32_t voice_mask, uint32_t last_sample_ptr,
                            uint8_t mask_15, uint32_t ptr_24)
{
    unsigned i, k;
    uint32_t mask;

    HleVerboseMessage(hle->user_defined, "base_vol voice_mask = %08x", voice_mask);
    HleVerboseMessage(hle->user_defined,
                      "BEFORE: base_vol = %08x %08x %08x %08x",
                      base_vol[0], base_vol[1], base_vol[2], base_vol[3]);

    /* optim: skip voices contributions entirely if voice_mask is empty */
    if (voice_mask != 0) {
        for (i = 0, mask = 1; i < MAX_VOICES;
             ++i, mask <<= 1, last_sample_ptr += 8) {
            if ((voice_mask & mask) == 0)
                continue;

            for (k = 0; k < 4; ++k)
                base_vol[k] += (int16_t)*dram_u16(hle, last_sample_ptr + k * 2);
        }
    }

    /* optim: skip contributions entirely if mask_15 is empty */
    if (mask_15 != 0) {
        for(i = 0, mask = 1; i < 4;
                ++i, mask <<= 1, ptr_24 += 8) {
            if ((mask_15 & mask) == 0)
                continue;

            for(k = 0; k < 4; ++k)
                base_vol[k] += (int16_t)*dram_u16(hle, ptr_24 + k * 2);
        }
    }

    /* apply 3% decay (64-bit product matches RSP vmudl+vmadm precision) */
    for (k = 0; k < 4; ++k)
        base_vol[k] = (int32_t)(((int64_t)base_vol[k] * 0x0000f850LL) >> 16);

    HleVerboseMessage(hle->user_defined,
                      "AFTER: base_vol = %08x %08x %08x %08x",
                      base_vol[0], base_vol[1], base_vol[2], base_vol[3]);
}




static void init_subframes_v1(musyx_t *musyx)
{
    unsigned i;

    int16_t base_cc0 = clamp_s16(musyx->base_vol[2]);
    int16_t base_e50 = clamp_s16(musyx->base_vol[3]);

    int16_t *left  = musyx->left;
    int16_t *right = musyx->right;
    int16_t *cc0   = musyx->cc0;
    int16_t *e50   = musyx->e50;

#ifdef M64P_RSP_HLE_NEON
    {
        const int16x4_t vbase_cc0_4 = vdup_n_s16(base_cc0);
        const int16x8_t vbase_e50 = vdupq_n_s16(base_e50);
        const int16x8_t vzero = vdupq_n_s16(0);

        for (i = 0; i < SUBFRAME_SIZE; i += 8) {
            int16x8_t vcc0 = vld1q_s16(cc0 + i);
            int32x4_t sum_lo = vaddl_s16(vget_low_s16(vcc0), vbase_cc0_4);
            int32x4_t sum_hi = vaddl_s16(vget_high_s16(vcc0), vbase_cc0_4);

            vst1q_s16(e50 + i, vbase_e50);
            vst1q_s16(left + i, vcombine_s16(vqmovn_s32(sum_lo), vqmovn_s32(sum_hi)));
            vst1q_s16(right + i, vcombine_s16(vqmovn_s32(vnegq_s32(sum_lo)),
                                              vqmovn_s32(vnegq_s32(sum_hi))));
            vst1q_s16(cc0 + i, vzero);
        }
    }
#else
    for (i = 0; i < SUBFRAME_SIZE; ++i) {
        *(e50++)    = base_e50;
        *(left++)   = clamp_s16(*cc0 + base_cc0);
        *(right++)  = clamp_s16(-*cc0 - base_cc0);
        *(cc0++)    = 0;
    }
#endif
}

static void init_subframes_v2(musyx_t *musyx)
{
    unsigned i, k;
    int16_t values[4];

    for (k = 0; k < 4; ++k)
        values[k] = clamp_s16(musyx->base_vol[k]);

#ifdef M64P_RSP_HLE_NEON
    {
        const int16x8_t v0 = vdupq_n_s16(values[0]);
        const int16x8_t v1 = vdupq_n_s16(values[1]);
        const int16x8_t v2 = vdupq_n_s16(values[2]);
        const int16x8_t v3 = vdupq_n_s16(values[3]);

        for (i = 0; i < SUBFRAME_SIZE; i += 8) {
            vst1q_s16(musyx->left  + i, v0);
            vst1q_s16(musyx->right + i, v1);
            vst1q_s16(musyx->cc0   + i, v2);
            vst1q_s16(musyx->e50   + i, v3);
        }
    }
#else
    {
        int16_t* subframes[4];
        subframes[0] = musyx->left;
        subframes[1] = musyx->right;
        subframes[2] = musyx->cc0;
        subframes[3] = musyx->e50;

        for (i = 0; i < SUBFRAME_SIZE; ++i) {
            for (k = 0; k < 4; ++k)
                *(subframes[k]++) = values[k];
        }
    }
#endif
}

/* MusyX v2 sub-studio send mixer (IMEM overlay 6: ptr_10 / mask_14 / ptr_24) */
static void mix_substudios_v2(struct hle_t* hle, musyx_t *musyx,
                              uint32_t ptr_10, uint8_t mask_14, uint32_t ptr_24)
{
    unsigned ci, ch, i;

    for (ci = 0; ci < 4; ++ci) {
        uint32_t cmd_ptr;
        uint16_t gains[4];
        int16_t coeffs[4];
        uint32_t sbuf_ptr;
        int16_t buf[3][SUBFRAME_SIZE + 4];
        int16_t filtered[3][SUBFRAME_SIZE];
        const int16_t *ch_in[3];
        int16_t last[4] = { 0, 0, 0, 0 };
        bool use_fir;

        if ((mask_14 & (1u << ci)) == 0)
            continue;

        cmd_ptr = ptr_10 + ci * MIXCMD_SIZE;
        dram_load_u16(hle, gains, cmd_ptr + MIXCMD_GAINS, 4);
        dram_load_u16(hle, (uint16_t*)coeffs, cmd_ptr + MIXCMD_COEFFS, 4);
        sbuf_ptr = *dram_u32(hle, cmd_ptr + MIXCMD_BUF);

        for (ch = 0; ch < 3; ++ch) {
            if (ptr_24 != 0)
                dram_load_u16(hle, (uint16_t*)buf[ch],
                              ptr_24 + 0x20 + ci * 0x18 + ch * 8, 4);
            else
                memset(buf[ch], 0, 4 * sizeof(int16_t));

            dram_load_u16(hle, (uint16_t*)(buf[ch] + 4),
                          sbuf_ptr + ch * (2 * SUBFRAME_SIZE), SUBFRAME_SIZE);
        }

        use_fir = (coeffs[0] | coeffs[1] | coeffs[2] | coeffs[3]) != 0;
        if (use_fir) {
#ifdef M64P_RSP_HLE_NEON
            if (coeffs[0] != INT16_MIN && coeffs[1] != INT16_MIN &&
                coeffs[2] != INT16_MIN && coeffs[3] != INT16_MIN) {
                for (ch = 0; ch < 3; ++ch) {
                    for (i = 0; i < SUBFRAME_SIZE; i += 8) {
                        int16x8_t p0 = vqrdmulhq_n_s16(vld1q_s16(&buf[ch][i + 1]), coeffs[0]);
                        int16x8_t p1 = vqrdmulhq_n_s16(vld1q_s16(&buf[ch][i + 2]), coeffs[1]);
                        int16x8_t p2 = vqrdmulhq_n_s16(vld1q_s16(&buf[ch][i + 3]), coeffs[2]);
                        int16x8_t p3 = vqrdmulhq_n_s16(vld1q_s16(&buf[ch][i + 4]), coeffs[3]);
                        int32x4_t s_lo = vaddq_s32(vaddl_s16(vget_low_s16(p0), vget_low_s16(p1)),
                                                   vaddl_s16(vget_low_s16(p2), vget_low_s16(p3)));
                        int32x4_t s_hi = vaddq_s32(vaddl_s16(vget_high_s16(p0), vget_high_s16(p1)),
                                                   vaddl_s16(vget_high_s16(p2), vget_high_s16(p3)));
                        vst1q_s16(&filtered[ch][i],
                                  vcombine_s16(vqmovn_s32(s_lo), vqmovn_s32(s_hi)));
                    }
                    ch_in[ch] = filtered[ch];
                }
            } else
#endif
            for (ch = 0; ch < 3; ++ch) {
                for (i = 0; i < SUBFRAME_SIZE; ++i) {
                    int32_t p0 = vmulf(buf[ch][i + 1], coeffs[0]);
                    int32_t p1 = vmulf(buf[ch][i + 2], coeffs[1]);
                    int32_t p2 = vmulf(buf[ch][i + 3], coeffs[2]);
                    int32_t p3 = vmulf(buf[ch][i + 4], coeffs[3]);
                    filtered[ch][i] = clamp_s16(p0 + p1 + p2 + p3);
                }
                ch_in[ch] = filtered[ch];
            }
        } else {
            for (ch = 0; ch < 3; ++ch)
                ch_in[ch] = buf[ch] + 4;
        }

#ifdef M64P_RSP_HLE_NEON
        {
            const int32_t g0 = (int32_t)gains[0];
            const int32_t g1 = (int32_t)gains[1];
            const int32_t g2 = (int32_t)gains[2];
            const int32x2_t vg3 = vdup_n_s32((int32_t)gains[3]);
            int16x8_t vl = vdupq_n_s16(0);
            int16x8_t vr = vdupq_n_s16(0);
            int16x8_t vc = vdupq_n_s16(0);
            int16x8_t ve = vdupq_n_s16(0);

            for (i = 0; i < SUBFRAME_SIZE; i += 8) {
                int16x8_t sl = vld1q_s16(ch_in[0] + i);
                int16x8_t sr = vld1q_s16(ch_in[1] + i);
                int16x8_t sc = vld1q_s16(ch_in[2] + i);

                int32x4_t sl_lo = vmovl_s16(vget_low_s16(sl));
                int32x4_t sl_hi = vmovl_s16(vget_high_s16(sl));
                int32x4_t sr_lo = vmovl_s16(vget_low_s16(sr));
                int32x4_t sr_hi = vmovl_s16(vget_high_s16(sr));
                int32x4_t sc_lo = vmovl_s16(vget_low_s16(sc));
                int32x4_t sc_hi = vmovl_s16(vget_high_s16(sc));

                int32x4_t sum_lo = vaddq_s32(vaddq_s32(sl_lo, sr_lo), sc_lo);
                int32x4_t sum_hi = vaddq_s32(vaddq_s32(sl_hi, sr_hi), sc_hi);

                int32x4_t e32_lo = vcombine_s32(
                    vshrn_n_s64(vmull_s32(vget_low_s32(sum_lo),  vg3), 16),
                    vshrn_n_s64(vmull_s32(vget_high_s32(sum_lo), vg3), 16));
                int32x4_t e32_hi = vcombine_s32(
                    vshrn_n_s64(vmull_s32(vget_low_s32(sum_hi),  vg3), 16),
                    vshrn_n_s64(vmull_s32(vget_high_s32(sum_hi), vg3), 16));

                vl = vcombine_s16(vshrn_n_s32(vmulq_n_s32(sl_lo, g0), 16),
                                  vshrn_n_s32(vmulq_n_s32(sl_hi, g0), 16));
                vr = vcombine_s16(vshrn_n_s32(vmulq_n_s32(sr_lo, g1), 16),
                                  vshrn_n_s32(vmulq_n_s32(sr_hi, g1), 16));
                vc = vcombine_s16(vshrn_n_s32(vmulq_n_s32(sc_lo, g2), 16),
                                  vshrn_n_s32(vmulq_n_s32(sc_hi, g2), 16));
                ve = vcombine_s16(vqmovn_s32(e32_lo), vqmovn_s32(e32_hi));

                vst1q_s16(musyx->left  + i, vqaddq_s16(vld1q_s16(musyx->left  + i), vl));
                vst1q_s16(musyx->right + i, vqaddq_s16(vld1q_s16(musyx->right + i), vr));
                vst1q_s16(musyx->cc0   + i, vqaddq_s16(vld1q_s16(musyx->cc0   + i), vc));
                vst1q_s16(musyx->e50   + i, vqaddq_s16(vld1q_s16(musyx->e50   + i), ve));
            }

            last[0] = vgetq_lane_s16(vl, 7);
            last[1] = vgetq_lane_s16(vr, 7);
            last[2] = vgetq_lane_s16(vc, 7);
            last[3] = vgetq_lane_s16(ve, 7);
        }
#else
        for (i = 0; i < SUBFRAME_SIZE; ++i) {
            int16_t sl = ch_in[0][i];
            int16_t sr = ch_in[1][i];
            int16_t sc = ch_in[2][i];

            int64_t acc_e50 = (int64_t)sl * gains[3]
                            + (int64_t)sr * gains[3]
                            + (int64_t)sc * gains[3];

            int16_t vl = clamp_s16((int32_t)(((int64_t)sl * gains[0]) >> 16));
            int16_t vr = clamp_s16((int32_t)(((int64_t)sr * gains[1]) >> 16));
            int16_t vc = clamp_s16((int32_t)(((int64_t)sc * gains[2]) >> 16));
            int16_t ve = clamp_s16((int32_t)(acc_e50 >> 16));

            musyx->left[i]  = clamp_s16(musyx->left[i]  + vl);
            musyx->right[i] = clamp_s16(musyx->right[i] + vr);
            musyx->cc0[i]   = clamp_s16(musyx->cc0[i]   + vc);
            musyx->e50[i]   = clamp_s16(musyx->e50[i]   + ve);

            last[0] = vl;
            last[1] = vr;
            last[2] = vc;
            last[3] = ve;
        }
#endif

        if (ptr_24 != 0) {
            dram_store_u16(hle, (uint16_t*)last, ptr_24 + ci * 8, 4);
            for (ch = 0; ch < 3; ++ch)
                dram_store_u16(hle, (uint16_t*)(buf[ch] + SUBFRAME_SIZE),
                               ptr_24 + 0x20 + ci * 0x18 + ch * 8, 4);
        }
    }
}

/* Process voices, and returns interleaved subframe destination address */
static uint32_t voice_stage(struct hle_t* hle, musyx_t *musyx,
                            uint32_t voice_ptr, uint32_t last_sample_ptr)
{
    uint32_t output_ptr;
    int i = 0;

    /* voice stage can be skipped if first voice has no samples */
    if (*dram_u16(hle, voice_ptr + VOICE_CATSRC_0 + CATSRC_SIZE1) == 0) {
        HleVerboseMessage(hle->user_defined, "Skipping Voice stage");
        output_ptr = *dram_u32(hle, voice_ptr + VOICE_INTERLEAVED_PTR);
    } else {
        /* otherwise process voices until a non null output_ptr is encountered */
        for (i = 0; i < MAX_VOICES; ++i) {
            /* load voice samples (PCM16 or ADPCM) */
            int16_t samples[SAMPLE_BUFFER_SIZE];
            unsigned segbase;
            unsigned offset;

            memset(samples, 0, sizeof(samples));
            HleVerboseMessage(hle->user_defined, "Processing Voice #%d", i);

            if (*dram_u8(hle, voice_ptr + VOICE_ADPCM_FRAMES) == 0)
                load_samples_PCM16(hle, voice_ptr, samples, &segbase, &offset);
            else
                load_samples_ADPCM(hle, voice_ptr, samples, &segbase, &offset);

            /* mix them with each internal subframes */
            mix_voice_samples(hle, musyx, voice_ptr, samples, segbase, offset,
                              last_sample_ptr + i * 8);

            /* check break condition */
            output_ptr = *dram_u32(hle, voice_ptr + VOICE_INTERLEAVED_PTR);
            if (output_ptr != 0)
                break;

            /* next voice */
            voice_ptr += VOICE_SIZE;
        }
    }

    return output_ptr;
}

static void dma_cat8(struct hle_t* hle, uint8_t *dst, size_t dst_cap, uint32_t catsrc_ptr)
{
    uint32_t ptr1  = *dram_u32(hle, catsrc_ptr + CATSRC_PTR1);
    uint32_t ptr2  = *dram_u32(hle, catsrc_ptr + CATSRC_PTR2);
    uint16_t size1 = *dram_u16(hle, catsrc_ptr + CATSRC_SIZE1);
    uint16_t size2 = *dram_u16(hle, catsrc_ptr + CATSRC_SIZE2);

    size_t count1 = size1;
    size_t count2 = size2;

    if (count1 > dst_cap)
        count1 = dst_cap;

    HleVerboseMessage(hle->user_defined,
                      "dma_cat: %08x %08x %04x %04x",
                      ptr1,
                      ptr2,
                      size1,
                      size2);

    dram_load_u8(hle, dst, ptr1, count1);

    if (size2 == 0 || count1 >= dst_cap)
        return;

    if (count2 > dst_cap - count1)
        count2 = dst_cap - count1;

    dram_load_u8(hle, dst + count1, ptr2, count2);
}

static void dma_cat16(struct hle_t* hle, uint16_t *dst, size_t dst_cap, uint32_t catsrc_ptr)
{
    uint32_t ptr1  = *dram_u32(hle, catsrc_ptr + CATSRC_PTR1);
    uint32_t ptr2  = *dram_u32(hle, catsrc_ptr + CATSRC_PTR2);
    uint16_t size1 = *dram_u16(hle, catsrc_ptr + CATSRC_SIZE1);
    uint16_t size2 = *dram_u16(hle, catsrc_ptr + CATSRC_SIZE2);

    size_t count1 = size1 >> 1;
    size_t count2 = size2 >> 1;

    if (count1 > dst_cap)
        count1 = dst_cap;

    HleVerboseMessage(hle->user_defined,
                      "dma_cat: %08x %08x %04x %04x",
                      ptr1,
                      ptr2,
                      size1,
                      size2);

    dram_load_u16(hle, dst, ptr1, count1);

    if (size2 == 0 || count1 >= dst_cap)
        return;

    if (count2 > dst_cap - count1)
        count2 = dst_cap - count1;

    dram_load_u16(hle, dst + count1, ptr2, count2);
}

static void load_samples_PCM16(struct hle_t* hle, uint32_t voice_ptr, int16_t *samples,
                               unsigned *segbase, unsigned *offset)
{

    uint8_t  u8_3e  = *dram_u8(hle, voice_ptr + VOICE_SKIP_SAMPLES);
    uint16_t u16_40 = *dram_u16(hle, voice_ptr + VOICE_U16_40);
    uint16_t u16_42 = *dram_u16(hle, voice_ptr + VOICE_U16_42);

    unsigned count = align(u16_40 + u8_3e, 4);
    if (count > SAMPLE_BUFFER_SIZE)
        count = SAMPLE_BUFFER_SIZE;

    HleVerboseMessage(hle->user_defined, "Format: PCM16");

    *segbase = SAMPLE_BUFFER_SIZE - count;
    *offset  = u8_3e;

    dma_cat16(hle, (uint16_t *)samples + *segbase, count, voice_ptr + VOICE_CATSRC_0);

    if (u16_42 != 0 && *segbase > 0)
        dma_cat16(hle, (uint16_t *)samples, *segbase, voice_ptr + VOICE_CATSRC_1);
}

static void load_samples_ADPCM(struct hle_t* hle, uint32_t voice_ptr, int16_t *samples,
                               unsigned *segbase, unsigned *offset)
{
    /* Up to 16 frames starting on an odd frame spans 9 x 40-byte pairs (360 bytes);
     * size buffer to 512 bytes for safe headroom. */
    uint8_t buffer[512];
    int16_t adpcm_table[128];

    uint8_t u8_3c = *dram_u8(hle, voice_ptr + VOICE_ADPCM_FRAMES    );
    uint8_t u8_3d = *dram_u8(hle, voice_ptr + VOICE_ADPCM_FRAMES + 1);
    uint8_t u8_3e = *dram_u8(hle, voice_ptr + VOICE_SKIP_SAMPLES    );
    uint8_t u8_3f = *dram_u8(hle, voice_ptr + VOICE_SKIP_SAMPLES + 1);
    uint32_t adpcm_table_ptr = *dram_u32(hle, voice_ptr + VOICE_ADPCM_TABLE_PTR);
    unsigned count;

    HleVerboseMessage(hle->user_defined, "Format: ADPCM");

    HleVerboseMessage(hle->user_defined, "Loading ADPCM table: %08x", adpcm_table_ptr);
    dram_load_u16(hle, (uint16_t *)adpcm_table, adpcm_table_ptr, 128);

    if (u8_3c > (SAMPLE_BUFFER_SIZE >> 5))
        u8_3c = SAMPLE_BUFFER_SIZE >> 5;
    count = u8_3c << 5;

    *segbase = SAMPLE_BUFFER_SIZE - count;
    *offset  = u8_3e & 0x1f;

    memset(buffer, 0, sizeof(buffer));
    dma_cat8(hle, buffer, sizeof(buffer), voice_ptr + VOICE_CATSRC_0);
    adpcm_decode_frames(hle, samples + *segbase, buffer, sizeof(buffer), adpcm_table, u8_3c, u8_3e);

    if (u8_3d != 0) {
        uint8_t max_d = (uint8_t)(*segbase >> 5);
        if (u8_3d > max_d)
            u8_3d = max_d;
        if (u8_3d != 0) {
            memset(buffer, 0, sizeof(buffer));
            dma_cat8(hle, buffer, sizeof(buffer), voice_ptr + VOICE_CATSRC_1);
            adpcm_decode_frames(hle, samples, buffer, sizeof(buffer), adpcm_table, u8_3d, u8_3f);
        }
    }
}

static void adpcm_decode_frames(struct hle_t* hle,
                                int16_t *dst, const uint8_t *src, size_t src_cap,
                                const int16_t *table, uint8_t count,
                                uint8_t skip_samples)
{
    int16_t frame[32];
    const uint8_t *const src_end = src + src_cap;
    const uint8_t *nibbles = src + 8;
    unsigned i;
    bool jump_gap = false;

    HleVerboseMessage(hle->user_defined,
                      "ADPCM decode: count=%d, skip=%d",
                      count, skip_samples);

    if (skip_samples >= 32) {
        jump_gap = true;
        nibbles += 16;
        src += 4;
    }

    for (i = 0; i < count; ++i) {
        uint8_t c2;
        const int16_t *book;
        unsigned int rshift;

        if (src + 4 > src_end || nibbles + 16 > src_end) {
            memset(dst, 0, 32 * sizeof(dst[0]));
            dst += 32;
            continue;
        }

        c2 = nibbles[0];
        book = (c2 & 0x70) + table;
        rshift = (c2 & 0x0f);

        adpcm_predict_frame(frame, src, nibbles, rshift);

        memcpy(dst, frame, 2 * sizeof(frame[0]));
        adpcm_compute_residuals(dst +  2, frame +  2, book, dst     , 6);
        adpcm_compute_residuals(dst +  8, frame +  8, book, dst +  6, 8);
        adpcm_compute_residuals(dst + 16, frame + 16, book, dst + 14, 8);
        adpcm_compute_residuals(dst + 24, frame + 24, book, dst + 22, 8);

        if (jump_gap) {
            nibbles += 8;
            src += 32;
        }

        jump_gap = !jump_gap;
        nibbles += 16;
        src += 4;
        dst += 32;
    }
}

static void adpcm_predict_frame(int16_t *dst, const uint8_t *src,
                                const uint8_t *nibbles,
                                unsigned int rshift)
{
#ifdef M64P_RSP_HLE_NEON
    uint8x16_t raw = vld1q_u8(nibbles);
    uint8x8_t lo8 = vget_low_u8(raw);
    uint8x8_t hi8 = vget_high_u8(raw);
    uint8x8_t mask_hi = vdup_n_u8(0xf0);
    int16x8_t vshift = vdupq_n_s16(-(int16_t)rshift);

    uint8x8x2_t z0 = vzip_u8(vand_u8(lo8, mask_hi), vshl_n_u8(lo8, 4));
    uint8x8x2_t z1 = vzip_u8(vand_u8(hi8, mask_hi), vshl_n_u8(hi8, 4));

    vst1q_s16(dst +  0, vshlq_s16(vreinterpretq_s16_u16(vshll_n_u8(z0.val[0], 8)), vshift));
    vst1q_s16(dst +  8, vshlq_s16(vreinterpretq_s16_u16(vshll_n_u8(z0.val[1], 8)), vshift));
    vst1q_s16(dst + 16, vshlq_s16(vreinterpretq_s16_u16(vshll_n_u8(z1.val[0], 8)), vshift));
    vst1q_s16(dst + 24, vshlq_s16(vreinterpretq_s16_u16(vshll_n_u8(z1.val[1], 8)), vshift));

    dst[0] = (int16_t)((src[0] << 8) | src[1]);
    dst[1] = (int16_t)((src[2] << 8) | src[3]);
#else
    unsigned int i;

    *(dst++) = (src[0] << 8) | src[1];
    *(dst++) = (src[2] << 8) | src[3];

    for (i = 1; i < 16; ++i) {
        uint8_t byte = nibbles[i];

        *(dst++) = adpcm_predict_sample(byte, 0xf0,  8, rshift);
        *(dst++) = adpcm_predict_sample(byte, 0x0f, 12, rshift);
    }
#endif
}

static void mix_voice_samples(struct hle_t* hle, musyx_t *musyx,
                              uint32_t voice_ptr, const int16_t *samples,
                              unsigned segbase, unsigned offset, uint32_t last_sample_ptr)
{
    int i, k;

    /* parse VOICE structure */
    const uint16_t pitch_q16   = *dram_u16(hle, voice_ptr + VOICE_PITCH_Q16);
    const uint16_t pitch_shift = *dram_u16(hle, voice_ptr + VOICE_PITCH_SHIFT); /* Q4.12 */

    const uint16_t end_point     = *dram_u16(hle, voice_ptr + VOICE_END_POINT);
    const uint16_t restart_point = *dram_u16(hle, voice_ptr + VOICE_RESTART_POINT);

    const uint16_t u16_4e = *dram_u16(hle, voice_ptr + VOICE_U16_4E);

    /* init values and indices */
    int32_t       sample_idx     = (int32_t)(segbase + offset + u16_4e);
    const int32_t sample_end     = (int32_t)(segbase + end_point);
    const int32_t sample_restart = (int32_t)((restart_point & 0x7fff) +
                                   (((restart_point & 0x8000) != 0) ? 0x000 : segbase));


    uint32_t pitch_accu = pitch_q16;
    uint32_t pitch_step = pitch_shift << 4;

    int32_t  v4_env[4];
    int32_t  v4_env_step[4];
    int16_t *v4_dst[4];
    int16_t  v4[4];

    dram_load_u32(hle, (uint32_t *)v4_env,      voice_ptr + VOICE_ENV_BEGIN, 4);
    dram_load_u32(hle, (uint32_t *)v4_env_step, voice_ptr + VOICE_ENV_STEP,  4);

    v4_dst[0] = musyx->left;
    v4_dst[1] = musyx->right;
    v4_dst[2] = musyx->cc0;
    v4_dst[3] = musyx->e50;

    HleVerboseMessage(hle->user_defined,
                      "Voice debug: segbase=%d"
                      "\tu16_4e=%04x\n"
                      "\tpitch: frac0=%04x shift=%04x\n"
                      "\tend_point=%04x restart_point=%04x\n"
                      "\tenv      = %08x %08x %08x %08x\n"
                      "\tenv_step = %08x %08x %08x %08x\n",
                      segbase,
                      u16_4e,
                      pitch_q16, pitch_shift,
                      end_point, restart_point,
                      v4_env[0],      v4_env[1],      v4_env[2],      v4_env[3],
                      v4_env_step[0], v4_env_step[1], v4_env_step[2], v4_env_step[3]);

#ifdef M64P_RSP_HLE_NEON
    {
        int16_t resampled[SUBFRAME_SIZE];
        const int32x4_t c4000 = vdupq_n_s32(0x4000);

        /* Stage 1: Resample 4 samples at a time with exact saturating dot4 tree */
        for (i = 0; i < SUBFRAME_SIZE; i += 4) {
            const int16_t *luts[4];
            int32_t idxs[4];
            int j;
            bool all_in_bounds = true;

            for (j = 0; j < 4; ++j) {
                int32_t dist;
                luts[j] = RESAMPLE_LUT + ((pitch_accu & 0xfc00) >> 8);
                sample_idx += (int32_t)(pitch_accu >> 16);
                pitch_accu &= 0xffff;
                pitch_accu += pitch_step;

                dist = sample_idx - sample_end;
                if (dist >= 0)
                    sample_idx = sample_restart + dist;

                idxs[j] = sample_idx;
                if (sample_idx < 0 || sample_idx + 4 > SAMPLE_BUFFER_SIZE)
                    all_in_bounds = false;
            }

            if (all_in_bounds) {
                int16x8_t x01 = vcombine_s16(vld1_s16(samples + idxs[0]),
                                             vld1_s16(samples + idxs[1]));
                int16x8_t x23 = vcombine_s16(vld1_s16(samples + idxs[2]),
                                             vld1_s16(samples + idxs[3]));
                int16x8_t c01 = vcombine_s16(vld1_s16(luts[0]), vld1_s16(luts[1]));
                int16x8_t c23 = vcombine_s16(vld1_s16(luts[2]), vld1_s16(luts[3]));
                int16x8_t p01 = vqrdmulhq_s16(x01, c01);
                int16x8_t p23 = vqrdmulhq_s16(x23, c23);
                int16x8x2_t u1 = vuzpq_s16(p01, p23);
                int16x8_t s1 = vqaddq_s16(u1.val[0], u1.val[1]);
                int16x4x2_t u2 = vuzp_s16(vget_low_s16(s1), vget_high_s16(s1));
                vst1_s16(resampled + i, vqadd_s16(u2.val[0], u2.val[1]));
            } else {
                for (j = 0; j < 4; ++j) {
                    int32_t sidx = idxs[j];
                    int16_t v = 0;
                    if (sidx >= 0 && sidx + 4 <= SAMPLE_BUFFER_SIZE) {
                        v = clamp_s16(dot4(samples + sidx, luts[j]));
                    } else if (sidx >= 0 && sidx < SAMPLE_BUFFER_SIZE) {
                        int16_t tail[4] = { 0, 0, 0, 0 };
                        int32_t t;
                        for (t = 0; t < 4 && sidx + t < SAMPLE_BUFFER_SIZE; ++t)
                            tail[t] = samples[sidx + t];
                        v = clamp_s16(dot4(tail, luts[j]));
                    }
                    resampled[i + j] = v;
                }
            }
        }

        /* Stage 2: 4-channel envmix (8 samples/iter) + compute v4[k] once at sample 191 */
        for (k = 0; k < 4; ++k) {
            uint32_t env_u = (uint32_t)v4_env[k];
            uint32_t step_u = (uint32_t)v4_env_step[k];
            int16_t *dst = v4_dst[k];
            int32_t env_last = (int32_t)(env_u + (SUBFRAME_SIZE - 1u) * step_u);

            v4[k] = clamp_s16(vmulf(resampled[SUBFRAME_SIZE - 1], (int16_t)(env_last >> 16)));

            if (step_u == 0 && (int16_t)((int32_t)env_u >> 16) != INT16_MIN) {
                int16_t gain16 = (int16_t)((int32_t)env_u >> 16);
                for (i = 0; i < SUBFRAME_SIZE; i += 8) {
                    int16x8_t vv = vld1q_s16(resampled + i);
                    int16x8_t vd = vld1q_s16(dst + i);
                    vst1q_s16(dst + i, vqaddq_s16(vd, vqrdmulhq_n_s16(vv, gain16)));
                }
            } else {
                uint32_t init_lo[4] = {
                    env_u,
                    env_u + step_u,
                    env_u + 2u * step_u,
                    env_u + 3u * step_u
                };
                uint32x4_t e_lo = vld1q_u32(init_lo);
                uint32x4_t e_hi = vaddq_u32(e_lo, vdupq_n_u32(4u * step_u));
                uint32x4_t step8 = vdupq_n_u32(8u * step_u);

                for (i = 0; i < SUBFRAME_SIZE; i += 8) {
                    int16x8_t vv = vld1q_s16(resampled + i);
                    int16x8_t vd = vld1q_s16(dst + i);
                    int16x4_t g_lo = vshrn_n_s32(vreinterpretq_s32_u32(e_lo), 16);
                    int16x4_t g_hi = vshrn_n_s32(vreinterpretq_s32_u32(e_hi), 16);
                    int32x4_t a_lo = vshrq_n_s32(
                        vaddq_s32(vmull_s16(vget_low_s16(vv), g_lo), c4000), 15);
                    int32x4_t a_hi = vshrq_n_s32(
                        vaddq_s32(vmull_s16(vget_high_s16(vv), g_hi), c4000), 15);
                    int32x4_t sum_lo = vaddq_s32(a_lo, vmovl_s16(vget_low_s16(vd)));
                    int32x4_t sum_hi = vaddq_s32(a_hi, vmovl_s16(vget_high_s16(vd)));

                    vst1q_s16(dst + i, vcombine_s16(vqmovn_s32(sum_lo), vqmovn_s32(sum_hi)));
                    e_lo = vaddq_u32(e_lo, step8);
                    e_hi = vaddq_u32(e_hi, step8);
                }
            }
        }
    }
#else
    for (i = 0; i < SUBFRAME_SIZE; ++i) {
        /* update sample and lut pointers and then pitch_accu */
        const int16_t *lut = (RESAMPLE_LUT + ((pitch_accu & 0xfc00) >> 8));
        int32_t dist;
        int16_t v = 0;

        sample_idx += (int32_t)(pitch_accu >> 16);
        pitch_accu &= 0xffff;
        pitch_accu += pitch_step;

        /* handle end/restart points */
        dist = sample_idx - sample_end;
        if (dist >= 0)
            sample_idx = sample_restart + dist;

        /* apply resample filter (bounds-checked against SAMPLE_BUFFER_SIZE) */
        if (sample_idx >= 0 && sample_idx + 4 <= SAMPLE_BUFFER_SIZE) {
            v = clamp_s16(dot4(samples + sample_idx, lut));
        } else if (sample_idx >= 0 && sample_idx < SAMPLE_BUFFER_SIZE) {
            int16_t tail[4] = { 0, 0, 0, 0 };
            int32_t t;
            for (t = 0; t < 4 && sample_idx + t < SAMPLE_BUFFER_SIZE; ++t)
                tail[t] = samples[sample_idx + t];
            v = clamp_s16(dot4(tail, lut));
        }

        for (k = 0; k < 4; ++k) {
            /* envmix (matches RSP vmulf + vmadh) */
            int32_t accu = vmulf(v, (int16_t)(v4_env[k] >> 16));
            v4[k] = clamp_s16(accu);
            *(v4_dst[k]) = clamp_s16(accu + *(v4_dst[k]));

            /* update envelopes and dst pointers */
            ++(v4_dst[k]);
            v4_env[k] += v4_env_step[k];
        }
    }
#endif

    /* save last resampled sample */
    dram_store_u16(hle, (uint16_t *)v4, last_sample_ptr, 4);

    HleVerboseMessage(hle->user_defined,
                      "last_sample = %04x %04x %04x %04x",
                      v4[0], v4[1], v4[2], v4[3]);
}


static void sfx_stage(struct hle_t* hle, mix_sfx_with_main_subframes_t mix_sfx_with_main_subframes,
                      musyx_t *musyx, uint32_t sfx_ptr, uint16_t idx)
{
    unsigned int i;

    int16_t buffer[SUBFRAME_SIZE + 4];
    int16_t *subframe = buffer + 4;

    uint32_t tap_delays[8];
    int16_t tap_gains[8];
    int16_t fir4_hcoeffs[4];

    int16_t delayed[SUBFRAME_SIZE];
    int dpos, dlength;

    uint32_t pos;
    uint32_t cbuffer_ptr;
    uint32_t cbuffer_length;
    uint16_t tap_count;
    int16_t fir4_hgain;
    uint16_t sfx_gains[2];

    HleVerboseMessage(hle->user_defined, "SFX: %08x, idx=%d", sfx_ptr, idx);

    if (sfx_ptr == 0)
        return;

    /* load sfx  parameters */
    cbuffer_ptr    = *dram_u32(hle, sfx_ptr + SFX_CBUFFER_PTR);
    cbuffer_length = *dram_u32(hle, sfx_ptr + SFX_CBUFFER_LENGTH);

    if (cbuffer_length < SUBFRAME_SIZE)
        return;

    pos = ((uint32_t)idx * SUBFRAME_SIZE) % cbuffer_length;

    tap_count      = *dram_u16(hle, sfx_ptr + SFX_TAP_COUNT);
    if (tap_count > 8)
        tap_count = 8;

    dram_load_u32(hle, tap_delays, sfx_ptr + SFX_TAP_DELAYS, 8);
    dram_load_u16(hle, (uint16_t *)tap_gains,  sfx_ptr + SFX_TAP_GAINS,  8);

    fir4_hgain     = *dram_u16(hle, sfx_ptr + SFX_FIR4_HGAIN);
    dram_load_u16(hle, (uint16_t *)fir4_hcoeffs, sfx_ptr + SFX_FIR4_HCOEFFS, 4);

    sfx_gains[0]   = *dram_u16(hle, sfx_ptr + SFX_U16_3C);
    sfx_gains[1]   = *dram_u16(hle, sfx_ptr + SFX_U16_3E);

    HleVerboseMessage(hle->user_defined,
                      "cbuffer: ptr=%08x length=%x", cbuffer_ptr,
                      cbuffer_length);

    HleVerboseMessage(hle->user_defined,
                      "fir4: hgain=%04x hcoeff=%04x %04x %04x %04x",
                      fir4_hgain,
                      fir4_hcoeffs[0], fir4_hcoeffs[1], fir4_hcoeffs[2], fir4_hcoeffs[3]);

    HleVerboseMessage(hle->user_defined,
                      "tap count=%d\n"
                      "delays: %08x %08x %08x %08x %08x %08x %08x %08x\n"
                      "gains:  %04x %04x %04x %04x %04x %04x %04x %04x",
                      tap_count,
                      tap_delays[0], tap_delays[1], tap_delays[2], tap_delays[3],
                      tap_delays[4], tap_delays[5], tap_delays[6], tap_delays[7],
                      tap_gains[0], tap_gains[1], tap_gains[2], tap_gains[3],
                      tap_gains[4], tap_gains[5], tap_gains[6], tap_gains[7]);

    HleVerboseMessage(hle->user_defined, "sfx_gains=%04x %04x", sfx_gains[0], sfx_gains[1]);

    /* mix up to 8 delayed subframes */
    memset(subframe, 0, SUBFRAME_SIZE * sizeof(subframe[0]));
    for (i = 0; i < tap_count; ++i) {

        dpos = pos - tap_delays[i];
        while (dpos < 0)
            dpos += cbuffer_length;
        dpos %= cbuffer_length;
        dlength = SUBFRAME_SIZE;

        if ((uint32_t)(dpos + SUBFRAME_SIZE) > cbuffer_length) {
            dlength = cbuffer_length - dpos;
            dram_load_u16(hle, (uint16_t *)delayed + dlength, cbuffer_ptr, SUBFRAME_SIZE - dlength);
        }

        dram_load_u16(hle, (uint16_t *)delayed, cbuffer_ptr + dpos * 2, dlength);

        mix_subframes(subframe, delayed, tap_gains[i]);
    }

    /* add resulting subframe to main subframes */
    mix_sfx_with_main_subframes(musyx, subframe, sfx_gains);

    /* apply FIR4 filter and writeback filtered result */
    memcpy(buffer, musyx->subframe_740_last4, 4 * sizeof(int16_t));
    memcpy(musyx->subframe_740_last4, subframe + SUBFRAME_SIZE - 4, 4 * sizeof(int16_t));
    mix_fir4(musyx->e50, buffer + 1, fir4_hgain, fir4_hcoeffs);
    dram_store_u16(hle, (uint16_t *)musyx->e50, cbuffer_ptr + pos * 2, SUBFRAME_SIZE);
}

static void mix_sfx_with_main_subframes_v1(musyx_t *musyx, const int16_t *subframe,
                                           const uint16_t* UNUSED(gains))
{
    unsigned i;

#ifdef M64P_RSP_HLE_NEON
    for (i = 0; i < SUBFRAME_SIZE; i += 8) {
        int16x8_t v = vld1q_s16(subframe + i);
        vst1q_s16(musyx->left  + i, vqaddq_s16(vld1q_s16(musyx->left  + i), v));
        vst1q_s16(musyx->right + i, vqaddq_s16(vld1q_s16(musyx->right + i), v));
    }
#else
    for (i = 0; i < SUBFRAME_SIZE; ++i) {
        int16_t v = subframe[i];
        musyx->left[i]  = clamp_s16(musyx->left[i]  + v);
        musyx->right[i] = clamp_s16(musyx->right[i] + v);
    }
#endif
}

static void mix_sfx_with_main_subframes_v2(musyx_t *musyx, const int16_t *subframe,
                                           const uint16_t* gains)
{
    unsigned i;

#ifdef M64P_RSP_HLE_NEON
    {
        const int32_t g0 = (int32_t)gains[0];
        const int32_t g1 = (int32_t)gains[1];

        for (i = 0; i < SUBFRAME_SIZE; i += 8) {
            int16x8_t vv = vld1q_s16(subframe + i);
            int32x4_t vlo = vmovl_s16(vget_low_s16(vv));
            int32x4_t vhi = vmovl_s16(vget_high_s16(vv));
            int16x8_t vv1 = vcombine_s16(vshrn_n_s32(vmulq_n_s32(vlo, g0), 16),
                                         vshrn_n_s32(vmulq_n_s32(vhi, g0), 16));
            int16x8_t vv2 = vcombine_s16(vshrn_n_s32(vmulq_n_s32(vlo, g1), 16),
                                         vshrn_n_s32(vmulq_n_s32(vhi, g1), 16));

            vst1q_s16(musyx->left  + i, vqaddq_s16(vld1q_s16(musyx->left  + i), vv1));
            vst1q_s16(musyx->right + i, vqaddq_s16(vld1q_s16(musyx->right + i), vv1));
            vst1q_s16(musyx->cc0   + i, vqaddq_s16(vld1q_s16(musyx->cc0   + i), vv2));
        }
    }
#else
    for (i = 0; i < SUBFRAME_SIZE; ++i) {
        int16_t v = subframe[i];
        int16_t v1 = (int32_t)(v * gains[0]) >> 16;
        int16_t v2 = (int32_t)(v * gains[1]) >> 16;

        musyx->left[i]  = clamp_s16(musyx->left[i]  + v1);
        musyx->right[i] = clamp_s16(musyx->right[i] + v1);
        musyx->cc0[i]   = clamp_s16(musyx->cc0[i]   + v2);
    }
#endif
}

static void mix_samples(int16_t *y, int16_t x, int16_t hgain)
{
    *y = clamp_s16(*y + ((x * hgain + 0x4000) >> 15));
}

static void mix_subframes(int16_t *y, const int16_t *x, int16_t hgain)
{
    unsigned int i;

#ifdef M64P_RSP_HLE_NEON
    if (hgain != INT16_MIN) {
        for (i = 0; i < SUBFRAME_SIZE; i += 8) {
            int16x8_t vx = vld1q_s16(x + i);
            int16x8_t vy = vld1q_s16(y + i);
            vst1q_s16(y + i, vqaddq_s16(vy, vqrdmulhq_n_s16(vx, hgain)));
        }
        return;
    }
#endif

    for (i = 0; i < SUBFRAME_SIZE; ++i)
        mix_samples(&y[i], x[i], hgain);
}

static void mix_fir4(int16_t *y, const int16_t *x, int16_t hgain, const int16_t *hcoeffs)
{
    unsigned int i;
    int16_t h[4];

    h[0] = clamp_s16(vmulf(hgain, hcoeffs[0]));
    h[1] = clamp_s16(vmulf(hgain, hcoeffs[1]));
    h[2] = clamp_s16(vmulf(hgain, hcoeffs[2]));
    h[3] = clamp_s16(vmulf(hgain, hcoeffs[3]));

#ifdef M64P_RSP_HLE_NEON
    for (i = 0; i < SUBFRAME_SIZE; i += 8) {
        int16x8_t p0 = vqrdmulhq_n_s16(vld1q_s16(x + i + 0), h[0]);
        int16x8_t p1 = vqrdmulhq_n_s16(vld1q_s16(x + i + 1), h[1]);
        int16x8_t p2 = vqrdmulhq_n_s16(vld1q_s16(x + i + 2), h[2]);
        int16x8_t p3 = vqrdmulhq_n_s16(vld1q_s16(x + i + 3), h[3]);
        int16x8_t v = vqaddq_s16(vqaddq_s16(p0, p1), vqaddq_s16(p2, p3));
        vst1q_s16(y + i, vqaddq_s16(vld1q_s16(y + i), v));
    }
#else
    for (i = 0; i < SUBFRAME_SIZE; ++i) {
        int16_t p0 = clamp_s16(vmulf(h[0], x[i]));
        int16_t p1 = clamp_s16(vmulf(h[1], x[i + 1]));
        int16_t p2 = clamp_s16(vmulf(h[2], x[i + 2]));
        int16_t p3 = clamp_s16(vmulf(h[3], x[i + 3]));
        int16_t v = clamp_s16(clamp_s16(p0 + p1) + clamp_s16(p2 + p3));
        y[i] = clamp_s16(y[i] + v);
    }
#endif
}

static void interleave_stage_v1(struct hle_t* hle, musyx_t *musyx, uint32_t output_ptr)
{
    size_t i;

    int16_t base_left;
    int16_t base_right;

    int16_t *left;
    int16_t *right;
    uint32_t *dst;

    HleVerboseMessage(hle->user_defined, "interleave: %08x", output_ptr);

    base_left  = clamp_s16(musyx->base_vol[0]);
    base_right = clamp_s16(musyx->base_vol[1]);

    left  = musyx->left;
    right = musyx->right;
    dst  = dram_u32(hle, output_ptr);

#ifdef M64P_RSP_HLE_NEON
    {
        const int16x8_t vbase_l = vdupq_n_s16(base_left);
        const int16x8_t vbase_r = vdupq_n_s16(base_right);

        for (i = 0; i < SUBFRAME_SIZE; i += 8) {
            int16x8_t vl = vqaddq_s16(vld1q_s16(left + i), vbase_l);
            int16x8_t vr = vqaddq_s16(vld1q_s16(right + i), vbase_r);
            uint16x8x2_t pair;
#ifdef M64P_BIG_ENDIAN
            pair.val[0] = vreinterpretq_u16_s16(vl);
            pair.val[1] = vreinterpretq_u16_s16(vr);
#else
            pair.val[0] = vreinterpretq_u16_s16(vr);
            pair.val[1] = vreinterpretq_u16_s16(vl);
#endif
            vst2q_u16((uint16_t *)(dst + i), pair);
        }
    }
#else
    for (i = 0; i < SUBFRAME_SIZE; ++i) {
        uint16_t l = clamp_s16(*(left++)  + base_left);
        uint16_t r = clamp_s16(*(right++) + base_right);

        *(dst++) = ((uint32_t)l << 16) | r;
    }
#endif
}

static void interleave_stage_v2(struct hle_t* hle, musyx_t *musyx,
                                uint16_t mask_16, uint32_t ptr_18,
                                uint32_t ptr_1c, uint32_t output_ptr)
{
    unsigned i, k;
    int16_t subframe[SUBFRAME_SIZE];
    uint32_t *dst;
    uint16_t mask;

    HleVerboseMessage(hle->user_defined,
                      "mask_16=%04x ptr_18=%08x ptr_1c=%08x output_ptr=%08x",
                      mask_16, ptr_18, ptr_1c, output_ptr);

    /* compute L_total, R_total and update subframe @ptr_1c */
    memset(subframe, 0, SUBFRAME_SIZE*sizeof(subframe[0]));

#ifdef M64P_RSP_HLE_NEON
    dram_load_u16(hle, (uint16_t *)musyx->left, ptr_1c, SUBFRAME_SIZE);
    for (i = 0; i < SUBFRAME_SIZE; i += 8)
        vst1q_s16(musyx->right + i, vqnegq_s16(vld1q_s16(musyx->left + i)));

    for (k = 0, mask = 1; k < 8; ++k, mask <<= 1, ptr_18 += 8) {
        int16_t hgain;
        uint32_t address;
        int16_t tmp[SUBFRAME_SIZE];

        if ((mask_16 & mask) == 0)
            continue;

        address = *dram_u32(hle, ptr_18);
        hgain   = *dram_u16(hle, ptr_18 + 4);

        dram_load_u16(hle, (uint16_t *)tmp, address, SUBFRAME_SIZE);
        mix_subframes(musyx->left, tmp, hgain);

        dram_load_u16(hle, (uint16_t *)tmp, address + 2 * SUBFRAME_SIZE, SUBFRAME_SIZE);
        mix_subframes(musyx->right, tmp, hgain);

        dram_load_u16(hle, (uint16_t *)tmp, address + 4 * SUBFRAME_SIZE, SUBFRAME_SIZE);
        mix_subframes(subframe, tmp, hgain);
    }

    /* interleave L_total and R_total */
    dst = dram_u32(hle, output_ptr);
    for (i = 0; i < SUBFRAME_SIZE; i += 8) {
        uint16x8x2_t pair;
#ifdef M64P_BIG_ENDIAN
        pair.val[0] = vld1q_u16((const uint16_t *)(musyx->left + i));
        pair.val[1] = vld1q_u16((const uint16_t *)(musyx->right + i));
#else
        pair.val[0] = vld1q_u16((const uint16_t *)(musyx->right + i));
        pair.val[1] = vld1q_u16((const uint16_t *)(musyx->left + i));
#endif
        vst2q_u16((uint16_t *)(dst + i), pair);
    }
#else
    for(i = 0; i < SUBFRAME_SIZE; ++i) {
        int16_t v = *dram_u16(hle, ptr_1c + i*2);
        musyx->left[i] = v;
        musyx->right[i] = clamp_s16(-v);
    }

    for (k = 0, mask = 1; k < 8; ++k, mask <<= 1, ptr_18 += 8) {
        int16_t hgain;
        uint32_t address;

        if ((mask_16 & mask) == 0)
            continue;

        address = *dram_u32(hle, ptr_18);
        hgain   = *dram_u16(hle, ptr_18 + 4);

        for(i = 0; i < SUBFRAME_SIZE; ++i, address += 2) {
            mix_samples(&musyx->left[i],  *dram_u16(hle, address), hgain);
            mix_samples(&musyx->right[i], *dram_u16(hle, address + 2*SUBFRAME_SIZE), hgain);
            mix_samples(&subframe[i],     *dram_u16(hle, address + 4*SUBFRAME_SIZE), hgain);
        }
    }

    /* interleave L_total and R_total */
    dst = dram_u32(hle, output_ptr);
    for(i = 0; i < SUBFRAME_SIZE; ++i) {
        uint16_t l = musyx->left[i];
        uint16_t r = musyx->right[i];
        *(dst++) = ((uint32_t)l << 16) | r;
    }
#endif

    /* writeback subframe @ptr_1c */
    dram_store_u16(hle, (uint16_t*)subframe, ptr_1c, SUBFRAME_SIZE);
}
