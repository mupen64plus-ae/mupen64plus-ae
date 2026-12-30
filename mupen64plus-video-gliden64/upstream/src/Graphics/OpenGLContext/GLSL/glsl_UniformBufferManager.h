#pragma once
#include <cstddef>
#include <Types.h>
#include <Combiner.h>
#include <Graphics/OpenGLContext/GLFunctions.h>
#include <Graphics/OpenGLContext/opengl_GLInfo.h>
#include "glsl_CombinerInputs.h"

namespace glsl {

// std140 uniform block shared by all combiner fragment shaders (GLES 3.0+ / GL 3.1+).
struct alignas(16) CombinerFragData {
	// 6 x vec4 (96 bytes)
	f32 uFogColor[4];
	f32 uCenterColor[4];
	f32 uScaleColor[4];
	f32 uBlendColor[4];
	f32 uEnvColor[4];
	f32 uPrimColor[4];

	// 2 x ivec4 (32 bytes)
	s32 uBlendMux1[4];
	s32 uBlendMux2[4];

	// 5 x vec2/ivec2 (40 bytes)
	f32 uScreenScale[2];
	f32 uDepthScale[2];
	s32 uFbMonochrome[2];
	s32 uFbFixedAlpha[2];
	s32 uMSTexEnabled[2];

	// Scalars (104 bytes -> total 272 bytes)
	f32 uPrimDepth;
	f32 uDeltaZ;
	f32 uPrimLod;
	f32 uK4;
	f32 uK5;
	f32 uAlphaTestValue;
	f32 uNoiseSeed;
	s32 uAlphaCompareMode;
	s32 uAlphaDitherMode;
	s32 uColorDitherMode;
	s32 uEnableAlphaTest;
	s32 uCvgXAlpha;
	s32 uAlphaCvgSel;
	s32 uScreenSpaceTriangle;
	s32 uCvgDest;
	s32 uBlendAlphaMode;
	s32 uForceBlendCycle1;
	s32 uForceBlendCycle2;
	s32 uDepthSource;
	s32 uRenderTarget;
	s32 uEnableDepth;
	s32 uEnableDepthCompare;
	s32 uEnableDepthUpdate;
	s32 uDepthMode;
	s32 _pad0;
	s32 _pad1;
};

static_assert(offsetof(CombinerFragData, uFogColor) == 0, "std140 mismatch");
static_assert(offsetof(CombinerFragData, uCenterColor) == 16, "std140 mismatch");
static_assert(offsetof(CombinerFragData, uScaleColor) == 32, "std140 mismatch");
static_assert(offsetof(CombinerFragData, uBlendColor) == 48, "std140 mismatch");
static_assert(offsetof(CombinerFragData, uEnvColor) == 64, "std140 mismatch");
static_assert(offsetof(CombinerFragData, uPrimColor) == 80, "std140 mismatch");
static_assert(offsetof(CombinerFragData, uBlendMux1) == 96, "std140 mismatch");
static_assert(offsetof(CombinerFragData, uBlendMux2) == 112, "std140 mismatch");
static_assert(offsetof(CombinerFragData, uScreenScale) == 128, "std140 mismatch");
static_assert(offsetof(CombinerFragData, uDepthScale) == 136, "std140 mismatch");
static_assert(offsetof(CombinerFragData, uFbMonochrome) == 144, "std140 mismatch");
static_assert(offsetof(CombinerFragData, uFbFixedAlpha) == 152, "std140 mismatch");
static_assert(offsetof(CombinerFragData, uMSTexEnabled) == 160, "std140 mismatch");
static_assert(offsetof(CombinerFragData, uPrimDepth) == 168, "std140 mismatch");
static_assert(offsetof(CombinerFragData, uDeltaZ) == 172, "std140 mismatch");
static_assert(offsetof(CombinerFragData, uPrimLod) == 176, "std140 mismatch");
static_assert(offsetof(CombinerFragData, uK4) == 180, "std140 mismatch");
static_assert(offsetof(CombinerFragData, uK5) == 184, "std140 mismatch");
static_assert(offsetof(CombinerFragData, uAlphaTestValue) == 188, "std140 mismatch");
static_assert(offsetof(CombinerFragData, uNoiseSeed) == 192, "std140 mismatch");
static_assert(offsetof(CombinerFragData, uAlphaCompareMode) == 196, "std140 mismatch");
static_assert(offsetof(CombinerFragData, uAlphaDitherMode) == 200, "std140 mismatch");
static_assert(offsetof(CombinerFragData, uColorDitherMode) == 204, "std140 mismatch");
static_assert(offsetof(CombinerFragData, uEnableAlphaTest) == 208, "std140 mismatch");
static_assert(offsetof(CombinerFragData, uCvgXAlpha) == 212, "std140 mismatch");
static_assert(offsetof(CombinerFragData, uAlphaCvgSel) == 216, "std140 mismatch");
static_assert(offsetof(CombinerFragData, uScreenSpaceTriangle) == 220, "std140 mismatch");
static_assert(offsetof(CombinerFragData, uCvgDest) == 224, "std140 mismatch");
static_assert(offsetof(CombinerFragData, uBlendAlphaMode) == 228, "std140 mismatch");
static_assert(offsetof(CombinerFragData, uForceBlendCycle1) == 232, "std140 mismatch");
static_assert(offsetof(CombinerFragData, uForceBlendCycle2) == 236, "std140 mismatch");
static_assert(offsetof(CombinerFragData, uDepthSource) == 240, "std140 mismatch");
static_assert(offsetof(CombinerFragData, uRenderTarget) == 244, "std140 mismatch");
static_assert(offsetof(CombinerFragData, uEnableDepth) == 248, "std140 mismatch");
static_assert(offsetof(CombinerFragData, uEnableDepthCompare) == 252, "std140 mismatch");
static_assert(offsetof(CombinerFragData, uEnableDepthUpdate) == 256, "std140 mismatch");
static_assert(offsetof(CombinerFragData, uDepthMode) == 260, "std140 mismatch");
static_assert(sizeof(CombinerFragData) == 272, "std140 size mismatch");

// std140 uniform block shared by all combiner vertex shaders (GLES 3.0+ / GL 3.1+).
struct alignas(16) CombinerVertData {
	f32 uRectColor[4];
	f32 uFogScale[2];
	f32 uVTrans[2];
	f32 uVScale[2];
	f32 uAdjustTrans[2];
	f32 uAdjustScale[2];
	f32 uScreenCoordsScale[2];
	s32 uTexturePersp;
	s32 _pad0;
	s32 _pad1;
	s32 _pad2;
};

static_assert(offsetof(CombinerVertData, uRectColor) == 0, "std140 mismatch");
static_assert(offsetof(CombinerVertData, uFogScale) == 16, "std140 mismatch");
static_assert(offsetof(CombinerVertData, uVTrans) == 24, "std140 mismatch");
static_assert(offsetof(CombinerVertData, uVScale) == 32, "std140 mismatch");
static_assert(offsetof(CombinerVertData, uAdjustTrans) == 40, "std140 mismatch");
static_assert(offsetof(CombinerVertData, uAdjustScale) == 48, "std140 mismatch");
static_assert(offsetof(CombinerVertData, uScreenCoordsScale) == 56, "std140 mismatch");
static_assert(offsetof(CombinerVertData, uTexturePersp) == 64, "std140 mismatch");
static_assert(sizeof(CombinerVertData) == 80, "std140 size mismatch");

class CombinerUBOManager {
public:
	static constexpr GLuint kFragBinding = 0;
	static constexpr GLuint kVertBinding = 1;

	explicit CombinerUBOManager(const opengl::GLInfo & _glInfo);
	~CombinerUBOManager();

	CombinerUBOManager(const CombinerUBOManager &) = delete;
	CombinerUBOManager & operator=(const CombinerUBOManager &) = delete;

	void update(const CombinerKey & _key, const CombinerInputs & _inputs);

	static void bindProgramBlocks(GLuint _program);
	static const char * getFragBlockGLSL();
	static const char * getVertBlockGLSL();

private:
	static constexpr u32 kNumRegions = 3;
	static constexpr u32 kSlotsPerRegion = 1024;
	static constexpr u32 kTotalSlots = kNumRegions * kSlotsPerRegion;

	struct RingUBO {
		GLuint handle = 0;
		GLuint binding = 0;
		u32 dataSize = 0;
		u32 stride = 0;
		u32 totalSize = 0;
		u32 currentSlot = 0;
		u32 currentRegion = 0;
		bool persistent = false;
		GLubyte * mappedPtr = nullptr;
		GLsync regionFence[kNumRegions] = {};
	};

	void _initRing(RingUBO & _ring, GLuint _binding, u32 _dataSize);
	void _destroyRing(RingUBO & _ring);
	void _uploadRing(RingUBO & _ring, const void * _data);
	void _bindGeneric(GLuint _handle);

	const opengl::GLInfo & m_glInfo;
	bool m_useFenceSync = false;
	GLuint m_boundGeneric = 0;

	RingUBO m_fragRing;
	RingUBO m_vertRing;

	CombinerFragData m_lastFrag = {};
	CombinerVertData m_lastVert = {};
	bool m_fragUploaded = false;
	bool m_vertUploaded = false;
};

}
