#include <assert.h>
#include <algorithm>
#include <cstring>

#include "ColorBufferToRDRAM.h"
#include "WriteToRDRAM.h"

#include <FrameBuffer.h>
#include <FrameBufferInfo.h>
#include <Config.h>
#include <N64.h>
#include <VI.h>
#include "Log.h"
#include "MemoryStatus.h"

#include <Graphics/Context.h>
#include <Graphics/Parameters.h>
#include <Graphics/ColorBufferReader.h>
#include <DisplayWindow.h>
#include "BlueNoiseTexture.h"

#ifdef __NEON_OPT
#include <arm_neon.h>
#endif

using namespace graphics;

ColorBufferToRDRAM::ColorBufferToRDRAM()
	: m_pCurFrameBuffer(nullptr)
{
}

u32 ColorBufferToRDRAM::m_blueNoiseIdx = 0;

ColorBufferToRDRAM::~ColorBufferToRDRAM()
{
}

void ColorBufferToRDRAM::init()
{
}

void ColorBufferToRDRAM::destroy() {
	_destroyAuxAtlas();
}

void ColorBufferToRDRAM::_destroyAuxAtlas()
{
	m_auxAtlasReader.reset();
	if (m_pAuxAtlasTexture != nullptr) {
		textureCache().removeFrameBufferTexture(m_pAuxAtlasTexture);
		m_pAuxAtlasTexture = nullptr;
	}
	if (m_auxAtlasFBO.isNotNull()) {
		gfxContext.deleteFramebuffer(m_auxAtlasFBO);
		m_auxAtlasFBO.reset();
	}
	m_auxAtlasTempRowBuf.clear();
	m_auxAtlasTempRowBuf.shrink_to_fit();
}

bool ColorBufferToRDRAM::_ensureAuxAtlas(u32 _width, u32 _height)
{
	if (_width == 0 || _height == 0 || _width > 1024 || _height > 2048)
		return false;

	if (m_pAuxAtlasTexture != nullptr &&
		m_pAuxAtlasTexture->width >= _width &&
		m_pAuxAtlasTexture->height >= _height &&
		m_auxAtlasReader != nullptr &&
		m_auxAtlasFBO.isNotNull()) {
		return true;
	}

	const u32 allocW = std::max(_width, m_pAuxAtlasTexture != nullptr ? static_cast<u32>(m_pAuxAtlasTexture->width) : 0u);
	const u32 allocH = std::max(_height, m_pAuxAtlasTexture != nullptr ? static_cast<u32>(m_pAuxAtlasTexture->height) : 0u);
	_destroyAuxAtlas();

	const FramebufferTextureFormats & fbTexFormat = gfxContext.getFramebufferTextureFormats();
	m_auxAtlasFBO = gfxContext.createFramebuffer();
	m_pAuxAtlasTexture = textureCache().addFrameBufferTexture(textureTarget::TEXTURE_2D);
	m_pAuxAtlasTexture->width = static_cast<u16>(allocW);
	m_pAuxAtlasTexture->height = static_cast<u16>(allocH);
	m_pAuxAtlasTexture->format = G_IM_FMT_RGBA;
	m_pAuxAtlasTexture->size = G_IM_SIZ_16b;
	m_pAuxAtlasTexture->clampS = 1;
	m_pAuxAtlasTexture->clampT = 1;
	m_pAuxAtlasTexture->frameBufferTexture = CachedTexture::fbOneSample;
	m_pAuxAtlasTexture->maskS = 0;
	m_pAuxAtlasTexture->maskT = 0;
	m_pAuxAtlasTexture->mirrorS = 0;
	m_pAuxAtlasTexture->mirrorT = 0;
	m_pAuxAtlasTexture->textureBytes = allocW * allocH * fbTexFormat.colorFormatBytes;

	Context::InitTextureParams initParams;
	initParams.handle = m_pAuxAtlasTexture->name;
	initParams.target = textureTarget::TEXTURE_2D;
	initParams.width = allocW;
	initParams.height = allocH;
	initParams.internalFormat = fbTexFormat.colorInternalFormat;
	initParams.format = fbTexFormat.colorFormat;
	initParams.dataType = fbTexFormat.colorType;
	gfxContext.init2DTexture(initParams);

	Context::TexParameters texParams;
	texParams.handle = m_pAuxAtlasTexture->name;
	texParams.target = textureTarget::TEXTURE_2D;
	texParams.textureUnitIndex = textureIndices::Tex[0];
	texParams.minFilter = textureParameters::FILTER_NEAREST;
	texParams.magFilter = textureParameters::FILTER_NEAREST;
	gfxContext.setTextureParameters(texParams);

	Context::FrameBufferRenderTarget bufTarget;
	bufTarget.bufferHandle = m_auxAtlasFBO;
	bufTarget.bufferTarget = bufferTarget::DRAW_FRAMEBUFFER;
	bufTarget.attachment = bufferAttachment::COLOR_ATTACHMENT0;
	bufTarget.textureTarget = textureTarget::TEXTURE_2D;
	bufTarget.textureHandle = m_pAuxAtlasTexture->name;
	gfxContext.addFrameBufferRenderTarget(bufTarget);

	m_auxAtlasReader.reset(gfxContext.createColorBufferReader(m_pAuxAtlasTexture, false));
	frameBufferList().setCurrentDrawBuffer();
	return m_auxAtlasReader != nullptr;
}

bool ColorBufferToRDRAM::_prepareCopy(u32& _startAddress)
{
	return _prepareCopy(frameBufferList().findBuffer(_startAddress), _startAddress);
}

bool ColorBufferToRDRAM::_prepareCopy(FrameBuffer * pBuffer, u32& _startAddress)
{
	if (VI.width == 0)
		return false;

	if (pBuffer == nullptr || pBuffer->m_isOBScreen)
		return false;

	DisplayWindow & wnd = dwnd();

	_startAddress &= ~0xfff;
	if (_startAddress < pBuffer->m_startAddress)
		_startAddress = pBuffer->m_startAddress;

	const u32 numPixels = pBuffer->m_width * pBuffer->m_height;
	if (numPixels == 0)
		return false;

	const u32 stride = pBuffer->m_width << pBuffer->m_size >> 1;
	const u32 bufferHeight = cutHeight(_startAddress, pBuffer->m_height, stride);
	if (bufferHeight == 0)
		return false;

	m_pCurFrameBuffer = pBuffer;

	ObjectHandle readBuffer;

	if (config.video.multisampling != 0) {
		m_pCurFrameBuffer->resolveMultisampledTexture();
		readBuffer = m_pCurFrameBuffer->m_resolveFBO;
	} else {
		readBuffer = m_pCurFrameBuffer->m_FBO;
	}

	if (m_pCurFrameBuffer->usesColorFbForReadback()) {
		CachedTexture* colorBufferTexture = pBuffer->getColorFbTexture();
		u32 x0 = 0;
		u32 width;
		if (!m_pCurFrameBuffer->isAuxiliary() && config.frameBufferEmulation.nativeResFactor == 0 && m_pCurFrameBuffer->m_scale != 1.0f) {
			const u32 screenWidth = wnd.getWidth();
			width = screenWidth;
			if (wnd.isAdjustScreen()) {
				width = static_cast<u32>(screenWidth*wnd.getAdjustScale());
				x0 = (screenWidth - width) / 2;
			}
		} else {
			width = m_pCurFrameBuffer->m_pTexture->width;
		}
		u32 height = (u32)(bufferHeight * m_pCurFrameBuffer->m_scale);

		CachedTexture * pInputTexture = m_pCurFrameBuffer->m_pTexture;
		GraphicsDrawer::BlitOrCopyRectParams blitParams;
		blitParams.srcX0 = x0;
		blitParams.srcY0 = 0;
		blitParams.srcX1 = x0 + width;
		blitParams.srcY1 = height;
		blitParams.srcWidth = pInputTexture->width;
		blitParams.srcHeight = pInputTexture->height;
		blitParams.dstX0 = 0;
		blitParams.dstY0 = 0;
		blitParams.dstX1 = m_pCurFrameBuffer->m_width;
		blitParams.dstY1 = bufferHeight;
		blitParams.dstWidth = colorBufferTexture->width;
		blitParams.dstHeight = colorBufferTexture->height;
		blitParams.filter = m_pCurFrameBuffer->m_scale == 1.0f ? textureParameters::FILTER_NEAREST : textureParameters::FILTER_LINEAR;
		blitParams.tex[0] = pInputTexture;
		blitParams.combiner = CombinerInfo::get().getTexrectDownscaleCopyProgram();
		const ObjectHandle colorFbFbo = pBuffer->getColorFbFbo();
		if (m_pCurFrameBuffer->m_width == colorBufferTexture->width &&
			bufferHeight == colorBufferTexture->height) {
			gfxContext.bindFramebuffer(bufferTarget::DRAW_FRAMEBUFFER, colorFbFbo);
			gfxContext.invalidateFramebuffer(bufferTarget::DRAW_FRAMEBUFFER, false, true, false, false);
		}
		blitParams.readBuffer = readBuffer;
		blitParams.drawBuffer = colorFbFbo;
		blitParams.mask = blitMask::COLOR_BUFFER;
		wnd.getDrawer().blitOrCopyTexturedRect(blitParams);

		gfxContext.bindFramebuffer(bufferTarget::READ_FRAMEBUFFER, colorFbFbo);
	} else {
		pBuffer->initDirectColorReader();
		gfxContext.bindFramebuffer(bufferTarget::READ_FRAMEBUFFER, readBuffer);
	}

	return true;
}

u8 ColorBufferToRDRAM::_RGBAtoR8(u8 _c, u32 x, u32 y) {
	return _c;
}

namespace {

// Precalculated 4x4 bayer matrix values for 5Bit
static const s32 s_thresholdMapBayer[4][4] = {
	{ -4, 2, -3, 4 },
	{ 0, -2, 2, -1 },
	{ -3, 3, -4, 3 },
	{ 1, -1, 1, -2 }
};

// Precalculated 4x4 magic square matrix values for 5Bit
static const s32 s_thresholdMapMagicSquare[4][4] = {
	{ -4, 2, 2, -1 },
	{ 3, -2, -3, 1 },
	{ -3, 0, 4, -2 },
	{ 3, -1, -4, 1 }
};

static inline u16 packRGBA16(u8 r, u8 g, u8 b, u8 a, bool paperMarioHack)
{
	if (paperMarioHack && b > 0x00 && b <= 0xFB)
		b += 0x04;
	return static_cast<u16>(((r >> 3) << 11) | ((g >> 3) << 6) | ((b >> 3) << 1) | (a == 0 ? 0 : 1));
}

static inline u16 convertRGBA16Scalar(u32 raw, u32 x, u32 y, int ditherMode, u32 blueNoiseIdx, bool paperMarioHack)
{
	u8 r = static_cast<u8>(raw);
	u8 g = static_cast<u8>(raw >> 8);
	u8 b = static_cast<u8>(raw >> 16);
	u8 a = static_cast<u8>(raw >> 24);

	if (ditherMode == Config::BufferDitheringMode::bdmBayer || ditherMode == Config::BufferDitheringMode::bdmMagicSquare) {
		const s32 threshold = (ditherMode == Config::BufferDitheringMode::bdmBayer)
			? s_thresholdMapBayer[x & 3][y & 3]
			: s_thresholdMapMagicSquare[x & 3][y & 3];
		r = static_cast<u8>(std::max(std::min(static_cast<s32>(r) + threshold, 255), 0));
		g = static_cast<u8>(std::max(std::min(static_cast<s32>(g) + threshold, 255), 0));
		b = static_cast<u8>(std::max(std::min(static_cast<s32>(b) + threshold, 255), 0));
	} else if (ditherMode == Config::BufferDitheringMode::bdmBlueNoise) {
		const BlueNoiseItem& threshold = blueNoiseTex[blueNoiseIdx & 7][x & 63][y & 63];
		r = static_cast<u8>(std::max(std::min(static_cast<s32>(r) + threshold.r, 255), 0));
		g = static_cast<u8>(std::max(std::min(static_cast<s32>(g) + threshold.g, 255), 0));
		b = static_cast<u8>(std::max(std::min(static_cast<s32>(b) + threshold.b, 255), 0));
	}

	return packRGBA16(r, g, b, a, paperMarioHack);
}

#ifdef __NEON_OPT
static inline void packRGBA16x16NEON(uint8x16_t r, uint8x16_t g, uint8x16_t b, uint8x16_t a, bool paperMarioHack, u16 * dst, u16 * shadowDst)
{
	if (paperMarioHack) {
		const uint8x16_t pmMask = vandq_u8(vcgtq_u8(b, vdupq_n_u8(0x00)), vcleq_u8(b, vdupq_n_u8(0xFB)));
		b = vaddq_u8(b, vandq_u8(pmMask, vdupq_n_u8(0x04)));
	}

	const uint8x8_t vMaskF8 = vdup_n_u8(0xF8);
	const uint8x16_t vZero = vdupq_n_u8(0);
	const uint8x16_t vOne = vdupq_n_u8(1);
	const uint8x16_t vMask3E = vdupq_n_u8(0x3E);

	const uint8x16_t ba = vorrq_u8(vandq_u8(vshrq_n_u8(b, 2), vMask3E), vandq_u8(vcgtq_u8(a, vZero), vOne));

	uint16x8_t pLo = vorrq_u16(
		vorrq_u16(vshll_n_u8(vand_u8(vget_low_u8(r), vMaskF8), 8),
				  vshll_n_u8(vand_u8(vget_low_u8(g), vMaskF8), 3)),
		vmovl_u8(vget_low_u8(ba)));
	uint16x8_t pHi = vorrq_u16(
		vorrq_u16(vshll_n_u8(vand_u8(vget_high_u8(r), vMaskF8), 8),
				  vshll_n_u8(vand_u8(vget_high_u8(g), vMaskF8), 3)),
		vmovl_u8(vget_high_u8(ba)));

	const uint16x8_t outLo = vrev32q_u16(pLo);
	const uint16x8_t outHi = vrev32q_u16(pHi);
	vst1q_u16(dst, outLo);
	vst1q_u16(dst + 8, outHi);
	if (shadowDst != nullptr) {
		vst1q_u16(shadowDst, outLo);
		vst1q_u16(shadowDst + 8, outHi);
	}
}
#endif

static void writeRGBA16ToRdram(const u32 * _src, u16 * _dst, u16 * _shadowDst,
	u32 _width, u32 _height, u32 _numPixels,
	u32 _startAddress, u32 _bufferAddress, u32 _bufferSize,
	u32 _blueNoiseIdx, bool _allowDither)
{
	const bool applyDither = _allowDither && (config.generalEmulation.enableDitheringPattern == 0 ||
		config.frameBufferEmulation.nativeResFactor != 1);
	const int ditherMode = applyDither ? config.generalEmulation.rdramImageDitheringMode : Config::BufferDitheringMode::bdmDisable;
	const bool paperMarioHack = (config.generalEmulation.hacks & hack_paper_mario_subscreen) != 0;

	u32 chunkStart = ((_startAddress - _bufferAddress) >> (_bufferSize - 1)) % _width;
	if (chunkStart % 2 != 0) {
		--chunkStart;
		--_dst;
		if (_shadowDst != nullptr)
			--_shadowDst;
		++_numPixels;
	}

	u32 numStored = 0;
	u32 y = 0;
	if (chunkStart > 0) {
		for (u32 x = chunkStart; x < _width; ++x) {
			const u16 packed = convertRGBA16Scalar(_src[x], x, y, ditherMode, _blueNoiseIdx, paperMarioHack);
			_dst[numStored ^ 1] = packed;
			if (_shadowDst != nullptr)
				_shadowDst[numStored ^ 1] = packed;
			++numStored;
		}
		++y;
		_dst += numStored;
		if (_shadowDst != nullptr)
			_shadowDst += numStored;
	}

	u32 dsty = 0;
	for (; y < _height && numStored < _numPixels; ++y, ++dsty) {
		const u32 rowCount = std::min(_width, _numPixels - numStored);
		const u32 * srcRow = _src + y * _width;
		const u32 dstRowBase = dsty * _width;
		u32 x = 0;

#ifdef __NEON_OPT
		if ((dstRowBase & 1) == 0 && rowCount >= 16) {
			u16 * dstRow = _dst + dstRowBase;
			u16 * shadowRow = _shadowDst != nullptr ? (_shadowDst + dstRowBase) : nullptr;
			if (ditherMode == Config::BufferDitheringMode::bdmDisable) {
				for (; x + 16 <= rowCount; x += 16) {
					uint8x16x4_t rgba = vld4q_u8(reinterpret_cast<const u8 *>(srcRow + x));
					packRGBA16x16NEON(rgba.val[0], rgba.val[1], rgba.val[2], rgba.val[3], paperMarioHack,
						dstRow + x, shadowRow != nullptr ? shadowRow + x : nullptr);
				}
			} else if (ditherMode == Config::BufferDitheringMode::bdmBayer || ditherMode == Config::BufferDitheringMode::bdmMagicSquare) {
				const s32 (*map)[4] = (ditherMode == Config::BufferDitheringMode::bdmBayer)
					? s_thresholdMapBayer : s_thresholdMapMagicSquare;
				const u32 ym = y & 3;
				alignas(16) u8 posArr[16], negArr[16];
				for (u32 k = 0; k < 4; ++k) {
					const s32 t = map[k][ym];
					const u8 p = t > 0 ? static_cast<u8>(t) : 0;
					const u8 n = t < 0 ? static_cast<u8>(-t) : 0;
					posArr[k] = posArr[k + 4] = posArr[k + 8] = posArr[k + 12] = p;
					negArr[k] = negArr[k + 4] = negArr[k + 8] = negArr[k + 12] = n;
				}
				const uint8x16_t vPos = vld1q_u8(posArr);
				const uint8x16_t vNeg = vld1q_u8(negArr);
				for (; x + 16 <= rowCount; x += 16) {
					uint8x16x4_t rgba = vld4q_u8(reinterpret_cast<const u8 *>(srcRow + x));
					uint8x16_t r = vqsubq_u8(vqaddq_u8(rgba.val[0], vPos), vNeg);
					uint8x16_t g = vqsubq_u8(vqaddq_u8(rgba.val[1], vPos), vNeg);
					uint8x16_t b = vqsubq_u8(vqaddq_u8(rgba.val[2], vPos), vNeg);
					packRGBA16x16NEON(r, g, b, rgba.val[3], paperMarioHack,
						dstRow + x, shadowRow != nullptr ? shadowRow + x : nullptr);
				}
			} else if (ditherMode == Config::BufferDitheringMode::bdmBlueNoise) {
				// Pre-unpack 64-pixel blue noise row once into L1-resident contiguous arrays
				// to avoid 192-byte stride cache misses and enable 16-wide NEON dithering.
				const auto & noiseSlice = blueNoiseTex[_blueNoiseIdx & 7];
				const u32 ym = y & 63;
				alignas(16) u8 rPos[64], rNeg[64], gPos[64], gNeg[64], bPos[64], bNeg[64];
				for (u32 k = 0; k < 64; ++k) {
					const BlueNoiseItem & t = noiseSlice[k][ym];
					rPos[k] = t.r > 0 ? static_cast<u8>(t.r) : 0;
					rNeg[k] = t.r < 0 ? static_cast<u8>(-t.r) : 0;
					gPos[k] = t.g > 0 ? static_cast<u8>(t.g) : 0;
					gNeg[k] = t.g < 0 ? static_cast<u8>(-t.g) : 0;
					bPos[k] = t.b > 0 ? static_cast<u8>(t.b) : 0;
					bNeg[k] = t.b < 0 ? static_cast<u8>(-t.b) : 0;
				}
				for (; x + 16 <= rowCount; x += 16) {
					const u32 xm = x & 63;
					uint8x16x4_t rgba = vld4q_u8(reinterpret_cast<const u8 *>(srcRow + x));
					uint8x16_t r = vqsubq_u8(vqaddq_u8(rgba.val[0], vld1q_u8(rPos + xm)), vld1q_u8(rNeg + xm));
					uint8x16_t g = vqsubq_u8(vqaddq_u8(rgba.val[1], vld1q_u8(gPos + xm)), vld1q_u8(gNeg + xm));
					uint8x16_t b = vqsubq_u8(vqaddq_u8(rgba.val[2], vld1q_u8(bPos + xm)), vld1q_u8(bNeg + xm));
					packRGBA16x16NEON(r, g, b, rgba.val[3], paperMarioHack,
						dstRow + x, shadowRow != nullptr ? shadowRow + x : nullptr);
				}
			}
		}
#endif
		for (; x < rowCount; ++x) {
			const u16 packed = convertRGBA16Scalar(srcRow[x], x, y, ditherMode, _blueNoiseIdx, paperMarioHack);
			_dst[(x + dstRowBase) ^ 1] = packed;
			if (_shadowDst != nullptr)
				_shadowDst[(x + dstRowBase) ^ 1] = packed;
		}
		numStored += rowCount;
	}
}

static void writeRGBA32ToRdram(const u32 * _src, u32 * _dst,
	u32 _width, u32 _height, u32 _numPixels,
	u32 _startAddress, u32 _bufferAddress, u32 _bufferSize)
{
	u32 chunkStart = ((_startAddress - _bufferAddress) >> (_bufferSize - 1)) % _width;
	if (chunkStart % 2 != 0) {
		--chunkStart;
		--_dst;
		++_numPixels;
	}

	u32 numStored = 0;
	u32 y = 0;
	if (chunkStart > 0) {
		for (u32 x = chunkStart; x < _width; ++x) {
			const u32 c = _src[x];
			if (c != 0)
				_dst[numStored] = ((c & 0x000000FFu) << 24) | ((c & 0x0000FF00u) << 8) | ((c & 0x00FF0000u) >> 8) | ((c & 0xFF000000u) >> 24);
			++numStored;
		}
		++y;
		_dst += numStored;
	}

	u32 dsty = 0;
	for (; y < _height && numStored < _numPixels; ++y, ++dsty) {
		const u32 rowCount = std::min(_width, _numPixels - numStored);
		const u32 * srcRow = _src + y * _width;
		u32 * dstRow = _dst + dsty * _width;
		u32 x = 0;
#ifdef __NEON_OPT
		for (; x + 4 <= rowCount; x += 4) {
			uint32x4_t vSrc = vld1q_u32(srcRow + x);
			uint32x4_t vNonZero = vtstq_u32(vSrc, vSrc);
			uint32x4_t vSwapped = vreinterpretq_u32_u8(vrev32q_u8(vreinterpretq_u8_u32(vSrc)));
			uint32x4_t vOld = vld1q_u32(dstRow + x);
			vst1q_u32(dstRow + x, vbslq_u32(vNonZero, vSwapped, vOld));
		}
#endif
		for (; x < rowCount; ++x) {
			const u32 c = srcRow[x];
			if (c != 0)
				dstRow[x] = ((c & 0x000000FFu) << 24) | ((c & 0x0000FF00u) << 8) | ((c & 0x00FF0000u) >> 8) | ((c & 0xFF000000u) >> 24);
		}
		numStored += rowCount;
	}
}

} // namespace

u16 ColorBufferToRDRAM::_RGBAtoRGBA16(u32 _c, u32 x, u32 y) {
	const FrameBuffer * curFb = ColorBufferToRDRAM::get().m_pCurFrameBuffer;
	const bool allowDither = (curFb == nullptr) || curFb->m_hasNonCopyDraw;
	const bool applyDither = allowDither && (config.generalEmulation.enableDitheringPattern == 0 ||
		config.frameBufferEmulation.nativeResFactor != 1);
	const int ditherMode = applyDither ? config.generalEmulation.rdramImageDitheringMode : Config::BufferDitheringMode::bdmDisable;
	const bool paperMarioHack = (config.generalEmulation.hacks & hack_paper_mario_subscreen) != 0;
	return convertRGBA16Scalar(_c, x, y, ditherMode, m_blueNoiseIdx, paperMarioHack);
}

u32 ColorBufferToRDRAM::_RGBAtoRGBA32(u32 _c, u32 x, u32 y) {
	RGBA c;
	c.raw = _c;
	return (c.r << 24) | (c.g << 16) | (c.b << 8) | c.a;
}

void ColorBufferToRDRAM::_copy(u32 _startAddress, u32 _endAddress, bool _sync)
{
	const u32 stride = m_pCurFrameBuffer->m_width << m_pCurFrameBuffer->m_size >> 1;
	const u32 max_height = std::min((u32)VI_GetMaxBufferHeight(m_pCurFrameBuffer->m_width), cutHeight(_startAddress, m_pCurFrameBuffer->m_height, stride));

	u32 numPixels = (_endAddress - _startAddress) >> (m_pCurFrameBuffer->m_size - 1);
	if (numPixels / m_pCurFrameBuffer->m_width > max_height) {
		_endAddress = _startAddress + (max_height * stride);
		numPixels = (_endAddress - _startAddress) >> (m_pCurFrameBuffer->m_size - 1);
	}

	const u32 width = m_pCurFrameBuffer->m_width;
	const s32 x0 = 0;
	const s32 y0 = (_startAddress - m_pCurFrameBuffer->m_startAddress) / stride;
	const u32 y1 = (_endAddress - m_pCurFrameBuffer->m_startAddress) / stride;
	const u32 height = std::min(max_height, 1u + y1 - y0);

	const u8* pPixels = m_pCurFrameBuffer->readPixels(x0, y0, width, height, m_pCurFrameBuffer->m_size, _sync);
	frameBufferList().setCurrentDrawBuffer();
	if (pPixels == nullptr)
		return;

	bool shadowFused = false;
	if (m_pCurFrameBuffer->m_size == G_IM_SIZ_32b) {
		const u32 *ptr_src = (const u32*)pPixels;
		u32 *ptr_dst = (u32*)(RDRAM + _startAddress);
		writeRGBA32ToRdram(ptr_src, ptr_dst, width, height, numPixels, _startAddress, m_pCurFrameBuffer->m_startAddress, m_pCurFrameBuffer->m_size);
	} else if (m_pCurFrameBuffer->m_size == G_IM_SIZ_16b) {
		const u32 *ptr_src = (const u32*)pPixels;
		u16 *ptr_dst = (u16*)(RDRAM + _startAddress);
		m_blueNoiseIdx++;
		if (gDP.m_subscreen) {
			copyWhiteToRDRAM(m_pCurFrameBuffer);
			gDP.m_subscreen = false;
		} else {
			u16 * shadowDst = nullptr;
			const u32 fullHeight = cutHeight(m_pCurFrameBuffer->m_startAddress, m_pCurFrameBuffer->m_height, stride);
			const u32 fullBytes = stride * fullHeight;
			const bool canFuseShadow =
				_startAddress == m_pCurFrameBuffer->m_startAddress &&
				fullBytes > 0 &&
				(numPixels << 1) == fullBytes &&
				!(m_pCurFrameBuffer->isAuxiliary() && config.frameBufferEmulation.copyAuxToRDRAM == 0);
			if (canFuseShadow) {
				m_pCurFrameBuffer->m_cleared = false;
				m_pCurFrameBuffer->m_RdramCopy.resize(fullBytes);
				shadowDst = reinterpret_cast<u16*>(m_pCurFrameBuffer->m_RdramCopy.data());
				shadowFused = true;
			}
			writeRGBA16ToRdram(ptr_src, ptr_dst, shadowDst, width, height, numPixels, _startAddress, m_pCurFrameBuffer->m_startAddress, m_pCurFrameBuffer->m_size, m_blueNoiseIdx, m_pCurFrameBuffer->m_hasNonCopyDraw);
		}
	} else if (m_pCurFrameBuffer->m_size == G_IM_SIZ_8b) {
		u8 *ptr_src = (u8*)pPixels;
		u8 *ptr_dst = RDRAM + _startAddress;
		writeToRdram<u8, u8>(ptr_src, ptr_dst, &ColorBufferToRDRAM::_RGBAtoR8, dummyTester<u8>, 3, width, height, numPixels, _startAddress, m_pCurFrameBuffer->m_startAddress, m_pCurFrameBuffer->m_size);
	}

	m_pCurFrameBuffer->m_copiedToRdram = true;
	const u32 fullHeight = cutHeight(m_pCurFrameBuffer->m_startAddress, m_pCurFrameBuffer->m_height, stride);
	if (_startAddress == m_pCurFrameBuffer->m_startAddress &&
		fullHeight > 0 &&
		(numPixels << (m_pCurFrameBuffer->m_size - 1)) >= stride * fullHeight) {
		m_pCurFrameBuffer->m_fbInfoGpuDirty = false;
	}
	if (!shadowFused)
		m_pCurFrameBuffer->copyRdram();

	m_pCurFrameBuffer->cleanUp();

	gDP.changed |= CHANGED_SCISSOR;
}

void ColorBufferToRDRAM::copyToRDRAM(u32 _address, bool _sync, bool _force)
{
	if (!isMemoryWritable(RDRAM + _address, gDP.colorImage.width << gDP.colorImage.size >> 1))
		return;
	if (!_prepareCopy(_address))
		return;
	if (!_force && config.frameBufferEmulation.copyToRDRAM == Config::CopyToRDRAM::ctDisable && config.frameBufferEmulation.fbInfoDisabled != 0)
		return;

	const u32 numBytes = (m_pCurFrameBuffer->m_width*m_pCurFrameBuffer->m_height) << m_pCurFrameBuffer->m_size >> 1;
	_copy(m_pCurFrameBuffer->m_startAddress, m_pCurFrameBuffer->m_startAddress + numBytes, _sync);
}

void ColorBufferToRDRAM::copyToRDRAM(FrameBuffer * _pBuffer, bool _sync, bool _force)
{
	if (_pBuffer == nullptr)
		return;
	u32 startAddress = _pBuffer->m_startAddress;
	if (!isMemoryWritable(RDRAM + startAddress, _pBuffer->m_width << _pBuffer->m_size >> 1))
		return;
	if (!_prepareCopy(_pBuffer, startAddress))
		return;
	if (!_force && config.frameBufferEmulation.copyToRDRAM == Config::CopyToRDRAM::ctDisable && config.frameBufferEmulation.fbInfoDisabled != 0)
		return;

	const u32 numBytes = (m_pCurFrameBuffer->m_width*m_pCurFrameBuffer->m_height) << m_pCurFrameBuffer->m_size >> 1;
	_copy(m_pCurFrameBuffer->m_startAddress, m_pCurFrameBuffer->m_startAddress + numBytes, _sync);
}

void ColorBufferToRDRAM::copyAuxBatch(const std::vector<FrameBuffer*> & _buffers)
{
	if (_buffers.empty() || VI.width == 0)
		return;

	if (!Context::BlitFramebuffer || config.video.multisampling != 0 ||
		(config.frameBufferEmulation.copyToRDRAM == Config::CopyToRDRAM::ctDisable && config.frameBufferEmulation.fbInfoDisabled != 0)) {
		for (FrameBuffer * pBuf : _buffers)
			copyToRDRAM(pBuf, true);
		return;
	}

	struct BatchEntry {
		FrameBuffer * buf;
		u32 width;
		u32 height;
		u32 stride;
		u32 yOffset;
	};
	std::vector<BatchEntry> batch;
	batch.reserve(_buffers.size());
	std::vector<FrameBuffer*> fallback;

	u32 atlasW = 0;
	u32 totalH = 0;

	for (FrameBuffer * pBuf : _buffers) {
		if (pBuf == nullptr || pBuf->m_isOBScreen)
			continue;
		if (pBuf->m_width == 0 || pBuf->m_height == 0)
			continue;
		const u32 stride = pBuf->m_width << pBuf->m_size >> 1;
		if (!isMemoryWritable(RDRAM + pBuf->m_startAddress, stride))
			continue;
		const u32 maxH = std::min(static_cast<u32>(VI_GetMaxBufferHeight(pBuf->m_width)),
			cutHeight(pBuf->m_startAddress, pBuf->m_height, stride));
		if (maxH == 0)
			continue;

		const bool canBatch = (pBuf->m_size == G_IM_SIZ_16b || pBuf->m_size == G_IM_SIZ_32b) &&
			!pBuf->usesColorFbForReadback() &&
			pBuf->m_width <= 512 &&
			(totalH + maxH) <= 2048;
		if (!canBatch) {
			fallback.push_back(pBuf);
			continue;
		}
		batch.push_back({ pBuf, pBuf->m_width, maxH, stride, totalH });
		atlasW = std::max(atlasW, pBuf->m_width);
		totalH += maxH;
	}

	for (FrameBuffer * pBuf : fallback)
		copyToRDRAM(pBuf, true);

	if (batch.empty())
		return;
	if (batch.size() == 1 || !_ensureAuxAtlas(atlasW, totalH)) {
		for (const auto & e : batch)
			copyToRDRAM(e.buf, true);
		return;
	}

	// Phase 1: asynchronously blit all aux FBOs into one scratch atlas FBO.
	gfxContext.enable(enable::SCISSOR_TEST, false);
	gfxContext.bindFramebuffer(bufferTarget::DRAW_FRAMEBUFFER, m_auxAtlasFBO);
	gfxContext.invalidateFramebuffer(bufferTarget::DRAW_FRAMEBUFFER, false, true, false, false);
	for (const auto & e : batch) {
		Context::BlitFramebuffersParams blitParams;
		blitParams.readBuffer = e.buf->m_FBO;
		blitParams.drawBuffer = m_auxAtlasFBO;
		blitParams.srcX0 = 0;
		blitParams.srcY0 = 0;
		blitParams.srcX1 = static_cast<s32>(e.width);
		blitParams.srcY1 = static_cast<s32>(e.height);
		blitParams.dstX0 = 0;
		blitParams.dstY0 = static_cast<s32>(e.yOffset);
		blitParams.dstX1 = static_cast<s32>(e.width);
		blitParams.dstY1 = static_cast<s32>(e.yOffset + e.height);
		blitParams.mask = blitMask::COLOR_BUFFER;
		blitParams.filter = textureParameters::FILTER_NEAREST;
		gfxContext.blitFramebuffers(blitParams);
	}
	gfxContext.enable(enable::SCISSOR_TEST, true);

	// Phase 2: ONE synchronous glReadPixels for the entire batch.
	gfxContext.bindFramebuffer(bufferTarget::READ_FRAMEBUFFER, m_auxAtlasFBO);
	const u8 * pAtlasBytes = m_auxAtlasReader->readPixels(0, 0, atlasW, totalH, G_IM_SIZ_16b, true, false);
	frameBufferList().setCurrentDrawBuffer();
	if (pAtlasBytes == nullptr) {
		gDP.changed |= CHANGED_SCISSOR;
		return;
	}

	const u32 * pAtlasPixels = reinterpret_cast<const u32 *>(pAtlasBytes);
	for (const auto & e : batch) {
		FrameBuffer * pBuf = e.buf;
		m_pCurFrameBuffer = pBuf;
		const u32 numPixels = e.width * e.height;
		const u32 * pSrc = nullptr;
		if (e.width == atlasW) {
			pSrc = pAtlasPixels + static_cast<size_t>(e.yOffset) * atlasW;
		} else {
			m_auxAtlasTempRowBuf.resize(numPixels);
			for (u32 y = 0; y < e.height; ++y) {
				memcpy(m_auxAtlasTempRowBuf.data() + static_cast<size_t>(y) * e.width,
					pAtlasPixels + static_cast<size_t>(e.yOffset + y) * atlasW,
					static_cast<size_t>(e.width) * sizeof(u32));
			}
			pSrc = m_auxAtlasTempRowBuf.data();
		}

		bool shadowFused = false;
		if (pBuf->m_size == G_IM_SIZ_32b) {
			u32 * ptr_dst = reinterpret_cast<u32 *>(RDRAM + pBuf->m_startAddress);
			writeRGBA32ToRdram(pSrc, ptr_dst, e.width, e.height, numPixels, pBuf->m_startAddress, pBuf->m_startAddress, pBuf->m_size);
		} else {
			u16 * ptr_dst = reinterpret_cast<u16 *>(RDRAM + pBuf->m_startAddress);
			m_blueNoiseIdx++;
			if (gDP.m_subscreen) {
				copyWhiteToRDRAM(pBuf);
				gDP.m_subscreen = false;
			} else {
				u16 * shadowDst = nullptr;
				const u32 fullHeight = cutHeight(pBuf->m_startAddress, pBuf->m_height, e.stride);
				const u32 fullBytes = e.stride * fullHeight;
				if (fullBytes > 0 && (numPixels << 1) == fullBytes) {
					pBuf->m_cleared = false;
					pBuf->m_RdramCopy.resize(fullBytes);
					shadowDst = reinterpret_cast<u16 *>(pBuf->m_RdramCopy.data());
					shadowFused = true;
				}
				writeRGBA16ToRdram(pSrc, ptr_dst, shadowDst, e.width, e.height, numPixels, pBuf->m_startAddress, pBuf->m_startAddress, pBuf->m_size, m_blueNoiseIdx, pBuf->m_hasNonCopyDraw);
			}
		}

		pBuf->m_copiedToRdram = true;
		pBuf->m_fbInfoGpuDirty = false;
		if (!shadowFused)
			pBuf->copyRdram();
	}

	m_auxAtlasReader->cleanUp();
	gDP.changed |= CHANGED_SCISSOR;
}

void ColorBufferToRDRAM::copyChunkToRDRAM(u32 _startAddress)
{
	const u32 endAddress = (_startAddress & ~0xfff) + 0x1000;

	if (!isMemoryWritable(RDRAM + _startAddress, endAddress - _startAddress))
		return;
	if (!_prepareCopy(_startAddress))
		return;
	_copy(_startAddress, endAddress, true);
}


ColorBufferToRDRAM & ColorBufferToRDRAM::get()
{
	static ColorBufferToRDRAM cbCopy;
	return cbCopy;
}

void copyWhiteToRDRAM(FrameBuffer * _pBuffer)
{
	if (_pBuffer->m_size == G_IM_SIZ_32b) {
		u32 *ptr_dst = (u32*)(RDRAM + _pBuffer->m_startAddress);

		for (u32 y = 0; y < VI.height; ++y) {
			for (u32 x = 0; x < VI.width; ++x)
				ptr_dst[x + y*VI.width] = 0xFFFFFFFF;
		}
	} else {
		u16 *ptr_dst = (u16*)(RDRAM + _pBuffer->m_startAddress);

		for (u32 y = 0; y < VI.height; ++y) {
			for (u32 x = 0; x < VI.width; ++x) {
				ptr_dst[(x + y*VI.width) ^ 1] = 0xFFFF;
			}
		}
	}
	_pBuffer->m_copiedToRdram = true;
	_pBuffer->copyRdram();
}
