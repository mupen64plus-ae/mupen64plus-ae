#include <stdio.h>
#include <math.h>
#include <algorithm>
#include <assert.h>
#include "N64.h"
#include "GLideN64.h"
#include "Types.h"
#include "RSP.h"
#include "GBI.h"
#include "gSP.h"
#include "gDP.h"
#include "3DMath.h"
#include "CRC.h"
#include <string.h>
#include "convert.h"
#include "uCodes/S2DEX.h"
#include "VI.h"
#include "FrameBuffer.h"
#include "DepthBuffer.h"
#include "Config.h"
#include "Log.h"
#include "DisplayWindow.h"
#include <arm_neon.h>

using namespace std;

void gSPTransformVertex4NEON(u32 v, SPVertex * spVtx, float mtx[4][4])
{
    SPVertex & vtx0 = spVtx[v];
    SPVertex & vtx1 = spVtx[v + 1];
    SPVertex & vtx2 = spVtx[v + 2];
    SPVertex & vtx3 = spVtx[v + 3];

    // Load vtx
    float32x4_t v0 = vld1q_f32(&vtx0.x);
    float32x4_t v1 = vld1q_f32(&vtx1.x);
    float32x4_t v2 = vld1q_f32(&vtx2.x);
    float32x4_t v3 = vld1q_f32(&vtx3.x);

    // Load mtx
    float32x4_t m0 = vld1q_f32(mtx[0]);
    float32x4_t m1 = vld1q_f32(mtx[1]);
    float32x4_t m2 = vld1q_f32(mtx[2]);
    float32x4_t m3 = vld1q_f32(mtx[3]);

    float32x4_t out0, out1, out2, out3;

#ifdef __aarch64__
    out0 = vfmaq_laneq_f32(m3, m0, v0, 0);
    out1 = vfmaq_laneq_f32(m3, m0, v1, 0);
    out2 = vfmaq_laneq_f32(m3, m0, v2, 0);
    out3 = vfmaq_laneq_f32(m3, m0, v3, 0);

    out0 = vfmaq_laneq_f32(out0, m1, v0, 1);
    out1 = vfmaq_laneq_f32(out1, m1, v1, 1);
    out2 = vfmaq_laneq_f32(out2, m1, v2, 1);
    out3 = vfmaq_laneq_f32(out3, m1, v3, 1);

    out0 = vfmaq_laneq_f32(out0, m2, v0, 2);
    out1 = vfmaq_laneq_f32(out1, m2, v1, 2);
    out2 = vfmaq_laneq_f32(out2, m2, v2, 2);
    out3 = vfmaq_laneq_f32(out3, m2, v3, 2);
#else
    out0 = vmlaq_lane_f32(m3, m0, vget_low_f32(v0), 0);
    out1 = vmlaq_lane_f32(m3, m0, vget_low_f32(v1), 0);
    out2 = vmlaq_lane_f32(m3, m0, vget_low_f32(v2), 0);
    out3 = vmlaq_lane_f32(m3, m0, vget_low_f32(v3), 0);

    out0 = vmlaq_lane_f32(out0, m1, vget_low_f32(v0), 1);
    out1 = vmlaq_lane_f32(out1, m1, vget_low_f32(v1), 1);
    out2 = vmlaq_lane_f32(out2, m1, vget_low_f32(v2), 1);
    out3 = vmlaq_lane_f32(out3, m1, vget_low_f32(v3), 1);

    out0 = vmlaq_lane_f32(out0, m2, vget_high_f32(v0), 0);
    out1 = vmlaq_lane_f32(out1, m2, vget_high_f32(v1), 0);
    out2 = vmlaq_lane_f32(out2, m2, vget_high_f32(v2), 0);
    out3 = vmlaq_lane_f32(out3, m2, vget_high_f32(v3), 0);
#endif

    // Store vtx data
    vst1q_f32(&vtx0.x, out0);
    vst1q_f32(&vtx1.x, out1);
    vst1q_f32(&vtx2.x, out2);
    vst1q_f32(&vtx3.x, out3);
}

void gSPBillboardVertex4NEON(u32 v, SPVertex * spVtx)
{
    SPVertex & vtx = spVtx[0];
    SPVertex & vtx0 = spVtx[v];
    SPVertex & vtx1 = spVtx[v + 1];
    SPVertex & vtx2 = spVtx[v + 2];
    SPVertex & vtx3 = spVtx[v + 3];

    // Load vtx[0]
    float32x4_t _vtx = vld1q_f32(&vtx.x);

    // Load vtx v, v+1, v+2, v+3
    float32x4_t _vtx0 = vld1q_f32(&vtx0.x);
    float32x4_t _vtx1 = vld1q_f32(&vtx1.x);
    float32x4_t _vtx2 = vld1q_f32(&vtx2.x);
    float32x4_t _vtx3 = vld1q_f32(&vtx3.x);

    // Add vtx[0] with vtx[n]..[n+3] quad registers
    _vtx0 = vaddq_f32(_vtx0, _vtx);
    _vtx1 = vaddq_f32(_vtx1, _vtx);
    _vtx2 = vaddq_f32(_vtx2, _vtx);
    _vtx3 = vaddq_f32(_vtx3, _vtx);

    // Store quad registers
    vst1q_f32(&vtx0.x, _vtx0);
    vst1q_f32(&vtx1.x, _vtx1);
    vst1q_f32(&vtx2.x, _vtx2);
    vst1q_f32(&vtx3.x, _vtx3);
}

void gSPTransformVector_NEON(float vtx[4], float mtx[4][4])
{
    // Load vtx
    float32x4_t _vtx = vld1q_f32(vtx);

    // Load mtx
    float32x4_t _mtx0 = vld1q_f32(mtx[0]);
    float32x4_t _mtx1 = vld1q_f32(mtx[1]);
    float32x4_t _mtx2 = vld1q_f32(mtx[2]);
    float32x4_t _mtx3 = vld1q_f32(mtx[3]);

    // Multiply and add
#ifdef __aarch64__
    _mtx0 = vfmaq_laneq_f32(_mtx3, _mtx0, _vtx, 0);
    _mtx0 = vfmaq_laneq_f32(_mtx0, _mtx1, _vtx, 1);
    _mtx0 = vfmaq_laneq_f32(_mtx0, _mtx2, _vtx, 2);
#else
    _mtx0 = vmlaq_lane_f32(_mtx3, _mtx0, vget_low_f32(_vtx), 0);
    _mtx0 = vmlaq_lane_f32(_mtx0, _mtx1, vget_low_f32(_vtx), 1);
    _mtx0 = vmlaq_lane_f32(_mtx0, _mtx2, vget_high_f32(_vtx), 0);
#endif

    // Store vtx
    vst1q_f32(vtx, _mtx0);
}

void gSPInverseTransformVector_NEON(float vec[3], float mtx[4][4])
{
    float32x4x4_t _mtx = vld4q_f32(mtx[0]);                         // load 4x4 mtx interleaved

    _mtx.val[0] = vmulq_n_f32(_mtx.val[0], vec[0]);
    _mtx.val[0] = vmlaq_n_f32(_mtx.val[0], _mtx.val[1], vec[1]);
    _mtx.val[0] = vmlaq_n_f32(_mtx.val[0], _mtx.val[2], vec[2]);

    vec[0] = vgetq_lane_f32(_mtx.val[0], 0);
    vec[1] = vgetq_lane_f32(_mtx.val[0], 1);
    vec[2] = vgetq_lane_f32(_mtx.val[0], 2);
}

void gSPLightVertex_NEON(u32 vnum, u32 v, SPVertex * spVtx)
{
	if (!isHWLightingAllowed()) {
		const u32 numLights = gSP.numLights;
		if (vnum == 4) {
			// Load 4 normals and transpose 4x3 into SOA (nx[0..3], ny[0..3], nz[0..3])
			const float32x4_t n0 = vld1q_f32(&spVtx[v + 0].nx);
			const float32x4_t n1 = vld1q_f32(&spVtx[v + 1].nx);
			const float32x4_t n2 = vld1q_f32(&spVtx[v + 2].nx);
			const float32x4_t n3 = vld1q_f32(&spVtx[v + 3].nx);

			const float32x4x2_t t01 = vtrnq_f32(n0, n1);
			const float32x4x2_t t23 = vtrnq_f32(n2, n3);
			const float32x4_t vnx = vcombine_f32(vget_low_f32(t01.val[0]), vget_low_f32(t23.val[0]));
			const float32x4_t vny = vcombine_f32(vget_low_f32(t01.val[1]), vget_low_f32(t23.val[1]));
			const float32x4_t vnz = vcombine_f32(vget_high_f32(t01.val[0]), vget_high_f32(t23.val[0]));

			const bool evenStart = (v & 1) == 0;
			const float * ambEven = evenStart ? gSP.lights.rgb[numLights] : gSP.lights.rgb2[numLights];
			const float * ambOdd  = evenStart ? gSP.lights.rgb2[numLights] : gSP.lights.rgb[numLights];

			const float ar[4] = { ambEven[R], ambOdd[R], ambEven[R], ambOdd[R] };
			const float ag[4] = { ambEven[G], ambOdd[G], ambEven[G], ambOdd[G] };
			const float ab[4] = { ambEven[B], ambOdd[B], ambEven[B], ambOdd[B] };
			float32x4_t vr = vld1q_f32(ar);
			float32x4_t vg = vld1q_f32(ag);
			float32x4_t vb = vld1q_f32(ab);

			const float32x4_t vZero = vdupq_n_f32(0.0f);
			const float32x4_t vOne = vdupq_n_f32(1.0f);

			for (u32 i = 0; i < numLights; ++i) {
				const float * lxyz = gSP.lights.i_xyz[i];
				float32x4_t dot = vmulq_n_f32(vnx, lxyz[0]);
#ifdef __aarch64__
				dot = vfmaq_n_f32(dot, vny, lxyz[1]);
				dot = vfmaq_n_f32(dot, vnz, lxyz[2]);
#else
				dot = vmlaq_n_f32(dot, vny, lxyz[1]);
				dot = vmlaq_n_f32(dot, vnz, lxyz[2]);
#endif
				dot = vmaxq_f32(dot, vZero);

				const float * lEven = evenStart ? gSP.lights.rgb[i] : gSP.lights.rgb2[i];
				const float * lOdd  = evenStart ? gSP.lights.rgb2[i] : gSP.lights.rgb[i];
				const float lr[4] = { lEven[R], lOdd[R], lEven[R], lOdd[R] };
				const float lg[4] = { lEven[G], lOdd[G], lEven[G], lOdd[G] };
				const float lb[4] = { lEven[B], lOdd[B], lEven[B], lOdd[B] };
#ifdef __aarch64__
				vr = vfmaq_f32(vr, vld1q_f32(lr), dot);
				vg = vfmaq_f32(vg, vld1q_f32(lg), dot);
				vb = vfmaq_f32(vb, vld1q_f32(lb), dot);
#else
				vr = vmlaq_f32(vr, vld1q_f32(lr), dot);
				vg = vmlaq_f32(vg, vld1q_f32(lg), dot);
				vb = vmlaq_f32(vb, vld1q_f32(lb), dot);
#endif
			}

			vr = vminq_f32(vr, vOne);
			vg = vminq_f32(vg, vOne);
			vb = vminq_f32(vb, vOne);

			spVtx[v + 0].r = vgetq_lane_f32(vr, 0);
			spVtx[v + 0].g = vgetq_lane_f32(vg, 0);
			spVtx[v + 0].b = vgetq_lane_f32(vb, 0);
			spVtx[v + 0].HWLight = 0;

			spVtx[v + 1].r = vgetq_lane_f32(vr, 1);
			spVtx[v + 1].g = vgetq_lane_f32(vg, 1);
			spVtx[v + 1].b = vgetq_lane_f32(vb, 1);
			spVtx[v + 1].HWLight = 0;

			spVtx[v + 2].r = vgetq_lane_f32(vr, 2);
			spVtx[v + 2].g = vgetq_lane_f32(vg, 2);
			spVtx[v + 2].b = vgetq_lane_f32(vb, 2);
			spVtx[v + 2].HWLight = 0;

			spVtx[v + 3].r = vgetq_lane_f32(vr, 3);
			spVtx[v + 3].g = vgetq_lane_f32(vg, 3);
			spVtx[v + 3].b = vgetq_lane_f32(vb, 3);
			spVtx[v + 3].HWLight = 0;
			return;
		}

		for (u32 j = 0; j < vnum; ++j) {
			SPVertex & vtx = spVtx[v + j];
			const bool useFirstColor = ((v + j) & 1) == 0;
			const float * pColor = useFirstColor ? gSP.lights.rgb[numLights] : gSP.lights.rgb2[numLights];
			vtx.r = pColor[R];
			vtx.g = pColor[G];
			vtx.b = pColor[B];
			vtx.HWLight = 0;

			for (u32 i = 0; i < numLights; ++i) {
				const f32 intensity = DotProduct(&vtx.nx, gSP.lights.i_xyz[i]);
				if (intensity > 0.0f) {
					const float * lColor = useFirstColor ? gSP.lights.rgb[i] : gSP.lights.rgb2[i];
					vtx.r += lColor[R] * intensity;
					vtx.g += lColor[G] * intensity;
					vtx.b += lColor[B] * intensity;
				}
			}
			vtx.r = min(1.0f, vtx.r);
			vtx.g = min(1.0f, vtx.g);
			vtx.b = min(1.0f, vtx.b);
		}
	} else {
		for (u32 j = 0; j < vnum; ++j) {
			SPVertex & vtx = spVtx[v + j];
			TransformVectorNormalize(&vtx.r, gSP.matrix.modelView[gSP.matrix.modelViewi]);
			vtx.HWLight = gSP.numLights;
		}
	}
}
