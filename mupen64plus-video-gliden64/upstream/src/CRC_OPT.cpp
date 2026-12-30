#include "CRC.h"
#define XXH_INLINE_ALL
#include "xxHash/xxhash.h"
#if defined(__ARM_NEON) || defined(__aarch64__)
#include <arm_neon.h>
#endif

#define CRC32_POLYNOMIAL     0x04C11DB7

unsigned int CRCTable[ 256 ];

static
u32 Reflect( u32 ref, char ch )
{
	 u32 value = 0;

	 // Swap bit 0 for bit 7
	 // bit 1 for bit 6, etc.
	 for (u32 i = 1; i < (ch + 1); ++i) {
		  if(ref & 1)
			value |= 1U << (ch - i);
		  ref >>= 1;
	 }
	 return value;
}

void CRC_Init()
{
	u32 crc;

	for (u32 i = 0; i < 256; ++i) {
		crc = Reflect( i, 8 ) << 24;
		for (u32 j = 0; j < 8; ++j)
			crc = (crc << 1) ^ (crc & (1 << 31) ? CRC32_POLYNOMIAL : 0);

		CRCTable[i] = Reflect( crc, 32 );
	}
}

u32 CRC_Calculate_Strict( u32 crc, const void * buffer, u32 count )
{
	u8 *p;
	u32 orig = crc;

	p = (u8*) buffer;
	while (count--)
		crc = (crc >> 8) ^ CRCTable[(crc & 0xFF) ^ *p++];

	return crc ^ orig;
}

u64 CRC_Calculate( u64 crc, const void * buffer, u32 count )
{
	return XXH3_64bits_withSeed(buffer, count, crc);
}

u64 CRC_CalculatePalette( u64 crc, const void * buffer, u32 count )
{
	const u16 *p16 = reinterpret_cast<const u16*>(buffer);
	alignas(16) u16 buf[64];
	while (count > 0) {
		const u32 chunk = count < 64u ? count : 64u;
		u32 i = 0;
#if defined(__ARM_NEON) || defined(__aarch64__)
		for (; i + 4 <= chunk; i += 4) {
			vst1_u16(buf + i, vld4_u16(p16).val[0]);
			p16 += 16;
		}
#endif
		for (; i < chunk; ++i) {
			buf[i] = *p16;
			p16 += 4;
		}
		crc = XXH3_64bits_withSeed(buf, chunk * sizeof(u16), crc);
		count -= chunk;
	}
	return crc;
}
