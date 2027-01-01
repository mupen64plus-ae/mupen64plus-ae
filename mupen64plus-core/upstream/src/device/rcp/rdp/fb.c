/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus - fb.c                                                    *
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

#include "fb.h"

#include "api/m64p_types.h"
#include "api/callbacks.h"
#include "device/memory/memory.h"
#include "device/r4300/r4300_core.h"
#ifdef NEW_DYNAREC
#include "device/r4300/new_dynarec/new_dynarec.h"
#endif
#include "device/rdram/rdram.h"
#include "osal/preproc.h"
#include "plugin/plugin.h"

#include <string.h>

static osal_inline int fb_info_range(const struct fb* fb, const FrameBufferInfo* fb_info, uint32_t* out_begin, uint32_t* out_end)
{
    uint32_t addr;
    uint64_t size;
    uint32_t max_dram;

    if (fb_info->addr == 0 || fb_info->width == 0 || fb_info->height == 0 || fb_info->size == 0) {
        return 0;
    }

    addr = fb_info->addr & UINT32_C(0x1fffffff);
    max_dram = (uint32_t)fb->rdram->dram_size;
    if (max_dram > ((uint32_t)FB_DIRTY_PAGES_COUNT << 12)) {
        max_dram = (uint32_t)FB_DIRTY_PAGES_COUNT << 12;
    }
    if (addr == 0 || addr >= max_dram) {
        return 0;
    }

    size = (uint64_t)fb_info->width * (uint64_t)fb_info->height * (uint64_t)fb_info->size;
    if (size == 0) {
        return 0;
    }

    *out_begin = addr;
    *out_end = ((uint64_t)addr + size - 1 < max_dram) ? (uint32_t)((uint64_t)addr + size - 1) : (max_dram - 1);
    return 1;
}

void pre_framebuffer_read(struct fb* fb, uint32_t address)
{
    uint32_t phys;
    uint32_t page;
    size_t i;

    if (!fb->infos[0].addr) {
        return;
    }

    phys = address & UINT32_C(0x1fffffff);
    page = phys >> 12;
    if (page >= FB_DIRTY_PAGES_COUNT || !fb->dirty_page[page]) {
        return;
    }

    for (i = 0; i < FB_INFOS_COUNT; ++i) {
        uint32_t begin, end;
        if (!fb_info_range(fb, &fb->infos[i], &begin, &end)) {
            continue;
        }

        /* if address is within a fb and its page is dirty,
         * notify GFX plugin and mark page as not dirty */
        if ((phys >= begin) && (phys <= end)) {
            gfx.fBRead(phys);
            fb->dirty_page[page] = 0;
#ifdef NEW_DYNAREC
            if (fb->r4300->emumode == EMUMODE_DYNAREC) {
                new_dynarec_fb_mark_page_clean_read(fb->r4300, page);
            }
#endif
            break;
        }
    }
}

void post_framebuffer_write(struct fb* fb, uint32_t address, uint32_t length)
{
    uint32_t phys;
    uint32_t write_end;
    size_t i, j;
    unsigned char size;

    if (!fb->infos[0].addr || length == 0) {
        return;
    }

    phys = address & UINT32_C(0x1fffffff);
    write_end = phys + length - 1;

    if (length % 4 == 0)
        size = 4;
    else if (length % 2 == 0)
        size = 2;
    else
        size = 1;

    for (i = 0; i < FB_INFOS_COUNT; ++i) {
        uint32_t begin, end;
        if (!fb_info_range(fb, &fb->infos[i], &begin, &end)) {
            continue;
        }

        /* Fast range reject before stepping through large DMA writes */
        if (write_end < begin || phys > end) {
            continue;
        }

        /* if address is within a fb notify GFX plugin */
        for (j = 0; j < length; j += size) {
            if ((phys + j >= begin) && (phys + j <= end)) {
                gfx.fBWrite(phys + j, size);
            }
        }
    }
}


void init_fb(struct fb* fb,
             struct memory* mem,
             struct rdram* rdram,
             struct r4300_core* r4300)
{
    fb->mem = mem;
    fb->rdram = rdram;
    fb->r4300 = r4300;
}

void poweron_fb(struct fb* fb)
{
    memset(fb->dirty_page, 0, FB_DIRTY_PAGES_COUNT*sizeof(fb->dirty_page[0]));
    memset(fb->protected_page, 0, FB_DIRTY_PAGES_COUNT*sizeof(fb->protected_page[0]));
    memset(fb->infos, 0, FB_INFOS_COUNT*sizeof(fb->infos[0]));
    fb->once = 1;
}

void read_rdram_fb(void* opaque, uint32_t address, uint32_t* value)
{
    struct fb* fb = (struct fb*)opaque;
    pre_framebuffer_read(fb, address);
    read_rdram_dram(fb->rdram, address, value);
}

void write_rdram_fb(void* opaque, uint32_t address, uint32_t value, uint32_t mask)
{
    struct fb* fb = (struct fb*)opaque;
    write_rdram_dram(fb->rdram, address, value, mask);

    uint32_t addr = address & ~0x3;
    size_t size = 4;

    switch(mask)
    {
    case 0x000000ff:
        addr += (3 ^ S8);
        size = 1;
        break;

    case 0x0000ff00:
        addr += (2 ^ S8);
        size = 1;
        break;

    case 0x00ff0000:
        addr += (1 ^ S8);
        size = 1;
        break;

    case 0xff000000:
        addr += (0 ^ S8);
        size = 1;
        break;

    case 0x0000ffff:
        addr += (2 ^ S16);
        size = 2;
        break;

    case 0xffff0000:
        addr += (0 ^ S16);
        size = 2;
        break;

    case 0xffffff00:
        addr += (0 ^ Sh16);
        size = 3;
        break;

    case 0x00ffffff:
        addr += (1 ^ Sh16);
        size = 3;
        break;

    case 0xffffffff:
        addr += 0;
        size = 4;
        break;

    default:
        DebugMessage(M64MSG_WARNING, "Unknown mask %08x !!!", mask);
    }

    post_framebuffer_write(fb, addr, size);
}


#define R(x) read_ ## x
#define W(x) write_ ## x
#define RW(x) R(x), W(x)

void protect_framebuffers(struct fb* fb)
{
    size_t i, j;
    int any_valid = 0;
    struct mem_mapping fb_mapping = { 0, 0, M64P_MEM_RDRAM, { fb, RW(rdram_fb) } };

    /* check API support */
    if (!(gfx.fBGetFrameBufferInfo && gfx.fBRead && gfx.fBWrite)
#ifndef NEW_DYNAREC
        || fb->r4300->emumode == EMUMODE_DYNAREC
#endif
    ) {
        return;
    }

    /* ask fb info to gfx plugin */
    memset(fb->infos, 0, sizeof(fb->infos));
    gfx.fBGetFrameBufferInfo(fb->infos);

    /* Compact only valid FB entries to the front of fb->infos */
    {
        size_t dst = 0;
        for (i = 0; i < FB_INFOS_COUNT; ++i) {
            uint32_t begin, end;
            if (fb_info_range(fb, &fb->infos[i], &begin, &end)) {
                if (dst != i) {
                    fb->infos[dst] = fb->infos[i];
                }
                dst++;
            }
        }
        for (i = dst; i < FB_INFOS_COUNT; ++i) {
            memset(&fb->infos[i], 0, sizeof(fb->infos[i]));
        }
        any_valid = (dst > 0);
    }
    if (!any_valid) {
        return;
    }

    /* One-time setup to ensure memory accesses trap into fb handlers */
    if (fb->once) {
        fb->once = 0;
#ifdef NEW_DYNAREC
        if (fb->r4300->emumode == EMUMODE_DYNAREC) {
            new_dynarec_enable_fb_info(fb->r4300);
        } else {
            invalidate_r4300_cached_code(fb->r4300, 0, 0);
        }
#else
        fb->r4300->recomp.fast_memory = 0;
        invalidate_r4300_cached_code(fb->r4300, 0, 0);
#endif
    }

    for (i = 0; i < FB_INFOS_COUNT; ++i) {
        uint32_t begin, end;
        if (!fb_info_range(fb, &fb->infos[i], &begin, &end)) {
            continue;
        }

        /* map fb rw handlers */
        fb_mapping.begin = begin;
        fb_mapping.end   = end;
        apply_mem_mapping(fb->mem, &fb_mapping);

        /* mark all pages that are within a fb as protected and dirty */
        for (j = begin >> 12; j <= (end >> 12); ++j) {
            fb->protected_page[j] = 1;
            fb->dirty_page[j] = 1;
        }

#ifdef NEW_DYNAREC
        if (fb->r4300->emumode == EMUMODE_DYNAREC) {
            new_dynarec_fb_protect_range(fb->r4300, begin, end);
        }
#endif
    }
}

void unprotect_framebuffers(struct fb* fb)
{
    size_t i, j;
    struct mem_mapping ram_mapping = { 0, 0, M64P_MEM_RDRAM, { fb->rdram, RW(rdram_dram) } };

    /* return early if FB info is not supported or empty */
    if (!fb->infos[0].addr) {
        return;
    }

    for (i = 0; i < FB_INFOS_COUNT; ++i) {
        uint32_t begin, end;
        if (!fb_info_range(fb, &fb->infos[i], &begin, &end)) {
            continue;
        }

        /* restore ram rw handlers */
        ram_mapping.begin = begin;
        ram_mapping.end   = end;
        apply_mem_mapping(fb->mem, &ram_mapping);

        for (j = begin >> 12; j <= (end >> 12); ++j) {
            fb->protected_page[j] = 0;
            fb->dirty_page[j] = 0;
        }

#ifdef NEW_DYNAREC
        if (fb->r4300->emumode == EMUMODE_DYNAREC) {
            new_dynarec_fb_unprotect_range(fb->r4300, begin, end);
        }
#endif
    }

    memset(fb->infos, 0, sizeof(fb->infos));
}
