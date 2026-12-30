/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus - cart_rom.c                                              *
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

#include "cart_rom.h"

#define M64P_CORE_PROTOTYPES 1
#include "api/callbacks.h"
#include "api/m64p_types.h"

#include "device/memory/memory.h"
#include "device/r4300/r4300_core.h"
#include "device/rcp/pi/pi_controller.h"
#include "device/rdram/rdram.h"

#define __STDC_FORMAT_MACROS
#include <inttypes.h>
#include <string.h>

#if defined(__ARM_NEON) || defined(__aarch64__)
#include <arm_neon.h>
#endif

#define CART_ROM_ADDR_MASK UINT32_C(0xefffffff);


void init_cart_rom(struct cart_rom* cart_rom,
                   uint8_t* rom, size_t rom_size,
                   struct r4300_core* r4300,
                   struct pi_controller* pi)
{
    cart_rom->rom = rom;
    cart_rom->rom_size = rom_size;

    cart_rom->r4300 = r4300;
    cart_rom->pi = pi;
}

void poweron_cart_rom(struct cart_rom* cart_rom)
{
    cart_rom->last_write = 0;
}


void read_cart_rom(void* opaque, uint32_t address, uint32_t* value)
{
    struct cart_rom* cart_rom = (struct cart_rom*)opaque;
    uint32_t addr = rom_address(address);

    if (cart_rom->pi->regs[PI_STATUS_REG] & PI_STATUS_IO_BUSY)
    {
        *value = cart_rom->last_write;
    }
    else if (addr < cart_rom->rom_size)
    {
        *value = *(uint32_t*)(cart_rom->rom + addr);
    }
    else
    {
        *value = 0;
    }
}

void write_cart_rom(void* opaque, uint32_t address, uint32_t value, uint32_t mask)
{
    struct cart_rom* cart_rom = (struct cart_rom*)opaque;
    cart_rom->last_write = value & mask;

    if (!validate_pi_request(cart_rom->pi))
        return;

    /* Mark IO as busy */
    cart_rom->pi->regs[PI_STATUS_REG] |= PI_STATUS_IO_BUSY;
    cp0_update_count(cart_rom->r4300);
    add_interrupt_event(&cart_rom->r4300->cp0, PI_INT, 0x1000);
}

unsigned int cart_rom_dma_read(void* opaque, const uint8_t* dram, uint32_t dram_addr, uint32_t cart_addr, uint32_t length)
{
    cart_addr &= CART_ROM_ADDR_MASK;

    DebugMessage(M64MSG_WARNING, "DMA Writing to CART_ROM: 0x%" PRIX32 " -> 0x%" PRIX32 " (0x%" PRIX32 ")", dram_addr, cart_addr, length);

    return /* length / 8 */0x1000;
}

unsigned int cart_rom_dma_write(void* opaque, uint8_t* dram, uint32_t dram_addr, uint32_t cart_addr, uint32_t length)
{
#if !defined(M64P_BIG_ENDIAN)
    size_t i;
#endif
    struct cart_rom* cart_rom = (struct cart_rom*)opaque;
    const uint8_t* mem = cart_rom->rom;
    size_t dram_size = cart_rom->r4300->rdram->dram_size;
    size_t rom_size = cart_rom->rom_size;
    size_t total_len, copy_len, zero_len;

    cart_addr &= CART_ROM_ADDR_MASK;

    if (dram_addr >= dram_size)
    {
        total_len = 0;
    }
    else
    {
        size_t dram_avail = dram_size - dram_addr;
        total_len = (length < dram_avail) ? length : dram_avail;
    }

    if (cart_addr >= rom_size)
    {
        copy_len = 0;
    }
    else
    {
        size_t rom_avail = rom_size - cart_addr;
        copy_len = (total_len < rom_avail) ? total_len : rom_avail;
    }
    zero_len = total_len - copy_len;

    if (copy_len > 0)
    {
#if defined(M64P_BIG_ENDIAN)
        memcpy(dram + dram_addr, mem + cart_addr, copy_len);
#else
        if ((dram_addr & 3) == (cart_addr & 3))
        {
            size_t head = (4 - (dram_addr & 3)) & 3;
            size_t body;
            if (head > copy_len) head = copy_len;
            for (i = 0; i < head; ++i) {
                dram[(dram_addr + i) ^ S8] = mem[(cart_addr + i) ^ S8];
            }
            body = (copy_len - head) & ~(size_t)3;
            if (body > 0) {
                memcpy(dram + dram_addr + head, mem + cart_addr + head, body);
            }
            for (i = head + body; i < copy_len; ++i) {
                dram[(dram_addr + i) ^ S8] = mem[(cart_addr + i) ^ S8];
            }
        }
        else
        {
            size_t head = (4 - (dram_addr & 3)) & 3;
            if (head > copy_len) head = copy_len;
            for (i = 0; i < head; ++i) {
                dram[(dram_addr + i) ^ S8] = mem[(cart_addr + i) ^ S8];
            }
#if defined(__ARM_NEON) || defined(__aarch64__)
            {
                size_t d = dram_addr + i;
                size_t s = cart_addr + i;
                size_t rem = copy_len - i;
                size_t s_aligned = s & ~(size_t)3;
                if (rem >= 16 && s_aligned + 32 <= rom_size) {
                    size_t max_by_rom = (rom_size - s_aligned - 16) & ~(size_t)15;
                    size_t max_by_rem = rem & ~(size_t)15;
                    size_t neon_bytes = (max_by_rem < max_by_rom) ? max_by_rem : max_by_rom;
                    size_t off;
                    uint8x16_t b0 = vrev32q_u8(vld1q_u8(mem + s_aligned));
                    switch (s & 3) {
                    case 1:
                        for (off = 0; off < neon_bytes; off += 16) {
                            uint8x16_t b1 = vrev32q_u8(vld1q_u8(mem + s_aligned + off + 16));
                            vst1q_u8(dram + d + off, vrev32q_u8(vextq_u8(b0, b1, 1)));
                            b0 = b1;
                        }
                        break;
                    case 2:
                        for (off = 0; off < neon_bytes; off += 16) {
                            uint8x16_t b1 = vrev32q_u8(vld1q_u8(mem + s_aligned + off + 16));
                            vst1q_u8(dram + d + off, vrev32q_u8(vextq_u8(b0, b1, 2)));
                            b0 = b1;
                        }
                        break;
                    case 3:
                        for (off = 0; off < neon_bytes; off += 16) {
                            uint8x16_t b1 = vrev32q_u8(vld1q_u8(mem + s_aligned + off + 16));
                            vst1q_u8(dram + d + off, vrev32q_u8(vextq_u8(b0, b1, 3)));
                            b0 = b1;
                        }
                        break;
                    }
                    i += neon_bytes;
                }
            }
#endif
            for (; i < copy_len; ++i) {
                dram[(dram_addr + i) ^ S8] = mem[(cart_addr + i) ^ S8];
            }
        }
#endif
    }

    if (zero_len > 0)
    {
        size_t z_addr = dram_addr + copy_len;
#if defined(M64P_BIG_ENDIAN)
        memset(dram + z_addr, 0, zero_len);
#else
        size_t z_head = (4 - (z_addr & 3)) & 3;
        size_t z_body;
        if (z_head > zero_len) z_head = zero_len;
        for (i = 0; i < z_head; ++i) {
            dram[(z_addr + i) ^ S8] = 0;
        }
        z_body = (zero_len - z_head) & ~(size_t)3;
        if (z_body > 0) {
            memset(dram + z_addr + z_head, 0, z_body);
        }
        for (i = z_head + z_body; i < zero_len; ++i) {
            dram[(z_addr + i) ^ S8] = 0;
        }
#endif
    }

    /* invalidate cached code */
    invalidate_r4300_cached_code(cart_rom->r4300, 0x80000000 + dram_addr, length);
    invalidate_r4300_cached_code(cart_rom->r4300, 0xa0000000 + dram_addr, length);

    return (length / 8) + add_random_interrupt_time(cart_rom->r4300);
}

