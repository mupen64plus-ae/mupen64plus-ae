#pragma once
#ifdef EGL
#include <array>
#include <memory>
#include <Graphics/ColorBufferReader.h>
#include <Graphics/OpenGLContext/GraphicBuffer/GraphicBufferWrapper.h>
#include "opengl_CachedFunctions.h"
#include "opengl_GLInfo.h"

#include <android/hardware_buffer.h>

namespace opengl {

struct NativeFenceState;

class ColorBufferReaderWithEGLImage : public graphics::ColorBufferReader
{
public:
	ColorBufferReaderWithEGLImage(CachedTexture * _pTexture,
		CachedBindTexture * _bindTexture,
		CachedBindFramebuffer * _bindFramebuffer,
		const GLInfo & _glInfo);
	~ColorBufferReaderWithEGLImage() override;

	const u8 * _readPixels(const ReadColorBufferParams& _params, u32& _heightOffset, u32& _stride,
		size_t& _gpuDataSize) override;

	graphics::ObjectHandle getDrawFramebuffer() const override;

	void cleanUp() override;

private:
	static constexpr u32 _maxBuffers = 3;

	struct BufferSlot {
		GraphicBufferWrapper hardwareBuffer;
		EGLImageKHR image = nullptr;
		GLuint texture = 0; // 0 for slot 0 (uses m_pTexture->name)
		GLuint fbo = 0;     // 0 for slot 0 (uses FrameBuffer::m_ColorBufferFBO)
		std::shared_ptr<NativeFenceState> nativeFence;
		GLsync glFence = nullptr;
		bool initialized = false;
		bool hasData = false;
	};

	void _initBuffers();
	void _destroySlot(BufferSlot& _slot);
	void _clearSlotFence(BufferSlot& _slot);
	void _recordFence(BufferSlot& _slot);
	void _waitForSlotFence(BufferSlot& _slot);
	void _waitGlFenceOrFinish();
	const u8 * _readPixelsFallback(const ReadColorBufferParams& _params, u32& _heightOffset, u32& _stride,
		size_t& _gpuDataSize);

	CachedBindTexture * m_bindTexture;
	CachedBindFramebuffer * m_bindFramebuffer;
	std::array<BufferSlot, _maxBuffers> m_slots;
	uint64_t m_usage;
	u32 m_numBuffers;
	u32 m_writeIndex;
	s32 m_lockedIndex;
	bool m_useNativeFence;
	bool m_useGlFence;
	bool m_eglImageFramebuffer;
	bool m_isGLES2;
};

}

#endif //EGL
