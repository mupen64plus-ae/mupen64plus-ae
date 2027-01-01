//****************************************************************
//
// Software rendering into N64 depth buffer
// Idea and N64 depth value format by Orkin
// Polygon rasterization algorithm is taken from FATMAP2 engine by Mats Byggmastar, mri@penti.sit.fi
//
// Created by Gonetz, Dec 2004
//
//****************************************************************

//****************************************************************
//
// Adopted for GLideN64 by Gonetz, Dec 2016
//
//****************************************************************

#include <algorithm>
#include "N64.h"
#include "gDP.h"
#include "FrameBuffer.h"
#include "DepthBuffer.h"
#include "DepthBufferRender.h"

#ifdef __NEON_OPT
#include <arm_neon.h>

static inline uint16x4_t encodeN64Depth4(int32x4_t vz)
{
	const int32x4_t clamped = vmaxq_s32(vz, vdupq_n_s32(0));
	const uint32x4_t idx = vminq_u32(vshrq_n_u32(vreinterpretq_u32_s32(clamped), 13), vdupq_n_u32(0x3FFFF));
	const uint32x4_t inv = vshlq_n_u32(vmvnq_u32(idx), 14);
	const uint32x4_t lz = vclzq_u32(inv);
	const uint32x4_t exp = vminq_u32(lz, vdupq_n_u32(7));
	const uint32x4_t expCap6 = vminq_u32(exp, vdupq_n_u32(6));
	const int32x4_t negShift = vsubq_s32(vreinterpretq_s32_u32(expCap6), vdupq_n_s32(6));
	const uint32x4_t mantissa = vandq_u32(vshlq_u32(idx, negShift), vdupq_n_u32(0x7FF));
	const uint32x4_t encoded = vshlq_n_u32(vorrq_u32(vshlq_n_u32(exp, 11), mantissa), 2);
	return vmovn_u32(encoded);
}
#endif

static vertexi * max_vtx;                   // Max y vertex (ending vertex)
static vertexi * start_vtx, *end_vtx;      // First and last vertex in array
static vertexi * right_vtx, *left_vtx;     // Current right and left vertex

static int right_height, left_height;
static int right_x, right_dxdy, left_x, left_dxdy;
static int left_z, left_dzdy;

__inline int imul16(int x, int y)        // (x * y) >> 16
{
	return (int)((unsigned long long)(((long long)x) * ((long long)y)) >> 16);
}

__inline int imul14(int x, int y)        // (x * y) >> 14
{
	return (int)((unsigned long long)(((long long)x) * ((long long)y)) >> 14);
}

__inline int idiv16(int x, int y)        // (x << 16) / y
{
	return (int)((long long)((((unsigned long long)x) << 16)) / ((long long)y));
}

__inline int iceil(int x)
{
	x += 0xffff;
	return x / 0x10000;
}

__inline int isub(int x, int y) // safe x - y
{
	return (int)((long long)x - (long long)y);
}

__inline int isumm(int x, int y) // safe x + y
{
	return (int)((long long)x + (long long)y);
}

static
void RightSection(void)
{
	// Walk backwards trough the vertex array

	vertexi * v2, *v1 = right_vtx;
	if (right_vtx > start_vtx)
		v2 = right_vtx - 1;
	else
		v2 = end_vtx;         // Wrap to end of array
	right_vtx = v2;

	// v1 = top vertex
	// v2 = bottom vertex

	// Calculate number of scanlines in this section

	right_height = isub(iceil(v2->y), iceil(v1->y));
	if (right_height <= 0)
		return;

	// Guard against possible div overflows

	if (right_height > 1) {
		// OK, no worries, we have a section that is at least
		// one pixel high. Calculate slope as usual.

		int height = isub(v2->y, v1->y);
		right_dxdy = idiv16(isub(v2->x, v1->x), height);
	} else {
		// Height is less or equal to one pixel.
		// Calculate slope = width * 1/height
		// using 18:14 bit precision to avoid overflows.

		int inv_height = (0x10000 << 14) / (isub(v2->y, v1->y));
		right_dxdy = imul14(isub(v2->x, v1->x), inv_height);
	}

	// Prestep initial values

	int prestep = isub((iceil(v1->y) << 16), v1->y);
	right_x = isumm(v1->x,  imul16(prestep, right_dxdy));
}

static
void LeftSection(void)
{
	// Walk forward trough the vertex array

	vertexi * v2, *v1 = left_vtx;
	if (left_vtx < end_vtx)
		v2 = left_vtx + 1;
	else
		v2 = start_vtx;      // Wrap to start of array
	left_vtx = v2;

	// v1 = top vertex
	// v2 = bottom vertex

	// Calculate number of scanlines in this section

	left_height = isub(iceil(v2->y), iceil(v1->y));
	if (left_height <= 0)
		return;

	// Guard against possible div overflows

	if (left_height > 1) {
		// OK, no worries, we have a section that is at least
		// one pixel high. Calculate slope as usual.

		int height = isub(v2->y, v1->y);
		left_dxdy = idiv16(isub(v2->x, v1->x), height);
		left_dzdy = idiv16(isub(v2->z, v1->z), height);
	} else {
		// Height is less or equal to one pixel.
		// Calculate slope = width * 1/height
		// using 18:14 bit precision to avoid overflows.

		int inv_height = (0x10000 << 14) / isub(v2->y, v1->y);
		left_dxdy = imul14(isub(v2->x, v1->x), inv_height);
		left_dzdy = imul14(isub(v2->z, v1->z), inv_height);
	}

	// Prestep initial values

	int prestep = (iceil(v1->y) << 16) - v1->y;
	left_x = isumm(v1->x, imul16(prestep, left_dxdy));
	left_z = isumm(v1->z, imul16(prestep, left_dzdy));
}


void Rasterize(vertexi * vtx, int vertices, int dzdx)
{
	start_vtx = vtx;        // First vertex in array

	// Search trough the vtx array to find min y, max y
	// and the location of these structures.

	vertexi * min_vtx = vtx;
	max_vtx = vtx;

	int min_y = vtx->y;
	int max_y = vtx->y;

	vtx++;

	for (int n = 1; n < vertices; n++) {
		if (vtx->y < min_y) {
			min_y = vtx->y;
			min_vtx = vtx;
		} else if (vtx->y > max_y) {
			max_y = vtx->y;
			max_vtx = vtx;
		}
		vtx++;
	}

	// OK, now we know where in the array we should start and
	// where to end while scanning the edges of the polygon

	left_vtx = min_vtx;    // Left side starting vertex
	right_vtx = min_vtx;    // Right side starting vertex
	end_vtx = vtx - 1;      // Last vertex in array

	// Search for the first usable right section

	do {
		if (right_vtx == max_vtx)
			return;
		RightSection();
	} while (right_height <= 0);

	// Search for the first usable left section

	do {
		if (left_vtx == max_vtx)
			return;
		LeftSection();
	} while (left_height <= 0);

	u16 * destptr = (u16*)(RDRAM + gDP.depthImageAddress);
	int y1 = iceil(min_y);
	if (y1 >= (int)gDP.scissor.lry)
		return;

	const u16 * const zLUT = depthBufferList().getZLUT();
	// On real N64 RDP hardware, SET_DEPTH_IMAGE has no width register; row
	// stride is always the active color image width.
	const s32 depthBufferWidth = static_cast<s32>(gDP.colorImage.width != 0 ?
		gDP.colorImage.width : depthBufferList().getCurrent()->m_width);
	if (depthBufferWidth <= 0)
		return;
	const s32 maxX = std::min(static_cast<s32>(gDP.scissor.lrx), depthBufferWidth);

	for (;;) {
		int x1 = iceil(left_x);
		if (x1 < (int)gDP.scissor.ulx)
			x1 = (int)gDP.scissor.ulx;
		int width = iceil(right_x) - x1;
		if (x1 + width > maxX)
			width = maxX - x1;

		if (width > 0 && y1 >= (int)gDP.scissor.uly) {
			if (gDP.depthImageAddress + static_cast<u32>((y1 + 1) * depthBufferWidth) * 2u > RDRAMSize + 1u)
				return;

			// Prestep initial z

			int prestep = isub((int)((unsigned int)x1 << 16), left_x);
			int z = isumm(left_z, imul16(prestep, dzdx));

			int shift = x1 + y1*depthBufferWidth;
			int x = 0;
#ifdef __NEON_OPT
			if (width >= 4) {
				if ((shift & 1) != 0) {
					int trueZ = z / 8192;
					if (trueZ < 0)
						trueZ = 0;
					u16 encodedZ = zLUT[trueZ];
					int idx = shift ^ 1;
					if (encodedZ < destptr[idx])
						destptr[idx] = encodedZ;
					z = isumm(z, dzdx);
					x = 1;
				}

				const u32 udz = static_cast<u32>(dzdx);
				u32 uz = static_cast<u32>(z);
				const u32 zInit[4] = { uz, uz + udz, uz + udz * 2u, uz + udz * 3u };
				uint32x4_t vz0 = vld1q_u32(zInit);
				const uint32x4_t vStep4 = vdupq_n_u32(udz * 4u);
				const uint32x4_t vStep8 = vdupq_n_u32(udz * 8u);

				if (x + 8 <= width) {
					uint32x4_t vz1 = vaddq_u32(vz0, vStep4);
					for (; x + 8 <= width; x += 8) {
						uint16x4_t e0 = encodeN64Depth4(vreinterpretq_s32_u32(vz0));
						uint16x4_t e1 = encodeN64Depth4(vreinterpretq_s32_u32(vz1));
						uint16x8_t encSwap = vrev32q_u16(vcombine_u16(e0, e1));
						u16 * dst = destptr + shift + x;
						vst1q_u16(dst, vminq_u16(encSwap, vld1q_u16(dst)));
						vz0 = vaddq_u32(vz0, vStep8);
						vz1 = vaddq_u32(vz1, vStep8);
					}
				}
				for (; x + 4 <= width; x += 4) {
					uint16x4_t encSwap = vrev32_u16(encodeN64Depth4(vreinterpretq_s32_u32(vz0)));
					u16 * dst = destptr + shift + x;
					vst1_u16(dst, vmin_u16(encSwap, vld1_u16(dst)));
					vz0 = vaddq_u32(vz0, vStep4);
				}
				z = static_cast<int>(vgetq_lane_u32(vz0, 0));
			}
#endif
			//draw to depth buffer
			for (; x < width; x++)	{
				int trueZ = z / 8192;
				if (trueZ < 0)
					trueZ = 0;
				u16 encodedZ = zLUT[trueZ];
				int idx = (shift + x) ^ 1;
				if (encodedZ < destptr[idx])
					destptr[idx] = encodedZ;
				z = isumm(z, dzdx);
			}
		}

		//destptr += rdp.zi_width;
		y1++;
		if (y1 >= (int)gDP.scissor.lry)
			return;

		// Scan the right side

		if (--right_height <= 0) {               // End of this section?
			do {
				if (right_vtx == max_vtx)
					return;
				RightSection();
			} while (right_height <= 0);
		} else
			right_x += right_dxdy;

		// Scan the left side

		if (--left_height <= 0) {                // End of this section?
			do {
				if (left_vtx == max_vtx)
					return;
				LeftSection();
			} while (left_height <= 0);
		} else {
			left_x = isumm(left_x, left_dxdy);
			left_z = isumm(left_z, left_dzdy);
		}
	}
}
