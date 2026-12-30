/* * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * * *
 *   Mupen64plus - sram.c                                                  *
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

#include "sram.h"

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "backends/api/storage_backend.h"
#include "device/memory/memory.h"
#include "device/rdram/rdram.h"

#define SRAM_ADDR_MASK UINT32_C(0x0000ffff)

void format_sram(uint8_t* mem)
{
    memset(mem, 0xff, SRAM_SIZE);
}

void init_sram(struct sram* sram,
               void* storage, const struct storage_backend_interface* istorage, struct rdram* rdram)
{
    sram->storage = storage;
    sram->istorage = istorage;
    sram->rdram = rdram;
}

static void sram_dma_copy(uint8_t* dst, uint32_t dst_addr, const uint8_t* src, uint32_t src_addr, size_t len)
{
#if defined(M64P_BIG_ENDIAN)
    memcpy(dst + dst_addr, src + src_addr, len);
#else
    size_t i;
    if ((dst_addr & 3) == (src_addr & 3)) {
        size_t head = (4 - (dst_addr & 3)) & 3;
        size_t body;
        if (head > len) head = len;
        for (i = 0; i < head; ++i) {
            dst[(dst_addr + i) ^ S8] = src[(src_addr + i) ^ S8];
        }
        body = (len - head) & ~(size_t)3;
        if (body > 0) {
            memcpy(dst + dst_addr + head, src + src_addr + head, body);
        }
        for (i = head + body; i < len; ++i) {
            dst[(dst_addr + i) ^ S8] = src[(src_addr + i) ^ S8];
        }
    } else {
        for (i = 0; i < len; ++i) {
            dst[(dst_addr + i) ^ S8] = src[(src_addr + i) ^ S8];
        }
    }
#endif
}

unsigned int sram_dma_read(void* opaque, const uint8_t* dram, uint32_t dram_addr, uint32_t cart_addr, uint32_t length)
{
    struct sram* sram = (struct sram*)opaque;
    uint8_t* mem = sram->istorage->data(sram->storage);
    size_t dram_size = sram->rdram->dram_size;
    size_t copy_len = 0;

    cart_addr &= SRAM_ADDR_MASK;

    if (cart_addr < SRAM_SIZE && dram_addr < dram_size) {
        size_t sram_avail = SRAM_SIZE - cart_addr;
        size_t dram_avail = dram_size - dram_addr;
        copy_len = length;
        if (copy_len > sram_avail) copy_len = sram_avail;
        if (copy_len > dram_avail) copy_len = dram_avail;
    }

    if (copy_len > 0) {
        sram_dma_copy(mem, cart_addr, dram, dram_addr, copy_len);
        sram->istorage->save(sram->storage, cart_addr, copy_len);
    }

    return /* length / 8 */0x1000;
}

unsigned int sram_dma_write(void* opaque, uint8_t* dram, uint32_t dram_addr, uint32_t cart_addr, uint32_t length)
{
    struct sram* sram = (struct sram*)opaque;
    const uint8_t* mem = sram->istorage->data(sram->storage);
    size_t dram_size = sram->rdram->dram_size;
    size_t copy_len = 0;

    cart_addr &= SRAM_ADDR_MASK;

    if (cart_addr < SRAM_SIZE && dram_addr < dram_size) {
        size_t sram_avail = SRAM_SIZE - cart_addr;
        size_t dram_avail = dram_size - dram_addr;
        copy_len = length;
        if (copy_len > sram_avail) copy_len = sram_avail;
        if (copy_len > dram_avail) copy_len = dram_avail;
    }

    if (copy_len > 0) {
        sram_dma_copy(dram, dram_addr, mem, cart_addr, copy_len);
    }

    return /* length / 8 */0x1000;
}

void read_sram(void* opaque, uint32_t address, uint32_t* value)
{
    struct sram* sram = (struct sram*)opaque;
    const uint8_t* mem = sram->istorage->data(sram->storage);

    address &= SRAM_ADDR_MASK;

    if (address + sizeof(uint32_t) <= SRAM_SIZE) {
        *value = *(uint32_t*)(mem + address);
    } else {
        *value = 0;
    }
}

void write_sram(void* opaque, uint32_t address, uint32_t value, uint32_t mask)
{
    struct sram* sram = (struct sram*)opaque;
    uint8_t* mem = sram->istorage->data(sram->storage);

    address &= SRAM_ADDR_MASK;

    if (address + sizeof(uint32_t) <= SRAM_SIZE) {
        masked_write((uint32_t*)(mem + address), value, mask);
        sram->istorage->save(sram->storage, address, sizeof(value));
    }
}
