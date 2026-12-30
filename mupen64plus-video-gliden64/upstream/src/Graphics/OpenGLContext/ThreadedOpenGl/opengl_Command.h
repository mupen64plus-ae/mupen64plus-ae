#pragma once

#include <cstddef>
#include <cstdint>
#include "RingBufferPool.h"

namespace opengl {

	constexpr size_t alignCommandSize(size_t _size)
	{
		return (_size + 7u) & ~static_cast<size_t>(7u);
	}

	constexpr size_t INLINE_PAYLOAD_MAX = 4096;

	enum CommandFlags : uint16_t {
		CMD_FLAG_NONE = 0,
		CMD_FLAG_IS_GL = 1u << 0,
		CMD_FLAG_LOG_IF_SYNCED = 1u << 1,
	};

	enum class CommandOpcode : uint16_t {
		BlendFunc,
		BlendFuncSeparate,
		PixelStorei,
		ClearColor,
		CullFace,
		DepthFunc,
		DepthMask,
		Disable,
		Enable,
		Disablei,
		Enablei,
		PolygonOffset,
		Scissor,
		Viewport,
		BindTexture,
		TexImage2D,
		TexParameteri,
		GetIntegerv,
		GetString,
		ReadPixels,
		ReadPixelsAsync,
		TexSubImage2D,
		DrawArrays,
		DrawArraysUnbuffered,
		GetError,
		DrawElementsUnbuffered,
		LineWidth,
		Clear,
		ClearBufferfv,
		GetFloatv,
		DeleteTextures,
		GenTextures,
		TexParameterf,
		ActiveTexture,
		BlendColor,
		ReadBuffer,
		CreateShader,
		CompileShader,
		ShaderSource,
		CreateProgram,
		AttachShader,
		LinkProgram,
		MaxShaderCompilerThreads,
		UseProgram,
		GetUniformLocation,
		Uniform1i,
		Uniform1f,
		Uniform2f,
		Uniform2i,
		Uniform4i,
		Uniform4f,
		Uniform3fv,
		Uniform4fv,
		DetachShader,
		DeleteShader,
		DeleteProgram,
		GetProgramInfoLog,
		GetShaderInfoLog,
		GetShaderiv,
		GetProgramiv,
		EnableVertexAttribArray,
		DisableVertexAttribArray,
		VertexAttribPointerBuffered,
		VertexAttribPointerUnbuffered,
		BindAttribLocation,
		VertexAttrib1f,
		VertexAttrib4f,
		VertexAttrib4fv,
		DepthRangef,
		ClearDepthf,
		DrawBuffers,
		GenFramebuffers,
		BindFramebuffer,
		DeleteFramebuffers,
		FramebufferTexture2D,
		TexImage2DMultisample,
		TexStorage2DMultisample,
		GenRenderbuffers,
		BindRenderbuffer,
		RenderbufferStorage,
		DeleteRenderbuffers,
		FramebufferRenderbuffer,
		CheckFramebufferStatus,
		BlitFramebuffer,
		GenVertexArrays,
		BindVertexArray,
		DeleteVertexArrays,
		GenBuffers,
		BindBuffer,
		BufferData,
		MapBuffer,
		MapBufferRange,
		MapBufferRangeWriteAsync,
		MapBufferRangeReadAsync,
		UnmapBufferAsync,
		DeleteBuffers,
		BindImageTexture,
		MemoryBarrier,
		TextureBarrier,
		TextureBarrierNV,
		GetStringi,
		InvalidateFramebuffer,
		BufferStorage,
		FenceSync,
		ClientWaitSync,
		DeleteSync,
		GetUniformBlockIndex,
		UniformBlockBinding,
		GetActiveUniformBlockiv,
		GetUniformIndices,
		GetActiveUniformsiv,
		BindBufferBase,
		BindBufferRange,
		BufferSubData,
		GetProgramBinary,
		ProgramBinary,
		ProgramParameteri,
		TexStorage2D,
		TextureStorage2D,
		TextureSubImage2D,
		TextureStorage2DMultisample,
		TextureParameteri,
		TextureParameterf,
		CreateTextures,
		CreateBuffers,
		CreateFramebuffers,
		NamedFramebufferTexture,
		DrawRangeElementsBaseVertex,
		FlushMappedBufferRange,
		Finish,
		Flush,
		CopyTexImage2D,
		DebugMessageCallback,
		DebugMessageControl,
		EGLImageTargetTexture2DOES,
		EGLImageTargetRenderbufferStorageOES,
		Shutdown,
#if defined(OS_ANDROID)
		EglGetNativeClientBufferANDROID,
#ifdef EGL
		EglCreateNativeFenceFD,
#endif
#endif
#ifdef MUPENPLUSAPI
		CoreVideoInit,
		CoreVideoQuit,
		CoreVideoSetVideoMode,
		CoreVideoSetVideoModeWithRate,
		CoreVideoGLSetAttribute,
		CoreVideoGLGetAttribute,
		CoreVideoGLSwapBuffers,
#else
		WindowsStart,
		WindowsStop,
		WindowsSwapBuffers,
#endif
	};

	struct CommandHeader {
		CommandOpcode opcode;
		uint16_t flags;
		uint32_t size;
	};
	static_assert(sizeof(CommandHeader) == 8, "CommandHeader must be 8 bytes aligned");

	struct PayloadRef {
		uint32_t inlineBytes = 0;
		PoolBufferPointer poolPtr;

		size_t getSize() const
		{
			return inlineBytes > 0 ? static_cast<size_t>(inlineBytes) : poolPtr.getSize();
		}
	};

	struct CommandBatch {
		static constexpr size_t CAPACITY = 64 * 1024;
		alignas(16) char data[CAPACITY];
		size_t used = 0;
		bool notifySync = false;

		void reset()
		{
			used = 0;
			notifySync = false;
		}
	};

	class OpenGlCommand {
	public:
		static RingBufferPool m_ringBufferPool;

		static const char* resolvePayload(const void* _cmdBase, size_t _inlineOffset, const PayloadRef& _ref)
		{
			if (_ref.inlineBytes > 0) {
				return reinterpret_cast<const char*>(_cmdBase) + _inlineOffset;
			}
			return m_ringBufferPool.getBufferFromPool(_ref.poolPtr);
		}

		static void releasePayload(const PayloadRef& _ref)
		{
			if (_ref.inlineBytes == 0) {
				m_ringBufferPool.removeBufferFromPool(_ref.poolPtr);
			}
		}

#ifdef GL_DEBUG
		static const char* getCommandName(CommandOpcode _opcode);
#endif
	};

}
