#include "RDRAMtoColorBuffer.h"

#include <FrameBufferInfo.h>
#include <FrameBuffer.h>
#include <Combiner.h>
#include <Textures.h>
#include <Config.h>
#include <Log.h>
#include <N64.h>
#include <VI.h>

#include <Graphics/Context.h>
#include <Graphics/Parameters.h>
#include <DisplayWindow.h>
#include <algorithm>

#ifdef __NEON_OPT
#include <arm_neon.h>
#endif

using namespace graphics;

RDRAMtoColorBuffer::RDRAMtoColorBuffer()
	: m_pTexture(nullptr)
	, m_pbuf(nullptr) {
}

RDRAMtoColorBuffer & RDRAMtoColorBuffer::get()
{
	static RDRAMtoColorBuffer toCB;
	return toCB;
}

void RDRAMtoColorBuffer::init()
{
	reset();
	const FramebufferTextureFormats & fbTexFormats = gfxContext.getFramebufferTextureFormats();

	m_pTexture = textureCache().addFrameBufferTexture(textureTarget::TEXTURE_2D);
	m_pTexture->format = G_IM_FMT_RGBA;
	m_pTexture->size = 2;
	m_pTexture->clampS = 1;
	m_pTexture->clampT = 1;
	m_pTexture->frameBufferTexture = CachedTexture::fbOneSample;
	m_pTexture->maskS = 0;
	m_pTexture->maskT = 0;
	m_pTexture->mirrorS = 0;
	m_pTexture->mirrorT = 0;
	m_pTexture->width = 640;
	m_pTexture->height = 580;
	m_pTexture->textureBytes = m_pTexture->width * m_pTexture->height * fbTexFormats.colorFormatBytes;

	m_pTexture->hdRatioS = 1.0f;
	m_pTexture->hdRatioT = 1.0f;

	Context::InitTextureParams initParams;
	initParams.handle = m_pTexture->name;
	initParams.width = m_pTexture->width;
	initParams.height = m_pTexture->height;
	initParams.internalFormat = fbTexFormats.colorInternalFormat;
	initParams.format = fbTexFormats.colorFormat;
	initParams.dataType = fbTexFormats.colorType;
	gfxContext.init2DTexture(initParams);

	Context::TexParameters setParams;
	setParams.handle = m_pTexture->name;
	setParams.target = textureTarget::TEXTURE_2D;
	setParams.textureUnitIndex = textureIndices::Tex[0];
	setParams.minFilter = textureParameters::FILTER_LINEAR;
	setParams.magFilter = textureParameters::FILTER_LINEAR;
	gfxContext.setTextureParameters(setParams);

	m_pbuf = (u8*)malloc(m_pTexture->textureBytes);
	if (m_pbuf == nullptr)
		LOG(LOG_ERROR, "RDRAMtoColorBuffer::init: failed to allocate %u bytes; "
			"copying from RDRAM will be disabled", m_pTexture->textureBytes);
}

void RDRAMtoColorBuffer::destroy()
{
	reset();
	if (m_pTexture != nullptr) {
		textureCache().removeFrameBufferTexture(m_pTexture);
		m_pTexture = nullptr;
	}
	free(m_pbuf);
	m_pbuf = nullptr;
	m_floatTempBuf.clear();
	m_floatTempBuf.shrink_to_fit();
}

void RDRAMtoColorBuffer::addAddress(u32 _address, u32 _size)
{
	FrameBuffer * pBuffer = frameBufferList().findBuffer(_address);
	if (pBuffer == nullptr || pBuffer->m_isDepthBuffer)
		return;

	// pixelSize is bytes per pixel, and it is zero for a 4bpp buffer, where a
	// pixel is half a byte. Only the modulo is undefined in that case; the
	// size comparison before it still short circuits correctly. Such a buffer
	// never reaches _copyFromRDRAM anyway, since copyFromRDRAM rejects
	// anything below G_IM_SIZ_16b, so ignoring the write is the right answer.
	const u32 pixelSize = 1 << pBuffer->m_size >> 1;
	if (pixelSize == 0)
		return;

	std::vector<u32> * pVec = nullptr;
	for (auto & pending : m_pendingWrites) {
		if (pending.pBuffer == pBuffer) {
			pVec = &pending.vecAddress;
			break;
		}
	}
	if (pVec == nullptr) {
		m_pendingWrites.push_back({ pBuffer, {} });
		pVec = &m_pendingWrites.back().vecAddress;
	}

	if (_size > pixelSize && (_address % pixelSize) == 0) {
		for (u32 offset = 0; offset < _size; offset += pixelSize) {
			const u32 pixelAddr = _address + offset;
			if (pixelAddr <= pBuffer->m_endAddress)
				pVec->push_back(pixelAddr);
		}
		gDP.colorImage.changed = TRUE;
		return;
	}
	if (_size != pixelSize && (_address % pixelSize) > 0)
		return;
	pVec->push_back(_address);
	gDP.colorImage.changed = TRUE;
}

void RDRAMtoColorBuffer::onBufferRemoved(const FrameBuffer * _pBuffer)
{
	if (_pBuffer == nullptr || m_pendingWrites.empty())
		return;
	m_pendingWrites.erase(
		std::remove_if(m_pendingWrites.begin(), m_pendingWrites.end(),
			[_pBuffer](const PendingWrites & pending) { return pending.pBuffer == _pBuffer; }),
		m_pendingWrites.end());
}

// Write the whole buffer
template <typename TSrc>
bool _copyBufferFromRdram(u32 _address, u32* _dst, u32(*converter)(TSrc _c, bool _bCFB), u32 _xor, u32 _x0, u32 _y0, u32 _width, u32 _height, bool _fullAlpha)
{
	if ((_address & 1) != 0)
		return false;
	TSrc * src = reinterpret_cast<TSrc*>(RDRAM + _address);
	const u32 bound = (RDRAMSize + 1 - _address) >> (sizeof(TSrc) / 2);
	TSrc col;
	u32 idx;
	u32 summ = 0;
	u32 dsty = 0;
	const u32 y1 = _y0 + _height;
	for (u32 y = _y0; y < y1; ++y) {
		for (u32 x = _x0; x < _width; ++x) {
			idx = (x + y *_width) ^ _xor;
			if (idx >= bound)
				break;
			col = src[idx];
			summ += col;
			_dst[x + dsty*_width] = converter(col, _fullAlpha);
		}
		++dsty;
	}

	return summ != 0;
}

// Write only pixels provided with FBWrite
template <typename TSrc>
bool _copyPixelsFromRdram(u32 _address, const std::vector<u32> & _vecAddress, u32* _dst, u32(*converter)(TSrc _c, bool _bCFB), u32 _xor, u32 _width, u32 _height, bool _fullAlpha)
{
	memset(_dst, 0, _width*_height*sizeof(u32));
	TSrc * src = reinterpret_cast<TSrc*>(RDRAM + _address);
	const u32 szPixel = sizeof(TSrc);
	const size_t numPixels = _vecAddress.size();
	TSrc col;
	u32 summ = 0;
	u32 idx, w, h;
	for (size_t i = 0; i < numPixels; ++i) {
		if (_vecAddress[i] < _address)
			continue;
		idx = (_vecAddress[i] - _address) / szPixel;
		w = idx % _width;
		h = idx / _width;
		if (h >= _height)
			continue;
		col = src[idx];
		summ += col;
		_dst[(w + h * _width) ^ _xor] = converter(col, _fullAlpha);
	}

	return summ != 0;
}

static
u32 RGBA16ToABGR32(u16 col, bool _fullAlpha)
{
	u32 r, g, b, a;
	r = ((col >> 11) & 31) << 3;
	g = ((col >> 6) & 31) << 3;
	b = ((col >> 1) & 31) << 3;
	if (_fullAlpha)
		a = 0xFF;
	else
		a = (col & 1) > 0 ? 0xFF : 0U;
	return ((a << 24) | (b << 16) | (g << 8) | r);
}

#ifdef __NEON_OPT
static bool _copyBuffer16FromRdramNEON(u32 _address, u32* _dst, u32 _x0, u32 _y0, u32 _width, u32 _height, bool _fullAlpha)
{
	if ((_address & 1) != 0)
		return false;
	const u16 * src = reinterpret_cast<const u16*>(RDRAM + _address);
	const u32 bound = (RDRAMSize + 1 - _address) >> 1;
	u32 summ = 0;
	uint32x4_t vSumm = vdupq_n_u32(0);
	const uint8x8_t vMaskF8 = vdup_n_u8(0xF8);
	const uint8x8_t vOne = vdup_n_u8(1);
	const uint8x8_t vFF = vdup_n_u8(0xFF);
	u32 dsty = 0;
	const u32 y1 = _y0 + _height;
	for (u32 y = _y0; y < y1; ++y, ++dsty) {
		const u32 srcRowBase = y * _width;
		u32 * dstRow = _dst + dsty * _width;
		u32 x = _x0;
		if (((srcRowBase + x) & 1) != 0 && x < _width) {
			const u32 idx = (srcRowBase + x) ^ 1;
			if (idx >= bound)
				continue;
			const u16 col = src[idx];
			summ += col;
			dstRow[x] = RGBA16ToABGR32(col, _fullAlpha);
			++x;
		}
		for (; x + 8 <= _width && srcRowBase + x + 8 <= bound; x += 8) {
			const uint16x8_t col = vrev32q_u16(vld1q_u16(src + srcRowBase + x));
			vSumm = vpadalq_u16(vSumm, col);
			const uint8x8_t r = vshl_n_u8(vmovn_u16(vshrq_n_u16(col, 11)), 3);
			const uint8x8_t g = vand_u8(vmovn_u16(vshrq_n_u16(col, 3)), vMaskF8);
			const uint8x8_t b = vand_u8(vmovn_u16(vshlq_n_u16(col, 2)), vMaskF8);
			const uint8x8_t a = _fullAlpha ? vFF : vtst_u8(vmovn_u16(col), vOne);
			const uint8x8x4_t out = {{ r, g, b, a }};
			vst4_u8(reinterpret_cast<u8*>(dstRow + x), out);
		}
		for (; x < _width; ++x) {
			const u32 idx = (srcRowBase + x) ^ 1;
			if (idx >= bound)
				break;
			const u16 col = src[idx];
			summ += col;
			dstRow[x] = RGBA16ToABGR32(col, _fullAlpha);
		}
	}
	summ += vgetq_lane_u32(vSumm, 0) + vgetq_lane_u32(vSumm, 1) +
		vgetq_lane_u32(vSumm, 2) + vgetq_lane_u32(vSumm, 3);
	return summ != 0;
}
#endif

static
u32 RGBA32ToABGR32(u32 col, bool _fullAlpha)
{
	u32 r, g, b, a;
	r = (col >> 24) & 0xff;
	g = (col >> 16) & 0xff;
	b = (col >> 8) & 0xff;
	if (_fullAlpha)
		a = 0xFF;
	else
		a = col & 0xFF;
	return ((a << 24) | (b << 16) | (g << 8) | r);
}

void RDRAMtoColorBuffer::_copyFromRDRAM(FrameBuffer * _pBuffer, const std::vector<u32> * _pVecAddress, u32 _height, bool _fullAlpha)
{
	Cleaner cleaner;

	// init() may have failed to allocate the staging buffer. Everything below
	// writes through it, either directly or as the source of the texture
	// upload, so there is nothing sensible to do without it.
	if (m_pbuf == nullptr || _pBuffer == nullptr)
		return;

	const u32 address = _pBuffer->m_startAddress;
	const u32 width = _pBuffer->m_width;
	const u32 height = _height;

	const u32 x0 = 0;
	const u32 y0 = 0;

	const bool bUseAlpha = !_fullAlpha && _pBuffer->m_changed;

	const FramebufferTextureFormats & fbTexFormats = gfxContext.getFramebufferTextureFormats();

	u32 * pDst = nullptr;

	//If not using float, the initial coversion will already be correct
	if (fbTexFormats.colorType == datatype::FLOAT) {
		const u32 initialDataSize = width * height * 4;
		if (m_floatTempBuf.size() < initialDataSize)
			m_floatTempBuf.resize(initialDataSize);
		pDst = reinterpret_cast<u32*>(m_floatTempBuf.data());
	} else {
		pDst = reinterpret_cast<u32*>(m_pbuf);
	}

	bool bCopy;
	if (_pVecAddress == nullptr || _pVecAddress->empty()) {
		if (_pBuffer->m_size == G_IM_SIZ_16b)
#ifdef __NEON_OPT
			bCopy = _copyBuffer16FromRdramNEON(address, pDst, x0, y0, width, height, _fullAlpha);
#else
			bCopy = _copyBufferFromRdram<u16>(address, pDst, RGBA16ToABGR32, 1, x0, y0, width, height, _fullAlpha);
#endif
		else
			bCopy = _copyBufferFromRdram<u32>(address, pDst, RGBA32ToABGR32, 0, x0, y0, width, height, _fullAlpha);
	} else {
		if (_pBuffer->m_size == G_IM_SIZ_16b)
			bCopy = _copyPixelsFromRdram<u16>(address, *_pVecAddress, pDst, RGBA16ToABGR32, 1, width, height, _fullAlpha);
		else
			bCopy = _copyPixelsFromRdram<u32>(address, *_pVecAddress, pDst, RGBA32ToABGR32, 0, width, height, _fullAlpha);
	}

	//Convert integer format to float
	if (fbTexFormats.colorType == datatype::FLOAT) {
		f32* floatData = reinterpret_cast<f32*>(m_pbuf);
		u8* byteData = m_floatTempBuf.data();
		const u32 widthPixels = width*4;
		for (unsigned int heightIndex = 0; heightIndex < height; ++heightIndex) {
			for (unsigned int widthIndex = 0; widthIndex < widthPixels; ++widthIndex) {
				u8& src = *(byteData + heightIndex*widthPixels + widthIndex);
				float& dst = *(floatData + heightIndex*widthPixels + widthIndex);
				dst = src/255.0f;
			}
		}
	}

	if (!FBInfo::fbInfo.isSupported()) {
		if (bUseAlpha && config.frameBufferEmulation.copyToRDRAM == Config::ctDisable) {
			u32 totalBytes = (width * height) << _pBuffer->m_size >> 1;
			if (address + totalBytes > RDRAMSize + 1)
				totalBytes = RDRAMSize + 1 - address;
			memset(RDRAM + address, 0, totalBytes);
		}
	}

	if (!bCopy)
		return;

	const u32 cycleType = gDP.otherMode.cycleType;
	gDP.otherMode.cycleType = G_CYC_COPY;
	CombinerInfo::get().setPolygonMode(DrawingState::TexRect);
	CombinerInfo::get().update();

	Context::UpdateTextureDataParams updateParams;
	updateParams.handle = m_pTexture->name;
	updateParams.textureUnitIndex = textureIndices::Tex[0];
	updateParams.width = width;
	updateParams.height = height;
	updateParams.format = fbTexFormats.colorFormat;
	updateParams.dataType = fbTexFormats.colorType;
	updateParams.data = m_pbuf;
	gfxContext.update2DTexture(updateParams);

	m_pTexture->scaleS = 1.0f / (float)m_pTexture->width;
	m_pTexture->scaleT = 1.0f / (float)m_pTexture->height;
	m_pTexture->shiftScaleS = 1.0f;
	m_pTexture->shiftScaleT = 1.0f;
	m_pTexture->offsetS = 0.0f;
	m_pTexture->offsetT = 0.0f;
	textureCache().activateTexture(0, m_pTexture);

	gDPTile tile0 = {0};
	gDPTile * pTile0 = gSP.textureTile[0];
	gSP.textureTile[0] = &tile0;

	gfxContext.enable(enable::BLEND, true);
	gfxContext.setBlending(blend::SRC_ALPHA, blend::ONE_MINUS_SRC_ALPHA);
	gfxContext.enable(enable::DEPTH_TEST, false);

	CombinerInfo::get().updateParameters();

	gfxContext.bindFramebuffer(bufferTarget::DRAW_FRAMEBUFFER, _pBuffer->m_FBO);

	gfxContext.enable(enable::SCISSOR_TEST, false);
	GraphicsDrawer::TexturedRectParams texRectParams((float)x0, (float)y0, (float)width, (float)height,
										 1.0f, 1.0f, 0, 0,
										 false, true, false, _pBuffer);
	dwnd().getDrawer().drawTexturedRect(texRectParams);
	gfxContext.enable(enable::SCISSOR_TEST, true);
	gDP.otherMode.cycleType = cycleType;

	frameBufferList().setCurrentDrawBuffer();

	gSP.textureTile[0] = pTile0;

	gDP.changed |= CHANGED_RENDERMODE | CHANGED_COMBINE;
}

void RDRAMtoColorBuffer::copyFromRDRAM(u32 _address, bool _bCFB)
{
	if (!m_pendingWrites.empty()) {
		auto pendingWrites = std::move(m_pendingWrites);
		m_pendingWrites.clear();
		for (const auto & pending : pendingWrites) {
			FrameBuffer * pBuffer = pending.pBuffer;
			if (pBuffer == nullptr || pBuffer->m_size < G_IM_SIZ_16b || pending.vecAddress.empty())
				continue;
			const u32 height = cutHeight(pBuffer->m_startAddress,
				pBuffer->m_startAddress == _address ?
					VI.real_height :
					VI_GetMaxBufferHeight(pBuffer->m_width),
				pBuffer->m_width << pBuffer->m_size >> 1);
			if (height == 0)
				continue;
			_copyFromRDRAM(pBuffer, &pending.vecAddress, height, _bCFB);
		}
		return;
	}

	if (!_bCFB && (config.frameBufferEmulation.copyFromRDRAM == 0 || FBInfo::fbInfo.isSupported()))
		return;

	FrameBuffer * pBuffer = frameBufferList().findBuffer(_address);
	if (pBuffer == nullptr || pBuffer->m_size < G_IM_SIZ_16b)
		return;

	const u32 height = cutHeight(pBuffer->m_startAddress,
		pBuffer->m_startAddress == _address ?
			VI.real_height :
			VI_GetMaxBufferHeight(pBuffer->m_width), pBuffer->m_width << pBuffer->m_size >> 1);
	if (height == 0)
		return;

	_copyFromRDRAM(pBuffer, nullptr, height, _bCFB);
}

void RDRAMtoColorBuffer::copyFromRDRAM(FrameBuffer * _pBuffer)
{
	if (_pBuffer == nullptr || _pBuffer->m_size < G_IM_SIZ_16b)
		return;
	const u32 height = cutHeight(_pBuffer->m_startAddress,
		VI_GetMaxBufferHeight(_pBuffer->m_width), _pBuffer->m_width << _pBuffer->m_size >> 1);
	if (height == 0)
		return;
	_copyFromRDRAM(_pBuffer, nullptr, height, true);
}

void RDRAMtoColorBuffer::reset()
{
	m_pendingWrites.clear();
}
