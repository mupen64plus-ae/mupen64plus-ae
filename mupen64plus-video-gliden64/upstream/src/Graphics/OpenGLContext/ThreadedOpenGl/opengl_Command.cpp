#include "opengl_Command.h"

namespace opengl {

	// Max memory pool size for large payloads that exceed INLINE_PAYLOAD_MAX
	RingBufferPool OpenGlCommand::m_ringBufferPool(1024 * 1024 * 200);

#ifdef GL_DEBUG
	const char* OpenGlCommand::getCommandName(CommandOpcode _opcode)
	{
		switch (_opcode) {
		case CommandOpcode::BlendFunc: return "glBlendFunc";
		case CommandOpcode::BlendFuncSeparate: return "glBlendFuncSeparate";
		case CommandOpcode::PixelStorei: return "glPixelStorei";
		case CommandOpcode::ClearColor: return "glClearColor";
		case CommandOpcode::CullFace: return "glCullFace";
		case CommandOpcode::DepthFunc: return "glDepthFunc";
		case CommandOpcode::DepthMask: return "glDepthMask";
		case CommandOpcode::Disable: return "glDisable";
		case CommandOpcode::Enable: return "glEnable";
		case CommandOpcode::Disablei: return "glDisablei";
		case CommandOpcode::Enablei: return "glEnablei";
		case CommandOpcode::PolygonOffset: return "glPolygonOffset";
		case CommandOpcode::Scissor: return "glScissor";
		case CommandOpcode::Viewport: return "glViewport";
		case CommandOpcode::BindTexture: return "glBindTexture";
		case CommandOpcode::TexImage2D: return "glTexImage2D";
		case CommandOpcode::TexParameteri: return "glTexParameteri";
		case CommandOpcode::GetIntegerv: return "glGetIntegerv";
		case CommandOpcode::GetString: return "glGetString";
		case CommandOpcode::ReadPixels: return "glReadPixels";
		case CommandOpcode::ReadPixelsAsync: return "glReadPixelsAsync";
		case CommandOpcode::TexSubImage2D: return "glTexSubImage2D";
		case CommandOpcode::DrawArrays: return "glDrawArrays";
		case CommandOpcode::DrawArraysUnbuffered: return "glDrawArraysUnbuffered";
		case CommandOpcode::GetError: return "glGetError";
		case CommandOpcode::DrawElementsUnbuffered: return "glDrawElementsUnbuffered";
		case CommandOpcode::LineWidth: return "glLineWidth";
		case CommandOpcode::Clear: return "glClear";
		case CommandOpcode::ClearBufferfv: return "glClearBufferfv";
		case CommandOpcode::GetFloatv: return "glGetFloatv";
		case CommandOpcode::DeleteTextures: return "glDeleteTextures";
		case CommandOpcode::GenTextures: return "glGenTextures";
		case CommandOpcode::TexParameterf: return "glTexParameterf";
		case CommandOpcode::ActiveTexture: return "glActiveTexture";
		case CommandOpcode::BlendColor: return "glBlendColor";
		case CommandOpcode::ReadBuffer: return "glReadBuffer";
		case CommandOpcode::CreateShader: return "glCreateShader";
		case CommandOpcode::CompileShader: return "glCompileShader";
		case CommandOpcode::ShaderSource: return "glShaderSource";
		case CommandOpcode::CreateProgram: return "glCreateProgram";
		case CommandOpcode::AttachShader: return "glAttachShader";
		case CommandOpcode::LinkProgram: return "glLinkProgram";
		case CommandOpcode::MaxShaderCompilerThreads: return "glMaxShaderCompilerThreads";
		case CommandOpcode::UseProgram: return "glUseProgram";
		case CommandOpcode::GetUniformLocation: return "glGetUniformLocation";
		case CommandOpcode::Uniform1i: return "glUniform1i";
		case CommandOpcode::Uniform1f: return "glUniform1f";
		case CommandOpcode::Uniform2f: return "glUniform2f";
		case CommandOpcode::Uniform2i: return "glUniform2i";
		case CommandOpcode::Uniform4i: return "glUniform4i";
		case CommandOpcode::Uniform4f: return "glUniform4f";
		case CommandOpcode::Uniform3fv: return "glUniform3fv";
		case CommandOpcode::Uniform4fv: return "glUniform4fv";
		case CommandOpcode::DetachShader: return "glDetachShader";
		case CommandOpcode::DeleteShader: return "glDeleteShader";
		case CommandOpcode::DeleteProgram: return "glDeleteProgram";
		case CommandOpcode::GetProgramInfoLog: return "glGetProgramInfoLog";
		case CommandOpcode::GetShaderInfoLog: return "glGetShaderInfoLog";
		case CommandOpcode::GetShaderiv: return "glGetShaderiv";
		case CommandOpcode::GetProgramiv: return "glGetProgramiv";
		case CommandOpcode::EnableVertexAttribArray: return "glEnableVertexAttribArray";
		case CommandOpcode::DisableVertexAttribArray: return "glDisableVertexAttribArray";
		case CommandOpcode::VertexAttribPointerBuffered: return "glVertexAttribPointer";
		case CommandOpcode::VertexAttribPointerUnbuffered: return "glVertexAttribPointer";
		case CommandOpcode::BindAttribLocation: return "glBindAttribLocation";
		case CommandOpcode::VertexAttrib1f: return "glVertexAttrib1f";
		case CommandOpcode::VertexAttrib4f: return "glVertexAttrib4f";
		case CommandOpcode::VertexAttrib4fv: return "glVertexAttrib4fv";
		case CommandOpcode::DepthRangef: return "glDepthRangef";
		case CommandOpcode::ClearDepthf: return "glClearDepthf";
		case CommandOpcode::DrawBuffers: return "glDrawBuffers";
		case CommandOpcode::GenFramebuffers: return "glGenFramebuffers";
		case CommandOpcode::BindFramebuffer: return "glBindFramebuffer";
		case CommandOpcode::DeleteFramebuffers: return "glDeleteFramebuffers";
		case CommandOpcode::FramebufferTexture2D: return "glFramebufferTexture2D";
		case CommandOpcode::TexImage2DMultisample: return "glTexImage2DMultisample";
		case CommandOpcode::TexStorage2DMultisample: return "glTexStorage2DMultisample";
		case CommandOpcode::GenRenderbuffers: return "glGenRenderbuffers";
		case CommandOpcode::BindRenderbuffer: return "glBindRenderbuffer";
		case CommandOpcode::RenderbufferStorage: return "glRenderbufferStorage";
		case CommandOpcode::DeleteRenderbuffers: return "glDeleteRenderbuffers";
		case CommandOpcode::FramebufferRenderbuffer: return "glFramebufferRenderbuffer";
		case CommandOpcode::CheckFramebufferStatus: return "glCheckFramebufferStatus";
		case CommandOpcode::BlitFramebuffer: return "glBlitFramebuffer";
		case CommandOpcode::GenVertexArrays: return "glGenVertexArrays";
		case CommandOpcode::BindVertexArray: return "glBindVertexArray";
		case CommandOpcode::DeleteVertexArrays: return "glDeleteVertexArrays";
		case CommandOpcode::GenBuffers: return "glGenBuffers";
		case CommandOpcode::BindBuffer: return "glBindBuffer";
		case CommandOpcode::BufferData: return "glBufferData";
		case CommandOpcode::MapBuffer: return "glMapBuffer";
		case CommandOpcode::MapBufferRange: return "glMapBufferRange";
		case CommandOpcode::MapBufferRangeWriteAsync: return "glMapBufferRangeWriteAsync";
		case CommandOpcode::MapBufferRangeReadAsync: return "glMapBufferRangeReadAsync";
		case CommandOpcode::UnmapBufferAsync: return "glUnmapBuffer";
		case CommandOpcode::DeleteBuffers: return "glDeleteBuffers";
		case CommandOpcode::BindImageTexture: return "glBindImageTexture";
		case CommandOpcode::MemoryBarrier: return "glMemoryBarrier";
		case CommandOpcode::TextureBarrier: return "glTextureBarrier";
		case CommandOpcode::TextureBarrierNV: return "glTextureBarrierNV";
		case CommandOpcode::GetStringi: return "glGetStringi";
		case CommandOpcode::InvalidateFramebuffer: return "glInvalidateFramebuffer";
		case CommandOpcode::BufferStorage: return "glBufferStorage";
		case CommandOpcode::FenceSync: return "glFenceSync";
		case CommandOpcode::ClientWaitSync: return "glClientWaitSync";
		case CommandOpcode::DeleteSync: return "glDeleteSync";
		case CommandOpcode::GetUniformBlockIndex: return "glGetUniformBlockIndex";
		case CommandOpcode::UniformBlockBinding: return "glUniformBlockBinding";
		case CommandOpcode::GetActiveUniformBlockiv: return "glGetActiveUniformBlockiv";
		case CommandOpcode::GetUniformIndices: return "glGetUniformIndices";
		case CommandOpcode::GetActiveUniformsiv: return "glGetActiveUniformsiv";
		case CommandOpcode::BindBufferBase: return "glBindBufferBase";
		case CommandOpcode::BindBufferRange: return "glBindBufferRange";
		case CommandOpcode::BufferSubData: return "glBufferSubData";
		case CommandOpcode::GetProgramBinary: return "glGetProgramBinary";
		case CommandOpcode::ProgramBinary: return "glProgramBinary";
		case CommandOpcode::ProgramParameteri: return "glProgramParameteri";
		case CommandOpcode::TexStorage2D: return "glTexStorage2D";
		case CommandOpcode::TextureStorage2D: return "glTextureStorage2D";
		case CommandOpcode::TextureSubImage2D: return "glTextureSubImage2D";
		case CommandOpcode::TextureStorage2DMultisample: return "glTextureStorage2DMultisample";
		case CommandOpcode::TextureParameteri: return "glTextureParameteri";
		case CommandOpcode::TextureParameterf: return "glTextureParameterf";
		case CommandOpcode::CreateTextures: return "glCreateTextures";
		case CommandOpcode::CreateBuffers: return "glCreateBuffers";
		case CommandOpcode::CreateFramebuffers: return "glCreateFramebuffers";
		case CommandOpcode::NamedFramebufferTexture: return "glNamedFramebufferTexture";
		case CommandOpcode::DrawRangeElementsBaseVertex: return "glDrawRangeElementsBaseVertex";
		case CommandOpcode::FlushMappedBufferRange: return "glFlushMappedBufferRange";
		case CommandOpcode::Finish: return "glFinish";
		case CommandOpcode::Flush: return "glFlush";
		case CommandOpcode::CopyTexImage2D: return "glCopyTexImage2D";
		case CommandOpcode::DebugMessageCallback: return "glDebugMessageCallback";
		case CommandOpcode::DebugMessageControl: return "glDebugMessageControl";
		case CommandOpcode::EGLImageTargetTexture2DOES: return "glEGLImageTargetTexture2DOES";
		case CommandOpcode::EGLImageTargetRenderbufferStorageOES: return "glEGLImageTargetRenderbufferStorageOES";
		case CommandOpcode::Shutdown: return "Shutdown";
#if defined(OS_ANDROID)
		case CommandOpcode::EglGetNativeClientBufferANDROID: return "eglGetNativeClientBufferANDROID";
#ifdef EGL
		case CommandOpcode::EglCreateNativeFenceFD: return "eglCreateNativeFenceFD";
#endif
#endif
#ifdef MUPENPLUSAPI
		case CommandOpcode::CoreVideoInit: return "CoreVideo_Init";
		case CommandOpcode::CoreVideoQuit: return "CoreVideo_Quit";
		case CommandOpcode::CoreVideoSetVideoMode: return "CoreVideo_SetVideoMode";
		case CommandOpcode::CoreVideoSetVideoModeWithRate: return "CoreVideo_SetVideoModeWithRate";
		case CommandOpcode::CoreVideoGLSetAttribute: return "CoreVideo_GL_SetAttribute";
		case CommandOpcode::CoreVideoGLGetAttribute: return "CoreVideo_GL_GetAttribute";
		case CommandOpcode::CoreVideoGLSwapBuffers: return "CoreVideo_GL_SwapBuffers";
#else
		case CommandOpcode::WindowsStart: return "WindowsStart";
		case CommandOpcode::WindowsStop: return "WindowsStop";
		case CommandOpcode::WindowsSwapBuffers: return "WindowsSwapBuffers";
#endif
		default: return "Unknown";
		}
	}
#endif

}
