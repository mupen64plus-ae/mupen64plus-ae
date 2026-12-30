#if defined(EGL) && defined(OS_ANDROID)

#include <algorithm>
#include <Config.h>
#include <GBI.h>
#include <Graphics/Context.h>
#include "opengl_ColorBufferReaderWithEGLImage.h"

using namespace opengl;
using namespace graphics;

ColorBufferReaderWithEGLImage::ColorBufferReaderWithEGLImage(CachedTexture *_pTexture,
	CachedBindTexture *_bindTexture,
	CachedBindFramebuffer *_bindFramebuffer,
	const GLInfo &_glInfo)
	: graphics::ColorBufferReader(_pTexture)
	, m_bindTexture(_bindTexture)
	, m_bindFramebuffer(_bindFramebuffer)
	, m_usage(AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN | AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT | AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE)
	, m_numBuffers(1)
	, m_writeIndex(0)
	, m_lockedIndex(-1)
	, m_useNativeFence(_glInfo.eglNativeFenceSync)
	, m_useGlFence(!_glInfo.isGLES2 && IS_GL_FUNCTION_VALID(FenceSync) && IS_GL_FUNCTION_VALID(ClientWaitSync) && IS_GL_FUNCTION_VALID(DeleteSync))
	, m_eglImageFramebuffer(_glInfo.eglImageFramebuffer)
	, m_isGLES2(_glInfo.isGLES2)
{
	_initBuffers();
}

ColorBufferReaderWithEGLImage::~ColorBufferReaderWithEGLImage()
{
	cleanUp();

	for (u32 i = 0; i < _maxBuffers; ++i) {
		_destroySlot(m_slots[i]);
	}
}

void ColorBufferReaderWithEGLImage::_clearSlotFence(BufferSlot& _slot)
{
	_slot.nativeFence.reset();
	if (_slot.glFence != nullptr) {
		glDeleteSync(_slot.glFence);
		_slot.glFence = nullptr;
	}
}

void ColorBufferReaderWithEGLImage::_destroySlot(BufferSlot& _slot)
{
	_clearSlotFence(_slot);

	if (_slot.fbo != 0) {
		glDeleteFramebuffers(1, &_slot.fbo);
		_slot.fbo = 0;
		if (m_bindFramebuffer != nullptr)
			m_bindFramebuffer->reset();
	}

	if (_slot.texture != 0) {
		if (m_bindTexture != nullptr)
			m_bindTexture->invalidate(ObjectHandle(_slot.texture));
		glDeleteTextures(1, &_slot.texture);
		_slot.texture = 0;
	}

	if (_slot.image != nullptr) {
		eglDestroyImageKHR(eglGetDisplay(EGL_DEFAULT_DISPLAY), _slot.image);
		_slot.image = nullptr;
	}

	_slot.hardwareBuffer.release();
	_slot.initialized = false;
	_slot.hasData = false;
}

void ColorBufferReaderWithEGLImage::_initBuffers()
{
	if (m_isGLES2) {
		m_numBuffers = 1;
	} else {
		m_numBuffers = std::min(_maxBuffers, std::max(1u, config.frameBufferEmulation.copyToRDRAM));
	}

	AHardwareBuffer_Desc bufferDesc{
		m_pTexture->width,
		m_pTexture->height,
		1,
		AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM,
		m_usage,
		0,
		0
	};

	const EGLint eglImgAttrs[] = { EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE, EGL_NONE };
	const GLenum texTarget = GLenum(textureTarget::TEXTURE_EXTERNAL);
	const GLenum fbTexTarget = m_eglImageFramebuffer ? texTarget : GLenum(textureTarget::TEXTURE_2D);

	u32 initializedCount = 0;
	for (u32 i = 0; i < m_numBuffers; ++i) {
		BufferSlot& slot = m_slots[i];

		if (!slot.hardwareBuffer.allocate(&bufferDesc)) {
			break;
		}

		EGLClientBuffer clientBuffer = slot.hardwareBuffer.getClientBuffer();
		if (clientBuffer == nullptr) {
			_destroySlot(slot);
			break;
		}

		slot.image = eglCreateImageKHR(eglGetDisplay(EGL_DEFAULT_DISPLAY), EGL_NO_CONTEXT,
			EGL_NATIVE_BUFFER_ANDROID, clientBuffer, eglImgAttrs);
		if (slot.image == nullptr) {
			_destroySlot(slot);
			break;
		}

		if (i == 0) {
			m_bindTexture->bind(graphics::Parameter(0), textureTarget::TEXTURE_EXTERNAL, m_pTexture->name);
			glEGLImageTargetTexture2DOES(texTarget, slot.image);
			m_bindTexture->bind(graphics::Parameter(0), textureTarget::TEXTURE_EXTERNAL, ObjectHandle());
		} else {
			glGenTextures(1, &slot.texture);
			m_bindTexture->bind(graphics::Parameter(0), textureTarget::TEXTURE_EXTERNAL, ObjectHandle(slot.texture));
			glEGLImageTargetTexture2DOES(texTarget, slot.image);
			glTexParameteri(texTarget, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
			glTexParameteri(texTarget, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
			m_bindTexture->bind(graphics::Parameter(0), textureTarget::TEXTURE_EXTERNAL, ObjectHandle());

			glGenFramebuffers(1, &slot.fbo);
			m_bindFramebuffer->bind(bufferTarget::DRAW_FRAMEBUFFER, ObjectHandle(slot.fbo));
			glFramebufferTexture2D(GL_DRAW_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, fbTexTarget, slot.texture, 0);
			const GLenum status = glCheckFramebufferStatus(GL_DRAW_FRAMEBUFFER);
			m_bindFramebuffer->bind(bufferTarget::DRAW_FRAMEBUFFER, ObjectHandle::defaultFramebuffer);
			if (status != GL_FRAMEBUFFER_COMPLETE) {
				_destroySlot(slot);
				break;
			}
		}

		slot.initialized = true;
		++initializedCount;
	}

	m_numBuffers = std::max(1u, initializedCount);
	m_writeIndex = 0;
}

ObjectHandle ColorBufferReaderWithEGLImage::getDrawFramebuffer() const
{
	if (m_writeIndex > 0 && m_writeIndex < m_numBuffers && m_slots[m_writeIndex].fbo != 0)
		return ObjectHandle(m_slots[m_writeIndex].fbo);
	return ObjectHandle::null;
}

void ColorBufferReaderWithEGLImage::_waitGlFenceOrFinish()
{
	if (m_useGlFence) {
		GLsync fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
		if (fence != nullptr) {
			glClientWaitSync(fence, GL_SYNC_FLUSH_COMMANDS_BIT, GL_TIMEOUT_IGNORED);
			glDeleteSync(fence);
			return;
		}
	}
	glFinish();
}

void ColorBufferReaderWithEGLImage::_recordFence(BufferSlot& _slot)
{
	_clearSlotFence(_slot);

	if (m_useNativeFence) {
		_slot.nativeFence = std::make_shared<NativeFenceState>();
		FunctionWrapper::ewrCreateNativeFenceFDAsync(_slot.nativeFence);
	} else if (m_useGlFence) {
		_slot.glFence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
		glFlush();
	}
}

void ColorBufferReaderWithEGLImage::_waitForSlotFence(BufferSlot& _slot)
{
	if (_slot.nativeFence) {
		auto fence = std::move(_slot.nativeFence);
		if (!fence->waitAndConsume()) {
			_waitGlFenceOrFinish();
		}
		return;
	}

	if (_slot.glFence != nullptr) {
		glClientWaitSync(_slot.glFence, GL_SYNC_FLUSH_COMMANDS_BIT, GL_TIMEOUT_IGNORED);
		glDeleteSync(_slot.glFence);
		_slot.glFence = nullptr;
		return;
	}

	if (!m_useNativeFence && !m_useGlFence) {
		glFinish();
	}
}

const u8 * ColorBufferReaderWithEGLImage::_readPixelsFallback(const ReadColorBufferParams& _params, u32& _heightOffset,
	u32& _stride, size_t& _gpuDataSize)
{
	const GLenum format = GLenum(_params.colorFormat);
	const GLenum type = GLenum(_params.colorType);

	const size_t rowBytes = static_cast<size_t>(m_pTexture->width) * _params.colorFormatBytes;
	u32 readHeight = _params.height;
	if (rowBytes != 0) {
		const u32 maxRows = static_cast<u32>(m_pixelData.size() / rowBytes);
		readHeight = std::min(readHeight, maxRows);
	} else {
		readHeight = 0;
	}

	if (readHeight == 0)
		return nullptr;

	u8* gpuData = m_pixelData.data();
	glReadPixels(_params.x0, _params.y0, m_pTexture->width, readHeight, format, type, gpuData);
	_heightOffset = 0;
	_stride = m_pTexture->width;
	_gpuDataSize = static_cast<size_t>(readHeight) * rowBytes;
	return gpuData;
}

const u8 * ColorBufferReaderWithEGLImage::_readPixels(const ReadColorBufferParams& _params, u32& _heightOffset,
	u32& _stride, size_t& _gpuDataSize)
{
	if (m_lockedIndex >= 0) {
		cleanUp();
	}

	// Auxiliary buffers (including 8-bit R8 buffers) are not blitted into
	// m_ColorBufferFBO, so read them directly from the bound READ_FRAMEBUFFER.
	if (!_params.useColorFb || _params.colorFormatBytes != 4 || !m_slots[m_writeIndex].initialized) {
		return _readPixelsFallback(_params, _heightOffset, _stride, _gpuDataSize);
	}

	BufferSlot& writeSlot = m_slots[m_writeIndex];
	u32 readIndex = m_writeIndex;

	if (_params.sync) {
		_recordFence(writeSlot);
		writeSlot.hasData = true;
		_waitForSlotFence(writeSlot);
		if (m_numBuffers > 1) {
			m_writeIndex = (m_writeIndex + 1) % m_numBuffers;
		}
	} else {
		if (m_numBuffers > 1) {
			_recordFence(writeSlot);
			writeSlot.hasData = true;
			m_writeIndex = (m_writeIndex + 1) % m_numBuffers;
			readIndex = m_writeIndex;

			BufferSlot& readSlot = m_slots[readIndex];
			if (!readSlot.initialized || !readSlot.hasData) {
				return nullptr;
			}
			_waitForSlotFence(readSlot);
		} else {
			// Single-buffer async (GLES2 or copyToRDRAM == ctDisable with hack_subscreen)
			writeSlot.hasData = true;
			if (m_useNativeFence || m_useGlFence) {
				_recordFence(writeSlot);
				_waitForSlotFence(writeSlot);
			}
		}
	}

	BufferSlot& readSlot = m_slots[readIndex];

	const s32 texWidth = static_cast<s32>(m_pTexture->width);
	const s32 texHeight = static_cast<s32>(m_pTexture->height);
	const s32 left = std::clamp(_params.x0, 0, texWidth);
	const s32 top = std::clamp(_params.y0, 0, texHeight);
	const s32 right = static_cast<s32>(std::min<s64>(static_cast<s64>(left) + _params.width, texWidth));
	const s32 bottom = static_cast<s32>(std::min<s64>(static_cast<s64>(top) + _params.height, texHeight));
	if (right <= left || bottom <= top) {
		return nullptr;
	}

	const ARect lockRect{ left, top, right, bottom };
	void* gpuData = nullptr;
	if (!readSlot.hardwareBuffer.lock(AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN, &lockRect, &gpuData)) {
		// Retry without rect in case a driver rejects sub-rect CPU_READ locks.
		if (!readSlot.hardwareBuffer.lock(AHARDWAREBUFFER_USAGE_CPU_READ_OFTEN, nullptr, &gpuData)) {
			return _params.sync ? _readPixelsFallback(_params, _heightOffset, _stride, _gpuDataSize) : nullptr;
		}
	}

	m_lockedIndex = static_cast<s32>(readIndex);
	_heightOffset = static_cast<u32>(top);
	_stride = readSlot.hardwareBuffer.getStride();
	// The buffer was allocated in _initBuffers as
	// texture width x texture height, AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM,
	// and the driver reports its row length as the stride.
	const size_t xOffsetBytes = static_cast<size_t>(left) * 4;
	const size_t totalBytes = static_cast<size_t>(_stride) * m_pTexture->height * 4;
	if (xOffsetBytes >= totalBytes) {
		cleanUp();
		return nullptr;
	}
	_gpuDataSize = totalBytes - xOffsetBytes;

	return reinterpret_cast<const u8*>(gpuData) + xOffsetBytes;
}

void ColorBufferReaderWithEGLImage::cleanUp()
{
	if (m_lockedIndex >= 0 && static_cast<u32>(m_lockedIndex) < _maxBuffers) {
		m_slots[m_lockedIndex].hardwareBuffer.unlock();
		m_lockedIndex = -1;
	}
}

#endif // EGL
