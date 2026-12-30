#include "glsl_UniformBufferManager.h"

#include <algorithm>
#include <cstring>
#include <Config.h>
#include <Log.h>
#include <Graphics/Context.h>
#include <Graphics/Parameters.h>
#include <Textures.h>
#include <FrameBuffer.h>
#include <DisplayWindow.h>
#include <RSP.h>
#include <VI.h>
#include <gDP.h>
#include <gSP.h>
#include <GBI.h>

namespace glsl {

namespace {

u32 alignUp(u32 _size, u32 _align)
{
	if (_align <= 1)
		return _size;
	return ((_size + _align - 1u) / _align) * _align;
}

} // namespace

const char * CombinerUBOManager::getFragBlockGLSL()
{
	return
		"layout(std140) uniform CombinerFragBlock {	\n"
		"  lowp vec4 uFogColor;						\n"
		"  lowp vec4 uCenterColor;					\n"
		"  lowp vec4 uScaleColor;					\n"
		"  lowp vec4 uBlendColor;					\n"
		"  lowp vec4 uEnvColor;						\n"
		"  lowp vec4 uPrimColor;					\n"
		"  lowp ivec4 uBlendMux1;					\n"
		"  lowp ivec4 uBlendMux2;					\n"
		"  mediump vec2 uScreenScale;				\n"
		"  mediump vec2 uDepthScale;				\n"
		"  lowp ivec2 uFbMonochrome;				\n"
		"  lowp ivec2 uFbFixedAlpha;				\n"
		"  lowp ivec2 uMSTexEnabled;				\n"
		"  highp float uPrimDepth;					\n"
		"  mediump float uDeltaZ;					\n"
		"  lowp float uPrimLod;						\n"
		"  lowp float uK4;							\n"
		"  lowp float uK5;							\n"
		"  lowp float uAlphaTestValue;				\n"
		"  mediump float uNoiseSeed;				\n"
		"  lowp int uAlphaCompareMode;				\n"
		"  lowp int uAlphaDitherMode;				\n"
		"  lowp int uColorDitherMode;				\n"
		"  lowp int uEnableAlphaTest;				\n"
		"  lowp int uCvgXAlpha;						\n"
		"  lowp int uAlphaCvgSel;					\n"
		"  lowp int uScreenSpaceTriangle;			\n"
		"  lowp int uCvgDest;						\n"
		"  lowp int uBlendAlphaMode;				\n"
		"  lowp int uForceBlendCycle1;				\n"
		"  lowp int uForceBlendCycle2;				\n"
		"  lowp int uDepthSource;					\n"
		"  lowp int uRenderTarget;					\n"
		"  lowp int uEnableDepth;					\n"
		"  lowp int uEnableDepthCompare;			\n"
		"  lowp int uEnableDepthUpdate;				\n"
		"  lowp int uDepthMode;						\n"
		"  lowp int uFragPad0;						\n"
		"  lowp int uFragPad1;						\n"
		"};											\n";
}

const char * CombinerUBOManager::getVertBlockGLSL()
{
	return
		"layout(std140) uniform CombinerVertBlock {	\n"
		"  lowp vec4 uRectColor;					\n"
		"  highp vec2 uFogScale;					\n"
		"  mediump vec2 uVTrans;					\n"
		"  mediump vec2 uVScale;					\n"
		"  mediump vec2 uAdjustTrans;				\n"
		"  mediump vec2 uAdjustScale;				\n"
		"  mediump vec2 uScreenCoordsScale;			\n"
		"  int uTexturePersp;						\n"
		"  int uVertPad0;							\n"
		"  int uVertPad1;							\n"
		"  int uVertPad2;							\n"
		"};											\n";
}

void CombinerUBOManager::bindProgramBlocks(GLuint _program)
{
	const GLuint fragIdx = glGetUniformBlockIndex(_program, "CombinerFragBlock");
	if (fragIdx != GL_INVALID_INDEX)
		glUniformBlockBinding(_program, fragIdx, kFragBinding);

	const GLuint vertIdx = glGetUniformBlockIndex(_program, "CombinerVertBlock");
	if (vertIdx != GL_INVALID_INDEX)
		glUniformBlockBinding(_program, vertIdx, kVertBinding);
}

CombinerUBOManager::CombinerUBOManager(const opengl::GLInfo & _glInfo)
: m_glInfo(_glInfo)
, m_useFenceSync(!_glInfo.isGLES2 &&
	IS_GL_FUNCTION_VALID(FenceSync) &&
	IS_GL_FUNCTION_VALID(ClientWaitSync) &&
	IS_GL_FUNCTION_VALID(DeleteSync))
{
	_initRing(m_fragRing, kFragBinding, static_cast<u32>(sizeof(CombinerFragData)));
	_initRing(m_vertRing, kVertBinding, static_cast<u32>(sizeof(CombinerVertData)));
}

CombinerUBOManager::~CombinerUBOManager()
{
	_destroyRing(m_fragRing);
	_destroyRing(m_vertRing);
}

void CombinerUBOManager::_bindGeneric(GLuint _handle)
{
	if (m_boundGeneric != _handle) {
		glBindBuffer(GL_UNIFORM_BUFFER, _handle);
		m_boundGeneric = _handle;
	}
}

void CombinerUBOManager::_initRing(RingUBO & _ring, GLuint _binding, u32 _dataSize)
{
	const u32 alignment = static_cast<u32>(std::max<GLint>(m_glInfo.uniformBufferOffsetAlignment, 16));
	_ring.binding = _binding;
	_ring.dataSize = _dataSize;
	_ring.stride = alignUp(_dataSize, alignment);
	_ring.totalSize = _ring.stride * kTotalSlots;
	_ring.currentSlot = 0;
	_ring.currentRegion = 0;
	_ring.persistent = false;
	_ring.mappedPtr = nullptr;

	glGenBuffers(1, &_ring.handle);
	_bindGeneric(_ring.handle);

	if (m_glInfo.bufferStorage && m_useFenceSync) {
		constexpr GLbitfield kPersistentFlags = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
		glBufferStorage(GL_UNIFORM_BUFFER, _ring.totalSize, nullptr, kPersistentFlags);
		_ring.mappedPtr = static_cast<GLubyte *>(glMapBufferRange(GL_UNIFORM_BUFFER, 0, _ring.totalSize, kPersistentFlags));
		if (_ring.mappedPtr != nullptr) {
			_ring.persistent = true;
			return;
		}
		LOG(LOG_WARNING, "Failed to persistently map UBO ring (%u bytes); falling back to glBufferSubData", _ring.totalSize);
		// Re-create handle cleanly because glBufferStorage storage is immutable.
		_bindGeneric(0);
		glDeleteBuffers(1, &_ring.handle);
		glGenBuffers(1, &_ring.handle);
		_bindGeneric(_ring.handle);
	}

	glBufferData(GL_UNIFORM_BUFFER, _ring.totalSize, nullptr, GL_DYNAMIC_DRAW);
}

void CombinerUBOManager::_destroyRing(RingUBO & _ring)
{
	if (m_useFenceSync) {
		for (GLsync & fence : _ring.regionFence) {
			if (fence != nullptr) {
				glDeleteSync(fence);
				fence = nullptr;
			}
		}
	}
	if (_ring.handle != 0) {
		glBindBufferBase(GL_UNIFORM_BUFFER, _ring.binding, 0);
		m_boundGeneric = 0;
		glDeleteBuffers(1, &_ring.handle);
		_ring.handle = 0;
	}
	_ring.mappedPtr = nullptr;
	_ring.persistent = false;
}

void CombinerUBOManager::_uploadRing(RingUBO & _ring, const void * _data)
{
	if (_ring.handle == 0)
		return;

	u32 slot = _ring.currentSlot;
	bool wrapped = false;
	if (slot >= kTotalSlots) {
		slot = 0;
		wrapped = true;
	}

	if (_ring.persistent) {
		const u32 targetRegion = slot / kSlotsPerRegion;
		if (targetRegion != _ring.currentRegion) {
			// Fence the completed region after all draws referencing it have been queued.
			if (_ring.regionFence[_ring.currentRegion] != nullptr)
				glDeleteSync(_ring.regionFence[_ring.currentRegion]);
			_ring.regionFence[_ring.currentRegion] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);

			_ring.currentRegion = targetRegion;
			if (_ring.regionFence[targetRegion] != nullptr) {
				glClientWaitSync(_ring.regionFence[targetRegion], GL_SYNC_FLUSH_COMMANDS_BIT, GL_TIMEOUT_IGNORED);
				glDeleteSync(_ring.regionFence[targetRegion]);
				_ring.regionFence[targetRegion] = nullptr;
			}
		}

		const GLintptr offset = static_cast<GLintptr>(slot) * static_cast<GLintptr>(_ring.stride);
		std::memcpy(_ring.mappedPtr + offset, _data, _ring.dataSize);
		glBindBufferRange(GL_UNIFORM_BUFFER, _ring.binding, _ring.handle, offset, _ring.dataSize);
		m_boundGeneric = _ring.handle;
	} else {
		_bindGeneric(_ring.handle);
		if (wrapped) {
			// Orphan the ring buffer on wraparound to avoid stalling in-flight GPU reads.
			glBufferData(GL_UNIFORM_BUFFER, _ring.totalSize, nullptr, GL_DYNAMIC_DRAW);
		}
		const GLintptr offset = static_cast<GLintptr>(slot) * static_cast<GLintptr>(_ring.stride);
		glBufferSubData(GL_UNIFORM_BUFFER, offset, _ring.dataSize, _data);
		glBindBufferRange(GL_UNIFORM_BUFFER, _ring.binding, _ring.handle, offset, _ring.dataSize);
		m_boundGeneric = _ring.handle;
	}

	_ring.currentSlot = slot + 1u;
}

void CombinerUBOManager::update(const CombinerKey & _key, const CombinerInputs & _inputs)
{
	// Start from last uploaded state so inactive fields (e.g. rect vs triangle or 1-cycle vs 2-cycle)
	// preserve their previous values and do not trigger spurious UBO uploads.
	CombinerFragData frag = m_lastFrag;
	CombinerVertData vert = m_lastVert;

	/*--------------- Fragment UBO ---------------*/

	// UColors
	std::memcpy(frag.uFogColor, &gDP.fogColor.r, sizeof(frag.uFogColor));
	std::memcpy(frag.uCenterColor, &gDP.key.center.r, sizeof(frag.uCenterColor));
	std::memcpy(frag.uScaleColor, &gDP.key.scale.r, sizeof(frag.uScaleColor));
	std::memcpy(frag.uBlendColor, &gDP.blendColor.r, sizeof(frag.uBlendColor));
	std::memcpy(frag.uEnvColor, &gDP.envColor.r, sizeof(frag.uEnvColor));
	std::memcpy(frag.uPrimColor, &gDP.primColor.r, sizeof(frag.uPrimColor));
	frag.uPrimLod = gDP.primColor.l;
	frag.uK4 = _FIXED2FLOATCOLOR(gDP.convert.k4, 8);
	frag.uK5 = _FIXED2FLOATCOLOR(gDP.convert.k5, 8);

	// UNoiseSeed
	frag.uNoiseSeed = static_cast<f32>(dwnd().getBuffersSwapCount() & 0xffu);

	// UScreenSpaceTriangleInfo
	frag.uScreenSpaceTriangle =
		(dwnd().getDrawer().getDrawingState() == DrawingState::ScreenSpaceTriangle) ? 1 : 0;

	// UScreenScale
	FrameBuffer * pCurrentBuffer = frameBufferList().getCurrent();
	const bool isTexrectDrawer = dwnd().getDrawer().isTexrectDrawerMode();
	if (isTexrectDrawer) {
		frag.uScreenScale[0] = 1.0f;
		frag.uScreenScale[1] = 1.0f;
	} else if (pCurrentBuffer == nullptr) {
		frag.uScreenScale[0] = dwnd().getScaleX();
		frag.uScreenScale[1] = dwnd().getScaleY();
	} else {
		frag.uScreenScale[0] = pCurrentBuffer->m_scale;
		frag.uScreenScale[1] = pCurrentBuffer->m_scale;
	}

	// UDepthScale
	if (RSP.LLE) {
		frag.uDepthScale[0] = 0.5f;
		frag.uDepthScale[1] = 0.5f;
	} else {
		frag.uDepthScale[0] = gSP.viewport.vscale[2];
		frag.uDepthScale[1] = gSP.viewport.vtrans[2];
	}

	// UFrameBufferInfo
	if (_inputs.usesTexture()) {
		s32 nFbMonochromeMode0 = 0, nFbMonochromeMode1 = 0;
		s32 nFbFixedAlpha0 = 0, nFbFixedAlpha1 = 0;
		s32 nMSTex0Enabled = 0, nMSTex1Enabled = 0;
		TextureCache & cache = textureCache();
		if (cache.current[0] != nullptr && cache.current[0]->frameBufferTexture != CachedTexture::fbNone) {
			if (cache.current[0]->size == G_IM_SIZ_8b) {
				nFbMonochromeMode0 = 1;
				if (gDP.otherMode.imageRead == 0)
					nFbFixedAlpha0 = 1;
			} else if (gSP.textureTile[0] != nullptr &&
				gSP.textureTile[0]->size == G_IM_SIZ_16b &&
				gSP.textureTile[0]->format == G_IM_FMT_IA) {
				nFbMonochromeMode0 = 2;
			} else if ((config.generalEmulation.hacks & hack_ZeldaMonochrome) != 0 &&
				gSP.textureTile[0] != nullptr &&
				cache.current[0]->size == G_IM_SIZ_16b &&
				gSP.textureTile[0]->size == G_IM_SIZ_8b &&
				gSP.textureTile[0]->format == G_IM_FMT_CI) {
				nFbMonochromeMode0 = 3;
				nFbMonochromeMode1 = 3;
			}
			nMSTex0Enabled = (cache.current[0]->frameBufferTexture == CachedTexture::fbMultiSample) ? 1 : 0;
		}
		if (cache.current[1] != nullptr && cache.current[1]->frameBufferTexture != CachedTexture::fbNone) {
			if (cache.current[1]->size == G_IM_SIZ_8b) {
				nFbMonochromeMode1 = 1;
				if (gDP.otherMode.imageRead == 0)
					nFbFixedAlpha1 = 1;
			} else if (gSP.textureTile[1] != nullptr &&
				gSP.textureTile[1]->size == G_IM_SIZ_16b &&
				gSP.textureTile[1]->format == G_IM_FMT_IA) {
				nFbMonochromeMode1 = 2;
			}
			nMSTex1Enabled = (cache.current[1]->frameBufferTexture == CachedTexture::fbMultiSample) ? 1 : 0;
		}
		frag.uFbMonochrome[0] = nFbMonochromeMode0;
		frag.uFbMonochrome[1] = nFbMonochromeMode1;
		frag.uFbFixedAlpha[0] = nFbFixedAlpha0;
		frag.uFbFixedAlpha[1] = nFbFixedAlpha1;
		frag.uMSTexEnabled[0] = nMSTex0Enabled;
		frag.uMSTexEnabled[1] = nMSTex1Enabled;
		gDP.changed &= ~CHANGED_FB_TEXTURE;
	}

	// UBlendMode1Cycle / UBlendMode2Cycle
	if (config.generalEmulation.enableLegacyBlending == 0) {
		const u32 cycleType = _key.getCycleType();
		if (cycleType == G_CYC_1CYCLE) {
			frag.uBlendMux1[0] = static_cast<s32>(gDP.otherMode.c1_m1a);
			frag.uBlendMux1[1] = static_cast<s32>(gDP.otherMode.c1_m1b);
			frag.uBlendMux1[2] = static_cast<s32>(gDP.otherMode.c1_m2a);
			frag.uBlendMux1[3] = static_cast<s32>(gDP.otherMode.c1_m2b);
			frag.uForceBlendCycle1 = static_cast<s32>(gDP.otherMode.forceBlender);
		} else if (cycleType == G_CYC_2CYCLE) {
			frag.uBlendMux1[0] = static_cast<s32>(gDP.otherMode.c1_m1a);
			frag.uBlendMux1[1] = static_cast<s32>(gDP.otherMode.c1_m1b);
			frag.uBlendMux1[2] = static_cast<s32>(gDP.otherMode.c1_m2a);
			frag.uBlendMux1[3] = static_cast<s32>(gDP.otherMode.c1_m2b);
			frag.uBlendMux2[0] = static_cast<s32>(gDP.otherMode.c2_m1a);
			frag.uBlendMux2[1] = static_cast<s32>(gDP.otherMode.c2_m1b);
			frag.uBlendMux2[2] = static_cast<s32>(gDP.otherMode.c2_m2a);
			frag.uBlendMux2[3] = static_cast<s32>(gDP.otherMode.c2_m2b);

			s32 forceBlend1 = 1;
			s32 forceBlend2 = static_cast<s32>(gDP.otherMode.forceBlender);
			if (!(graphics::Context::DualSourceBlending || graphics::Context::FramebufferFetchColor) || isTexrectDrawer) {
				const u32 mode = _SHIFTR(gDP.otherMode.l, 16, 16);
				switch (mode) {
				case 0x0040:
				case 0x0050:
					forceBlend1 = 0;
					forceBlend2 = 0;
					break;
				case 0x0150:
					if ((config.generalEmulation.hacks & hack_TonyHawk) != 0) {
						forceBlend1 = 0;
						forceBlend2 = 0;
					}
					break;
				}
			}
			frag.uForceBlendCycle1 = forceBlend1;
			frag.uForceBlendCycle2 = forceBlend2;
		}
	}

	// UBlendCvg
	frag.uCvgDest = static_cast<s32>(gDP.otherMode.cvgDest);
	frag.uBlendAlphaMode = isTexrectDrawer ? 2 : static_cast<s32>(gDP.otherMode.forceBlender);

	// UDitherMode
	if (gDP.otherMode.cycleType < G_CYC_COPY) {
		frag.uAlphaCompareMode = static_cast<s32>(gDP.otherMode.alphaCompare);
		frag.uAlphaDitherMode = static_cast<s32>(gDP.otherMode.alphaDither);
		frag.uColorDitherMode = static_cast<s32>(gDP.otherMode.colorDither);
	} else {
		frag.uAlphaCompareMode = 0;
		frag.uAlphaDitherMode = 0;
		frag.uColorDitherMode = 0;
	}

	// UAlphaTestInfo
	if (gDP.otherMode.cycleType == G_CYC_FILL) {
		frag.uEnableAlphaTest = 0;
		frag.uAlphaCvgSel = 0;
	} else if (gDP.otherMode.cycleType == G_CYC_COPY) {
		frag.uAlphaCvgSel = 0;
		if (gDP.otherMode.alphaCompare & G_AC_THRESHOLD) {
			frag.uEnableAlphaTest = 1;
			frag.uAlphaTestValue = 0.5f;
		} else {
			frag.uEnableAlphaTest = 0;
		}
	} else if ((gDP.otherMode.alphaCompare & G_AC_THRESHOLD) != 0) {
		frag.uEnableAlphaTest = 1;
		frag.uAlphaTestValue = gDP.blendColor.a;
		frag.uAlphaCvgSel = static_cast<s32>(gDP.otherMode.alphaCvgSel);
	} else {
		frag.uEnableAlphaTest = 0;
		frag.uAlphaCvgSel = static_cast<s32>(gDP.otherMode.alphaCvgSel);
	}
	frag.uCvgXAlpha = static_cast<s32>(gDP.otherMode.cvgXAlpha);

	// UDepthInfo / UDepthSource
	if (config.frameBufferEmulation.N64DepthCompare != Config::dcDisable) {
		if (pCurrentBuffer != nullptr && pCurrentBuffer->m_pDepthBuffer != nullptr) {
			const bool nDepthEnabled = ((gSP.geometryMode & G_ZBUFFER) || gDP.otherMode.depthSource == G_ZS_PRIM) &&
				gDP.otherMode.cycleType <= G_CYC_2CYCLE;
			frag.uEnableDepth = nDepthEnabled ? 1 : 0;
			if (nDepthEnabled) {
				frag.uEnableDepthCompare = static_cast<s32>(gDP.otherMode.depthCompare);
				frag.uEnableDepthUpdate = static_cast<s32>(gDP.otherMode.depthUpdate);
			} else {
				frag.uEnableDepthCompare = 0;
				frag.uEnableDepthUpdate = 0;
			}
			frag.uDepthMode = static_cast<s32>(gDP.otherMode.depthMode);
			frag.uDepthSource = static_cast<s32>(gDP.otherMode.depthSource);
			if (gDP.otherMode.depthSource == G_ZS_PRIM) {
				frag.uDeltaZ = gDP.primDepth.deltaZ;
				frag.uPrimDepth = gDP.primDepth.z;
			}
		}
	} else {
		frag.uDepthSource = static_cast<s32>(gDP.otherMode.depthSource);
		if (gDP.otherMode.depthSource == G_ZS_PRIM) {
			frag.uPrimDepth = gDP.primDepth.z;
			frag.uDeltaZ = gDP.primDepth.deltaZ;
		}
	}

	// URenderTarget
	if (config.generalEmulation.enableFragmentDepthWrite != 0 ||
		config.frameBufferEmulation.N64DepthCompare != Config::dcDisable) {
		s32 renderTarget = 0;
		const auto bgCopyMode = dwnd().getDrawer().getBgDepthCopyMode();
		if (bgCopyMode == GraphicsDrawer::BgDepthCopyMode::eBg1cyc)
			renderTarget = 3;
		else if (bgCopyMode == GraphicsDrawer::BgDepthCopyMode::eBgCopy)
			renderTarget = 4;
		else if (bgCopyMode == GraphicsDrawer::BgDepthCopyMode::eCopyDone)
			renderTarget = 0;
		else if (isCurrentColorImageDepthImage())
			renderTarget = isDepthCompareEnabled() ? 2 : 1;
		frag.uRenderTarget = renderTarget;
	}

	frag._pad0 = 0;
	frag._pad1 = 0;

	if (!m_fragUploaded || std::memcmp(&frag, &m_lastFrag, sizeof(frag)) != 0) {
		m_lastFrag = frag;
		m_fragUploaded = true;
		_uploadRing(m_fragRing, &m_lastFrag);
	}

	/*--------------- Vertex UBO ---------------*/

	if (_key.isRectKey()) {
		std::memcpy(vert.uRectColor, &gDP.rectColor.r, sizeof(vert.uRectColor));
	} else {
		if (!RSP.LLE) {
			vert.uFogScale[0] = gSP.fog.multiplierf;
			vert.uFogScale[1] = gSP.fog.offsetf;
		}

		// UViewportInfo
		const bool isOrthographicProjection = gSP.matrix.projection[3][2] == -1.f;
		f32 adjustTrans[2] = { 0.0f, 0.0f };
		f32 adjustScale[2] = { 1.0f, 1.0f };
		if (dwnd().isAdjustScreen() && (gDP.colorImage.width > VI.width * 98 / 100)) {
			if (isOrthographicProjection) {
				adjustScale[1] = 1.0f / dwnd().getAdjustScale();
				adjustTrans[1] = static_cast<f32>(gDP.colorImage.width) * 3.0f / 4.0f * (1.0f - adjustScale[1]) / 2.0f;
			} else {
				adjustScale[0] = dwnd().getAdjustScale();
				adjustTrans[0] = static_cast<f32>(gDP.colorImage.width) * (1.0f - adjustScale[0]) / 2.0f;
			}
		}
		vert.uVTrans[0] = gSP.viewport.vtrans[0];
		vert.uVTrans[1] = gSP.viewport.vtrans[1];
		vert.uVScale[0] = gSP.viewport.vscale[0];
		vert.uVScale[1] = -gSP.viewport.vscale[1];
		vert.uAdjustTrans[0] = adjustTrans[0];
		vert.uAdjustTrans[1] = adjustTrans[1];
		vert.uAdjustScale[0] = adjustScale[0];
		vert.uAdjustScale[1] = adjustScale[1];

		// UScreenCoordsScale
		f32 scaleX, scaleY;
		calcCoordsScales(pCurrentBuffer, scaleX, scaleY);
		vert.uScreenCoordsScale[0] = 2.0f * scaleX;
		vert.uScreenCoordsScale[1] = -2.0f * scaleY;

		// UTexturePersp
		if (_inputs.usesTexture()) {
			vert.uTexturePersp = (RSP.LLE || GBI.isTexturePersp()) ? static_cast<s32>(gDP.otherMode.texturePersp) : 1;
		}
	}

	vert._pad0 = 0;
	vert._pad1 = 0;
	vert._pad2 = 0;

	if (!m_vertUploaded || std::memcmp(&vert, &m_lastVert, sizeof(vert)) != 0) {
		m_lastVert = vert;
		m_vertUploaded = true;
		_uploadRing(m_vertRing, &m_lastVert);
	}
}

}
