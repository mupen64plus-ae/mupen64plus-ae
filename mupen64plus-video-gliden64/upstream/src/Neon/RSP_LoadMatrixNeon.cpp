#include <string.h>
#include "RSP.h"
#include "N64.h"
#include "arm_neon.h"
#include "GBI.h"

struct _N64Matrix
{
    s16 integer[4][4];
    u16 fraction[4][4];
};

// 16 s16 integer parts followed by 16 u16 fraction parts, no padding.
static_assert(sizeof(_N64Matrix) == 64, "unexpected _N64Matrix layout");

bool RSP_LoadMatrix( f32 mtx[4][4], u32 address )
{
    // Written to avoid overflowing the addition; address comes from a display
    // list and is not trustworthy.
    if (address > RDRAMSize || RDRAMSize - address < sizeof(_N64Matrix))
        return false;

    // Copy into a local rather than overlaying the struct on RDRAM. Casting
    // u8* to a struct pointer violates strict aliasing, and vld1 on such a
    // pointer would also assume an alignment that an arbitrary display list
    // address does not guarantee. The local is naturally aligned.
    struct _N64Matrix n64Mat;
    memcpy(&n64Mat, RDRAM + address, sizeof(n64Mat));

    // Load 16 s16 integer parts and 16 u16 fraction parts in four 128-bit vectors
    // and swap halfword pairs within each 32-bit word (j ^ 1).
    int16x8_t int01 = vrev32q_s16(vld1q_s16(n64Mat.integer[0]));
    int16x8_t int23 = vrev32q_s16(vld1q_s16(n64Mat.integer[2]));
    uint16x8_t frac01 = vrev32q_u16(vld1q_u16(n64Mat.fraction[0]));
    uint16x8_t frac23 = vrev32q_u16(vld1q_u16(n64Mat.fraction[2]));

    // Widen to 32-bit
    int32x4_t i0 = vmovl_s16(vget_low_s16(int01));
    int32x4_t i2 = vmovl_s16(vget_low_s16(int23));
    uint32x4_t f0 = vmovl_u16(vget_low_u16(frac01));
    uint32x4_t f2 = vmovl_u16(vget_low_u16(frac23));
#ifdef __aarch64__
    int32x4_t i1 = vmovl_high_s16(int01);
    int32x4_t i3 = vmovl_high_s16(int23);
    uint32x4_t f1 = vmovl_high_u16(frac01);
    uint32x4_t f3 = vmovl_high_u16(frac23);

    // Convert integer and fixed-point 0.16 fraction directly to float and add
    float32x4_t r0 = vaddq_f32(vcvtq_f32_s32(i0), vcvtq_n_f32_u32(f0, 16));
    float32x4_t r1 = vaddq_f32(vcvtq_f32_s32(i1), vcvtq_n_f32_u32(f1, 16));
    float32x4_t r2 = vaddq_f32(vcvtq_f32_s32(i2), vcvtq_n_f32_u32(f2, 16));
    float32x4_t r3 = vaddq_f32(vcvtq_f32_s32(i3), vcvtq_n_f32_u32(f3, 16));
#else
    int32x4_t i1 = vmovl_s16(vget_high_s16(int01));
    int32x4_t i3 = vmovl_s16(vget_high_s16(int23));
    uint32x4_t f1 = vmovl_u16(vget_high_u16(frac01));
    uint32x4_t f3 = vmovl_u16(vget_high_u16(frac23));

    const float32_t recip = FIXED2FLOATRECIP16;
    float32x4_t r0 = vmlaq_n_f32(vcvtq_f32_s32(i0), vcvtq_f32_u32(f0), recip);
    float32x4_t r1 = vmlaq_n_f32(vcvtq_f32_s32(i1), vcvtq_f32_u32(f1), recip);
    float32x4_t r2 = vmlaq_n_f32(vcvtq_f32_s32(i2), vcvtq_f32_u32(f2), recip);
    float32x4_t r3 = vmlaq_n_f32(vcvtq_f32_s32(i3), vcvtq_f32_u32(f3), recip);
#endif

    // Store in mtx
    vst1q_f32(mtx[0], r0);
    vst1q_f32(mtx[1], r1);
    vst1q_f32(mtx[2], r2);
    vst1q_f32(mtx[3], r3);

    return true;
}

