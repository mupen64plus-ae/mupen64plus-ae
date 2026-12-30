#include "opengl_WrappedFunctions.h"
#include "opengl_Wrapper.h"

namespace opengl {

	static std::vector<char> s_drawArraysAttribsData(2 * 1024 * 1024, 0);
	static std::vector<char> s_drawElementsAttribsData(2 * 1024 * 1024, 0);

	GLenum GlMapBufferRangeWriteAsyncCommand::m_targetTemp = 0;
	GLintptr GlMapBufferRangeWriteAsyncCommand::m_offsetTemp = 0;
	GLsizeiptr GlMapBufferRangeWriteAsyncCommand::m_lengthTemp = 0;
	GLbitfield GlMapBufferRangeWriteAsyncCommand::m_accessTemp = 0;
	std::unordered_map<int, std::shared_ptr<std::vector<u8>>> GlMapBufferRangeWriteAsyncCommand::m_TempData;

	std::unordered_map<int, std::shared_ptr<std::vector<u8>>> GlMapBufferRangeReadAsyncCommand::m_data;
	std::unordered_map<int, std::shared_ptr<std::vector<u8>>> GlMapBufferRangeReadAsyncCommand::m_spareData;
	std::shared_ptr<std::vector<u8>> GlMapBufferRangeReadAsyncCommand::m_activeSnapshot;
	GLuint GlMapBufferRangeReadAsyncCommand::m_activeReadBuffer = 0;
	bool GlMapBufferRangeReadAsyncCommand::m_asyncReadMapped = false;
	std::mutex GlMapBufferRangeReadAsyncCommand::m_mapMutex;

	std::unordered_map<int, GlVertexAttribPointerManager::VertexAttributeData> GlVertexAttribPointerManager::m_vertexAttributePointers;
	const void* GlVertexAttribPointerManager::smallestDataPtr = nullptr;
	std::unordered_map<int, GlVertexAttribPointerManager::VertexAttributeData> GlVertexAttribPointerManager::m_vertexAttributePointersRender;
	const void* GlVertexAttribPointerManager::smallestDataPtrRender = nullptr;

	std::unordered_map<GLenum, GLuint> GlBindBufferCommand::m_boundBuffersRender;
	std::unordered_map<GLenum, GLuint> GlBindBufferCommand::m_boundBuffers;
	GLuint GlReadPixelsAsyncCommand::m_readPixelsBoundBuffer = 0;

#if defined(OS_ANDROID) && defined(EGL)
	std::mutex EglNativeFenceQueue::m_mutex;
	std::deque<std::shared_ptr<NativeFenceState>> EglNativeFenceQueue::m_queue;
#endif

	bool dispatchCommand(const CommandHeader* _cmd)
	{
		switch (_cmd->opcode) {
		case CommandOpcode::BlendFunc: {
			const auto* c = reinterpret_cast<const CmdBlendFunc*>(_cmd);
			ptrBlendFunc(c->sfactor, c->dfactor);
			return false;
		}
		case CommandOpcode::BlendFuncSeparate: {
			const auto* c = reinterpret_cast<const CmdBlendFuncSeparate*>(_cmd);
			ptrBlendFuncSeparate(c->sfactorcolor, c->dfactorcolor, c->sfactoralpha, c->dfactoralpha);
			return false;
		}
		case CommandOpcode::PixelStorei: {
			const auto* c = reinterpret_cast<const CmdPixelStorei*>(_cmd);
			ptrPixelStorei(c->pname, c->param);
			return false;
		}
		case CommandOpcode::ClearColor: {
			const auto* c = reinterpret_cast<const CmdClearColor*>(_cmd);
			ptrClearColor(c->red, c->green, c->blue, c->alpha);
			return false;
		}
		case CommandOpcode::CullFace: {
			const auto* c = reinterpret_cast<const CmdCullFace*>(_cmd);
			ptrCullFace(c->mode);
			return false;
		}
		case CommandOpcode::DepthFunc: {
			const auto* c = reinterpret_cast<const CmdDepthFunc*>(_cmd);
			ptrDepthFunc(c->func);
			return false;
		}
		case CommandOpcode::DepthMask: {
			const auto* c = reinterpret_cast<const CmdDepthMask*>(_cmd);
			ptrDepthMask(c->flag);
			return false;
		}
		case CommandOpcode::Disable: {
			const auto* c = reinterpret_cast<const CmdDisable*>(_cmd);
			ptrDisable(c->cap);
			return false;
		}
		case CommandOpcode::Enable: {
			const auto* c = reinterpret_cast<const CmdEnable*>(_cmd);
			ptrEnable(c->cap);
			return false;
		}
		case CommandOpcode::Disablei: {
			const auto* c = reinterpret_cast<const CmdDisablei*>(_cmd);
			ptrDisablei(c->target, c->index);
			return false;
		}
		case CommandOpcode::Enablei: {
			const auto* c = reinterpret_cast<const CmdEnablei*>(_cmd);
			ptrEnablei(c->target, c->index);
			return false;
		}
		case CommandOpcode::PolygonOffset: {
			const auto* c = reinterpret_cast<const CmdPolygonOffset*>(_cmd);
			ptrPolygonOffset(c->factor, c->units);
			return false;
		}
		case CommandOpcode::Scissor: {
			const auto* c = reinterpret_cast<const CmdScissor*>(_cmd);
			ptrScissor(c->x, c->y, c->width, c->height);
			return false;
		}
		case CommandOpcode::Viewport: {
			const auto* c = reinterpret_cast<const CmdViewport*>(_cmd);
			ptrViewport(c->x, c->y, c->width, c->height);
			return false;
		}
		case CommandOpcode::BindTexture: {
			const auto* c = reinterpret_cast<const CmdBindTexture*>(_cmd);
			ptrBindTexture(c->target, c->texture);
			return false;
		}
		case CommandOpcode::TexImage2D: {
			const auto* c = reinterpret_cast<const CmdTexImage2D*>(_cmd);
			const char* pixels = OpenGlCommand::resolvePayload(c, alignCommandSize(sizeof(*c)), c->pixels);
			ptrTexImage2D(c->target, c->level, c->internalformat, c->width, c->height, c->border, c->format, c->type, pixels);
			OpenGlCommand::releasePayload(c->pixels);
			return false;
		}
		case CommandOpcode::TexParameteri: {
			const auto* c = reinterpret_cast<const CmdTexParameteri*>(_cmd);
			ptrTexParameteri(c->target, c->pname, c->param);
			return false;
		}
		case CommandOpcode::GetIntegerv: {
			const auto* c = reinterpret_cast<const CmdGetIntegerv*>(_cmd);
			ptrGetIntegerv(c->pname, c->data);
			return false;
		}
		case CommandOpcode::GetString: {
			const auto* c = reinterpret_cast<const CmdGetString*>(_cmd);
			*c->returnValue = ptrGetString(c->name);
			return false;
		}
		case CommandOpcode::ReadPixels: {
			const auto* c = reinterpret_cast<const CmdReadPixels*>(_cmd);
			ptrReadPixels(c->x, c->y, c->width, c->height, c->format, c->type, c->pixels);
			return false;
		}
		case CommandOpcode::ReadPixelsAsync: {
			const auto* c = reinterpret_cast<const CmdReadPixelsAsync*>(_cmd);
			ptrReadPixels(c->x, c->y, c->width, c->height, c->format, c->type, nullptr);
			return false;
		}
		case CommandOpcode::TexSubImage2D: {
			const auto* c = reinterpret_cast<const CmdTexSubImage2D*>(_cmd);
			const char* pixels = OpenGlCommand::resolvePayload(c, alignCommandSize(sizeof(*c)), c->pixels);
			ptrTexSubImage2D(c->target, c->level, c->xoffset, c->yoffset, c->width, c->height, c->format, c->type, pixels);
			OpenGlCommand::releasePayload(c->pixels);
			return false;
		}
		case CommandOpcode::DrawArrays: {
			const auto* c = reinterpret_cast<const CmdDrawArrays*>(_cmd);
			ptrDrawArrays(c->mode, c->first, c->count);
			return false;
		}
		case CommandOpcode::DrawArraysUnbuffered: {
			const auto* c = reinterpret_cast<const CmdDrawArraysUnbuffered*>(_cmd);
			const size_t dataSize = c->data.getSize();
			bool resized = false;
			if (s_drawArraysAttribsData.size() < dataSize) {
				s_drawArraysAttribsData.resize(dataSize);
				resized = true;
			}
			auto& vertexAttributes = GlVertexAttribPointerManager::getVertexAttributesRender();
			for (auto& data : vertexAttributes) {
				if ((data.second.m_updated || resized) && data.second.m_enabled) {
					auto ptrOffset = static_cast<unsigned long>(
						reinterpret_cast<const char*>(data.second.m_pointer) -
						GlVertexAttribPointerManager::getSmallestPtrRender());
					ptrVertexAttribPointer(data.second.m_index, data.second.m_size, data.second.m_type,
						data.second.m_normalized, data.second.m_stride,
						reinterpret_cast<const GLvoid*>(s_drawArraysAttribsData.data() + ptrOffset));
					data.second.m_updated = false;
				}
			}
			const char* src = OpenGlCommand::resolvePayload(c, alignCommandSize(sizeof(*c)), c->data);
			if (src != nullptr && dataSize > 0) {
				std::copy_n(src, dataSize, s_drawArraysAttribsData.begin());
			}
			ptrDrawArrays(c->mode, c->first, c->count);
			OpenGlCommand::releasePayload(c->data);
			return false;
		}
		case CommandOpcode::GetError: {
			const auto* c = reinterpret_cast<const CmdGetError*>(_cmd);
			*c->returnValue = ptrGetError();
			return false;
		}
		case CommandOpcode::DrawElementsUnbuffered: {
			const auto* c = reinterpret_cast<const CmdDrawElementsUnbuffered*>(_cmd);
			const size_t dataSize = c->data.getSize();
			bool resized = false;
			if (s_drawElementsAttribsData.size() < dataSize) {
				s_drawElementsAttribsData.resize(dataSize);
				resized = true;
			}
			auto& vertexAttributes = GlVertexAttribPointerManager::getVertexAttributesRender();
			for (auto& data : vertexAttributes) {
				if ((data.second.m_updated || resized) && data.second.m_enabled) {
					auto ptrOffset = static_cast<unsigned long>(
						reinterpret_cast<const char*>(data.second.m_pointer) -
						GlVertexAttribPointerManager::getSmallestPtrRender());
					ptrVertexAttribPointer(data.second.m_index, data.second.m_size, data.second.m_type,
						data.second.m_normalized, data.second.m_stride,
						reinterpret_cast<const GLvoid*>(s_drawElementsAttribsData.data() + ptrOffset));
					data.second.m_updated = false;
				}
			}
			const size_t dataInlineOffset = alignCommandSize(sizeof(*c));
			const size_t indicesInlineOffset = dataInlineOffset + alignCommandSize(c->data.inlineBytes);
			const char* vertSrc = OpenGlCommand::resolvePayload(c, dataInlineOffset, c->data);
			const char* idxSrc = OpenGlCommand::resolvePayload(c, indicesInlineOffset, c->indices);
			if (vertSrc != nullptr && dataSize > 0) {
				std::copy_n(vertSrc, dataSize, s_drawElementsAttribsData.begin());
			}
			ptrDrawElements(c->mode, c->count, c->type, idxSrc);
			OpenGlCommand::releasePayload(c->data);
			OpenGlCommand::releasePayload(c->indices);
			return false;
		}
		case CommandOpcode::LineWidth: {
			const auto* c = reinterpret_cast<const CmdLineWidth*>(_cmd);
			ptrLineWidth(c->width);
			return false;
		}
		case CommandOpcode::Clear: {
			const auto* c = reinterpret_cast<const CmdClear*>(_cmd);
			ptrClear(c->mask);
			return false;
		}
		case CommandOpcode::ClearBufferfv: {
			const auto* c = reinterpret_cast<const CmdClearBufferfv*>(_cmd);
			const char* val = OpenGlCommand::resolvePayload(c, alignCommandSize(sizeof(*c)), c->value);
			ptrClearBufferfv(c->buffer, c->drawbuffer, reinterpret_cast<const GLfloat*>(val));
			OpenGlCommand::releasePayload(c->value);
			return false;
		}
		case CommandOpcode::GetFloatv: {
			const auto* c = reinterpret_cast<const CmdGetFloatv*>(_cmd);
			ptrGetFloatv(c->pname, c->data);
			return false;
		}
		case CommandOpcode::DeleteTextures: {
			const auto* c = reinterpret_cast<const CmdDeleteTextures*>(_cmd);
			const char* tex = OpenGlCommand::resolvePayload(c, alignCommandSize(sizeof(*c)), c->textures);
			ptrDeleteTextures(c->n, reinterpret_cast<const GLuint*>(tex));
			OpenGlCommand::releasePayload(c->textures);
			return false;
		}
		case CommandOpcode::GenTextures: {
			const auto* c = reinterpret_cast<const CmdGenTextures*>(_cmd);
			ptrGenTextures(c->n, c->textures);
			return false;
		}
		case CommandOpcode::TexParameterf: {
			const auto* c = reinterpret_cast<const CmdTexParameterf*>(_cmd);
			ptrTexParameterf(c->target, c->pname, c->param);
			return false;
		}
		case CommandOpcode::ActiveTexture: {
			const auto* c = reinterpret_cast<const CmdActiveTexture*>(_cmd);
			ptrActiveTexture(c->texture);
			return false;
		}
		case CommandOpcode::BlendColor: {
			const auto* c = reinterpret_cast<const CmdBlendColor*>(_cmd);
			ptrBlendColor(c->red, c->green, c->blue, c->alpha);
			return false;
		}
		case CommandOpcode::ReadBuffer: {
			const auto* c = reinterpret_cast<const CmdReadBuffer*>(_cmd);
			ptrReadBuffer(c->src);
			return false;
		}
		case CommandOpcode::CreateShader: {
			const auto* c = reinterpret_cast<const CmdCreateShader*>(_cmd);
			*c->returnValue = ptrCreateShader(c->type);
			return false;
		}
		case CommandOpcode::CompileShader: {
			const auto* c = reinterpret_cast<const CmdCompileShader*>(_cmd);
			ptrCompileShader(c->shader);
			return false;
		}
		case CommandOpcode::ShaderSource: {
			const auto* c = reinterpret_cast<const CmdShaderSource*>(_cmd);
			const char* blob = OpenGlCommand::resolvePayload(c, alignCommandSize(sizeof(*c)), c->packedStrings);
			if (blob != nullptr && c->count > 0) {
				const size_t count = static_cast<size_t>(c->count);
				const auto* packedLens = reinterpret_cast<const uint32_t*>(blob);
				const char* strCursor = blob + alignCommandSize(count * sizeof(uint32_t));
				std::vector<const GLchar*> ptrs(count);
				std::vector<GLint> lens(count);
				for (size_t i = 0; i < count; ++i) {
					ptrs[i] = strCursor;
					lens[i] = static_cast<GLint>(packedLens[i]);
					strCursor += packedLens[i];
				}
				ptrShaderSource(c->shader, c->count, ptrs.data(), lens.data());
			}
			OpenGlCommand::releasePayload(c->packedStrings);
			return false;
		}
		case CommandOpcode::CreateProgram: {
			const auto* c = reinterpret_cast<const CmdCreateProgram*>(_cmd);
			*c->returnValue = ptrCreateProgram();
			return false;
		}
		case CommandOpcode::AttachShader: {
			const auto* c = reinterpret_cast<const CmdAttachShader*>(_cmd);
			ptrAttachShader(c->program, c->shader);
			return false;
		}
		case CommandOpcode::LinkProgram: {
			const auto* c = reinterpret_cast<const CmdLinkProgram*>(_cmd);
			ptrLinkProgram(c->program);
			return false;
		}
		case CommandOpcode::MaxShaderCompilerThreads: {
			const auto* c = reinterpret_cast<const CmdMaxShaderCompilerThreads*>(_cmd);
			if (ptrMaxShaderCompilerThreadsARB != nullptr)
				ptrMaxShaderCompilerThreadsARB(c->count);
			else if (ptrMaxShaderCompilerThreadsKHR != nullptr)
				ptrMaxShaderCompilerThreadsKHR(c->count);
			return false;
		}
		case CommandOpcode::UseProgram: {
			const auto* c = reinterpret_cast<const CmdUseProgram*>(_cmd);
			ptrUseProgram(c->program);
			return false;
		}
		case CommandOpcode::GetUniformLocation: {
			const auto* c = reinterpret_cast<const CmdGetUniformLocation*>(_cmd);
			*c->returnValue = ptrGetUniformLocation(c->program, c->name);
			return false;
		}
		case CommandOpcode::Uniform1i: {
			const auto* c = reinterpret_cast<const CmdUniform1i*>(_cmd);
			ptrUniform1i(c->location, c->v0);
			return false;
		}
		case CommandOpcode::Uniform1f: {
			const auto* c = reinterpret_cast<const CmdUniform1f*>(_cmd);
			ptrUniform1f(c->location, c->v0);
			return false;
		}
		case CommandOpcode::Uniform2f: {
			const auto* c = reinterpret_cast<const CmdUniform2f*>(_cmd);
			ptrUniform2f(c->location, c->v0, c->v1);
			return false;
		}
		case CommandOpcode::Uniform2i: {
			const auto* c = reinterpret_cast<const CmdUniform2i*>(_cmd);
			ptrUniform2i(c->location, c->v0, c->v1);
			return false;
		}
		case CommandOpcode::Uniform4i: {
			const auto* c = reinterpret_cast<const CmdUniform4i*>(_cmd);
			ptrUniform4i(c->location, c->v0, c->v1, c->v2, c->v3);
			return false;
		}
		case CommandOpcode::Uniform4f: {
			const auto* c = reinterpret_cast<const CmdUniform4f*>(_cmd);
			ptrUniform4f(c->location, c->v0, c->v1, c->v2, c->v3);
			return false;
		}
		case CommandOpcode::Uniform3fv: {
			const auto* c = reinterpret_cast<const CmdUniform3fv*>(_cmd);
			const char* val = OpenGlCommand::resolvePayload(c, alignCommandSize(sizeof(*c)), c->value);
			ptrUniform3fv(c->location, c->count, reinterpret_cast<const GLfloat*>(val));
			OpenGlCommand::releasePayload(c->value);
			return false;
		}
		case CommandOpcode::Uniform4fv: {
			const auto* c = reinterpret_cast<const CmdUniform4fv*>(_cmd);
			const char* val = OpenGlCommand::resolvePayload(c, alignCommandSize(sizeof(*c)), c->value);
			ptrUniform4fv(c->location, c->count, reinterpret_cast<const GLfloat*>(val));
			OpenGlCommand::releasePayload(c->value);
			return false;
		}
		case CommandOpcode::DetachShader: {
			const auto* c = reinterpret_cast<const CmdDetachShader*>(_cmd);
			ptrDetachShader(c->program, c->shader);
			return false;
		}
		case CommandOpcode::DeleteShader: {
			const auto* c = reinterpret_cast<const CmdDeleteShader*>(_cmd);
			ptrDeleteShader(c->shader);
			return false;
		}
		case CommandOpcode::DeleteProgram: {
			const auto* c = reinterpret_cast<const CmdDeleteProgram*>(_cmd);
			ptrDeleteProgram(c->program);
			return false;
		}
		case CommandOpcode::GetProgramInfoLog: {
			const auto* c = reinterpret_cast<const CmdGetProgramInfoLog*>(_cmd);
			ptrGetProgramInfoLog(c->program, c->bufSize, c->length, c->infoLog);
			return false;
		}
		case CommandOpcode::GetShaderInfoLog: {
			const auto* c = reinterpret_cast<const CmdGetShaderInfoLog*>(_cmd);
			ptrGetShaderInfoLog(c->shader, c->bufSize, c->length, c->infoLog);
			return false;
		}
		case CommandOpcode::GetShaderiv: {
			const auto* c = reinterpret_cast<const CmdGetShaderiv*>(_cmd);
			ptrGetShaderiv(c->shader, c->pname, c->params);
			return false;
		}
		case CommandOpcode::GetProgramiv: {
			const auto* c = reinterpret_cast<const CmdGetProgramiv*>(_cmd);
			ptrGetProgramiv(c->program, c->pname, c->params);
			return false;
		}
		case CommandOpcode::EnableVertexAttribArray: {
			const auto* c = reinterpret_cast<const CmdEnableVertexAttribArray*>(_cmd);
			GlVertexAttribPointerManager::enableVertexAttributeIndexRender(c->index);
			ptrEnableVertexAttribArray(c->index);
			return false;
		}
		case CommandOpcode::DisableVertexAttribArray: {
			const auto* c = reinterpret_cast<const CmdDisableVertexAttribArray*>(_cmd);
			GlVertexAttribPointerManager::disableVertexAttributeIndexRender(c->index);
			ptrDisableVertexAttribArray(c->index);
			return false;
		}
		case CommandOpcode::VertexAttribPointerBuffered: {
			const auto* c = reinterpret_cast<const CmdVertexAttribPointerBuffered*>(_cmd);
			ptrVertexAttribPointer(c->index, c->size, c->type, c->normalized, c->stride, c->pointer);
			return false;
		}
		case CommandOpcode::VertexAttribPointerUnbuffered: {
			const auto* c = reinterpret_cast<const CmdVertexAttribPointerUnbuffered*>(_cmd);
			GlVertexAttribPointerManager::updateRender(c->index, c->size, c->type, c->normalized, c->stride, c->pointer);
			return false;
		}
		case CommandOpcode::BindAttribLocation: {
			const auto* c = reinterpret_cast<const CmdBindAttribLocation*>(_cmd);
			ptrBindAttribLocation(c->program, c->index, c->name);
			return false;
		}
		case CommandOpcode::VertexAttrib1f: {
			const auto* c = reinterpret_cast<const CmdVertexAttrib1f*>(_cmd);
			ptrVertexAttrib1f(c->index, c->x);
			return false;
		}
		case CommandOpcode::VertexAttrib4f: {
			const auto* c = reinterpret_cast<const CmdVertexAttrib4f*>(_cmd);
			ptrVertexAttrib4f(c->index, c->x, c->y, c->z, c->w);
			return false;
		}
		case CommandOpcode::VertexAttrib4fv: {
			const auto* c = reinterpret_cast<const CmdVertexAttrib4fv*>(_cmd);
			const char* val = OpenGlCommand::resolvePayload(c, alignCommandSize(sizeof(*c)), c->v);
			ptrVertexAttrib4fv(c->index, reinterpret_cast<const GLfloat*>(val));
			OpenGlCommand::releasePayload(c->v);
			return false;
		}
		case CommandOpcode::DepthRangef: {
			const auto* c = reinterpret_cast<const CmdDepthRangef*>(_cmd);
			ptrDepthRangef(c->n, c->f);
			return false;
		}
		case CommandOpcode::ClearDepthf: {
			const auto* c = reinterpret_cast<const CmdClearDepthf*>(_cmd);
			ptrClearDepthf(c->d);
			return false;
		}
		case CommandOpcode::DrawBuffers: {
			const auto* c = reinterpret_cast<const CmdDrawBuffers*>(_cmd);
			const char* bufs = OpenGlCommand::resolvePayload(c, alignCommandSize(sizeof(*c)), c->bufs);
			ptrDrawBuffers(c->n, reinterpret_cast<const GLenum*>(bufs));
			OpenGlCommand::releasePayload(c->bufs);
			return false;
		}
		case CommandOpcode::GenFramebuffers: {
			const auto* c = reinterpret_cast<const CmdGenFramebuffers*>(_cmd);
			ptrGenFramebuffers(c->n, c->framebuffers);
			return false;
		}
		case CommandOpcode::BindFramebuffer: {
			const auto* c = reinterpret_cast<const CmdBindFramebuffer*>(_cmd);
			ptrBindFramebuffer(c->target, c->framebuffer);
			return false;
		}
		case CommandOpcode::DeleteFramebuffers: {
			const auto* c = reinterpret_cast<const CmdDeleteFramebuffers*>(_cmd);
			const char* fbos = OpenGlCommand::resolvePayload(c, alignCommandSize(sizeof(*c)), c->framebuffers);
			ptrDeleteFramebuffers(c->n, reinterpret_cast<const GLuint*>(fbos));
			OpenGlCommand::releasePayload(c->framebuffers);
			return false;
		}
		case CommandOpcode::FramebufferTexture2D: {
			const auto* c = reinterpret_cast<const CmdFramebufferTexture2D*>(_cmd);
			ptrFramebufferTexture2D(c->target, c->attachment, c->textarget, c->texture, c->level);
			return false;
		}
		case CommandOpcode::TexImage2DMultisample: {
			const auto* c = reinterpret_cast<const CmdTexImage2DMultisample*>(_cmd);
			ptrTexImage2DMultisample(c->target, c->samples, c->internalformat, c->width, c->height, c->fixedsamplelocations);
			return false;
		}
		case CommandOpcode::TexStorage2DMultisample: {
			const auto* c = reinterpret_cast<const CmdTexStorage2DMultisample*>(_cmd);
			ptrTexStorage2DMultisample(c->target, c->samples, c->internalformat, c->width, c->height, c->fixedsamplelocations);
			return false;
		}
		case CommandOpcode::GenRenderbuffers: {
			const auto* c = reinterpret_cast<const CmdGenRenderbuffers*>(_cmd);
			ptrGenRenderbuffers(c->n, c->renderbuffers);
			return false;
		}
		case CommandOpcode::BindRenderbuffer: {
			const auto* c = reinterpret_cast<const CmdBindRenderbuffer*>(_cmd);
			ptrBindRenderbuffer(c->target, c->renderbuffer);
			return false;
		}
		case CommandOpcode::RenderbufferStorage: {
			const auto* c = reinterpret_cast<const CmdRenderbufferStorage*>(_cmd);
			ptrRenderbufferStorage(c->target, c->internalformat, c->width, c->height);
			return false;
		}
		case CommandOpcode::DeleteRenderbuffers: {
			const auto* c = reinterpret_cast<const CmdDeleteRenderbuffers*>(_cmd);
			const char* rbos = OpenGlCommand::resolvePayload(c, alignCommandSize(sizeof(*c)), c->renderbuffers);
			ptrDeleteRenderbuffers(c->n, reinterpret_cast<const GLuint*>(rbos));
			OpenGlCommand::releasePayload(c->renderbuffers);
			return false;
		}
		case CommandOpcode::FramebufferRenderbuffer: {
			const auto* c = reinterpret_cast<const CmdFramebufferRenderbuffer*>(_cmd);
			ptrFramebufferRenderbuffer(c->target, c->attachment, c->renderbuffertarget, c->renderbuffer);
			return false;
		}
		case CommandOpcode::CheckFramebufferStatus: {
			const auto* c = reinterpret_cast<const CmdCheckFramebufferStatus*>(_cmd);
			*c->returnValue = ptrCheckFramebufferStatus(c->target);
			return false;
		}
		case CommandOpcode::BlitFramebuffer: {
			const auto* c = reinterpret_cast<const CmdBlitFramebuffer*>(_cmd);
			ptrBlitFramebuffer(c->srcX0, c->srcY0, c->srcX1, c->srcY1, c->dstX0, c->dstY0, c->dstX1, c->dstY1, c->mask, c->filter);
			return false;
		}
		case CommandOpcode::GenVertexArrays: {
			const auto* c = reinterpret_cast<const CmdGenVertexArrays*>(_cmd);
			ptrGenVertexArrays(c->n, c->arrays);
			return false;
		}
		case CommandOpcode::BindVertexArray: {
			const auto* c = reinterpret_cast<const CmdBindVertexArray*>(_cmd);
			ptrBindVertexArray(c->array);
			return false;
		}
		case CommandOpcode::DeleteVertexArrays: {
			const auto* c = reinterpret_cast<const CmdDeleteVertexArrays*>(_cmd);
			const char* vaos = OpenGlCommand::resolvePayload(c, alignCommandSize(sizeof(*c)), c->arrays);
			ptrDeleteVertexArrays(c->n, reinterpret_cast<const GLuint*>(vaos));
			OpenGlCommand::releasePayload(c->arrays);
			return false;
		}
		case CommandOpcode::GenBuffers: {
			const auto* c = reinterpret_cast<const CmdGenBuffers*>(_cmd);
			ptrGenBuffers(c->n, c->buffers);
			return false;
		}
		case CommandOpcode::BindBuffer: {
			const auto* c = reinterpret_cast<const CmdBindBuffer*>(_cmd);
			ptrBindBuffer(c->target, c->buffer);
			GlBindBufferCommand::setBoundBufferRender(c->target, c->buffer);
			return false;
		}
		case CommandOpcode::BufferData: {
			const auto* c = reinterpret_cast<const CmdBufferData*>(_cmd);
			const char* data = OpenGlCommand::resolvePayload(c, alignCommandSize(sizeof(*c)), c->data);
			ptrBufferData(c->target, c->size, data, c->usage);
			OpenGlCommand::releasePayload(c->data);
			return false;
		}
		case CommandOpcode::MapBuffer: {
			const auto* c = reinterpret_cast<const CmdMapBuffer*>(_cmd);
			ptrMapBuffer(c->target, c->access);
			return false;
		}
		case CommandOpcode::MapBufferRange: {
			const auto* c = reinterpret_cast<const CmdMapBufferRange*>(_cmd);
			*c->returnValue = ptrMapBufferRange(c->target, c->offset, c->length, c->access);
			return false;
		}
		case CommandOpcode::MapBufferRangeWriteAsync: {
			const auto* c = reinterpret_cast<const CmdMapBufferRangeWriteAsync*>(_cmd);
			const char* data = OpenGlCommand::resolvePayload(c, alignCommandSize(sizeof(*c)), c->data);
			void* buffer_pointer = ptrMapBufferRange(c->target, c->offset, c->length, c->access);
			if (buffer_pointer != nullptr) {
				if (data != nullptr && c->length > 0) {
					std::copy_n(data, c->length, reinterpret_cast<char*>(buffer_pointer));
				}
				ptrUnmapBuffer(c->target);
			}
			OpenGlCommand::releasePayload(c->data);
			return false;
		}
		case CommandOpcode::MapBufferRangeReadAsync: {
			const auto* c = reinterpret_cast<const CmdMapBufferRangeReadAsync*>(_cmd);
			GlMapBufferRangeReadAsyncCommand::executeOnRenderThread(c->target, c->offset, c->length, c->access);
			return false;
		}
		case CommandOpcode::UnmapBufferAsync: {
			const auto* c = reinterpret_cast<const CmdUnmapBufferAsync*>(_cmd);
			ptrUnmapBuffer(c->target);
			return false;
		}
		case CommandOpcode::DeleteBuffers: {
			const auto* c = reinterpret_cast<const CmdDeleteBuffers*>(_cmd);
			const char* bufs = OpenGlCommand::resolvePayload(c, alignCommandSize(sizeof(*c)), c->buffers);
			ptrDeleteBuffers(c->n, reinterpret_cast<const GLuint*>(bufs));
			OpenGlCommand::releasePayload(c->buffers);
			return false;
		}
		case CommandOpcode::BindImageTexture: {
			const auto* c = reinterpret_cast<const CmdBindImageTexture*>(_cmd);
			ptrBindImageTexture(c->unit, c->texture, c->level, c->layered, c->layer, c->access, c->format);
			return false;
		}
		case CommandOpcode::MemoryBarrier: {
			const auto* c = reinterpret_cast<const CmdMemoryBarrier*>(_cmd);
			ptrMemoryBarrier(c->barriers);
			return false;
		}
		case CommandOpcode::TextureBarrier: {
			ptrTextureBarrier();
			return false;
		}
		case CommandOpcode::TextureBarrierNV: {
			ptrTextureBarrierNV();
			return false;
		}
		case CommandOpcode::GetStringi: {
			const auto* c = reinterpret_cast<const CmdGetStringi*>(_cmd);
			*c->returnValue = ptrGetStringi(c->name, c->index);
			return false;
		}
		case CommandOpcode::InvalidateFramebuffer: {
			const auto* c = reinterpret_cast<const CmdInvalidateFramebuffer*>(_cmd);
			const char* att = OpenGlCommand::resolvePayload(c, alignCommandSize(sizeof(*c)), c->attachments);
			ptrInvalidateFramebuffer(c->target, c->numAttachments, reinterpret_cast<const GLenum*>(att));
			OpenGlCommand::releasePayload(c->attachments);
			return false;
		}
		case CommandOpcode::BufferStorage: {
			const auto* c = reinterpret_cast<const CmdBufferStorage*>(_cmd);
			const char* data = OpenGlCommand::resolvePayload(c, alignCommandSize(sizeof(*c)), c->data);
			ptrBufferStorage(c->target, c->size, data, c->flags);
			OpenGlCommand::releasePayload(c->data);
			return false;
		}
		case CommandOpcode::FenceSync: {
			const auto* c = reinterpret_cast<const CmdFenceSync*>(_cmd);
			*c->returnValue = ptrFenceSync(c->condition, c->flags);
			return false;
		}
		case CommandOpcode::ClientWaitSync: {
			const auto* c = reinterpret_cast<const CmdClientWaitSync*>(_cmd);
			ptrClientWaitSync(c->sync, c->flags, c->timeout);
			return false;
		}
		case CommandOpcode::DeleteSync: {
			const auto* c = reinterpret_cast<const CmdDeleteSync*>(_cmd);
			ptrDeleteSync(c->sync);
			return false;
		}
		case CommandOpcode::GetUniformBlockIndex: {
			const auto* c = reinterpret_cast<const CmdGetUniformBlockIndex*>(_cmd);
			*c->returnValue = ptrGetUniformBlockIndex(c->program, c->uniformBlockName);
			return false;
		}
		case CommandOpcode::UniformBlockBinding: {
			const auto* c = reinterpret_cast<const CmdUniformBlockBinding*>(_cmd);
			ptrUniformBlockBinding(c->program, c->uniformBlockIndex, c->uniformBlockBinding);
			return false;
		}
		case CommandOpcode::GetActiveUniformBlockiv: {
			const auto* c = reinterpret_cast<const CmdGetActiveUniformBlockiv*>(_cmd);
			ptrGetActiveUniformBlockiv(c->program, c->uniformBlockIndex, c->pname, c->params);
			return false;
		}
		case CommandOpcode::GetUniformIndices: {
			const auto* c = reinterpret_cast<const CmdGetUniformIndices*>(_cmd);
			ptrGetUniformIndices(c->program, c->uniformCount, c->uniformNames, c->uniformIndices);
			return false;
		}
		case CommandOpcode::GetActiveUniformsiv: {
			const auto* c = reinterpret_cast<const CmdGetActiveUniformsiv*>(_cmd);
			ptrGetActiveUniformsiv(c->program, c->uniformCount, c->uniformIndices, c->pname, c->params);
			return false;
		}
		case CommandOpcode::BindBufferBase: {
			const auto* c = reinterpret_cast<const CmdBindBufferBase*>(_cmd);
			ptrBindBufferBase(c->target, c->index, c->buffer);
			return false;
		}
		case CommandOpcode::BindBufferRange: {
			const auto* c = reinterpret_cast<const CmdBindBufferRange*>(_cmd);
			ptrBindBufferRange(c->target, c->index, c->buffer, c->offset, c->size);
			return false;
		}
		case CommandOpcode::BufferSubData: {
			const auto* c = reinterpret_cast<const CmdBufferSubData*>(_cmd);
			const char* data = OpenGlCommand::resolvePayload(c, alignCommandSize(sizeof(*c)), c->data);
			ptrBufferSubData(c->target, c->offset, c->size, data);
			OpenGlCommand::releasePayload(c->data);
			return false;
		}
		case CommandOpcode::GetProgramBinary: {
			const auto* c = reinterpret_cast<const CmdGetProgramBinary*>(_cmd);
			ptrGetProgramBinary(c->program, c->bufSize, c->length, c->binaryFormat, c->binary);
			return false;
		}
		case CommandOpcode::ProgramBinary: {
			const auto* c = reinterpret_cast<const CmdProgramBinary*>(_cmd);
			const char* bin = OpenGlCommand::resolvePayload(c, alignCommandSize(sizeof(*c)), c->binary);
			ptrProgramBinary(c->program, c->binaryFormat, bin, c->length);
			OpenGlCommand::releasePayload(c->binary);
			return false;
		}
		case CommandOpcode::ProgramParameteri: {
			const auto* c = reinterpret_cast<const CmdProgramParameteri*>(_cmd);
			ptrProgramParameteri(c->program, c->pname, c->value);
			return false;
		}
		case CommandOpcode::TexStorage2D: {
			const auto* c = reinterpret_cast<const CmdTexStorage2D*>(_cmd);
			ptrTexStorage2D(c->target, c->levels, c->internalformat, c->width, c->height);
			return false;
		}
		case CommandOpcode::TextureStorage2D: {
			const auto* c = reinterpret_cast<const CmdTextureStorage2D*>(_cmd);
			ptrTextureStorage2D(c->texture, c->levels, c->internalformat, c->width, c->height);
			return false;
		}
		case CommandOpcode::TextureSubImage2D: {
			const auto* c = reinterpret_cast<const CmdTextureSubImage2D*>(_cmd);
			const char* pixels = OpenGlCommand::resolvePayload(c, alignCommandSize(sizeof(*c)), c->pixels);
			ptrTextureSubImage2D(c->texture, c->level, c->xoffset, c->yoffset, c->width, c->height, c->format, c->type, pixels);
			OpenGlCommand::releasePayload(c->pixels);
			return false;
		}
		case CommandOpcode::TextureStorage2DMultisample: {
			const auto* c = reinterpret_cast<const CmdTextureStorage2DMultisample*>(_cmd);
			ptrTextureStorage2DMultisample(c->texture, c->target, c->samples, c->internalformat, c->width, c->height, c->fixedsamplelocations);
			return false;
		}
		case CommandOpcode::TextureParameteri: {
			const auto* c = reinterpret_cast<const CmdTextureParameteri*>(_cmd);
			ptrTextureParameteri(c->texture, c->pname, c->param);
			return false;
		}
		case CommandOpcode::TextureParameterf: {
			const auto* c = reinterpret_cast<const CmdTextureParameterf*>(_cmd);
			ptrTextureParameterf(c->texture, c->pname, c->param);
			return false;
		}
		case CommandOpcode::CreateTextures: {
			const auto* c = reinterpret_cast<const CmdCreateTextures*>(_cmd);
			ptrCreateTextures(c->target, c->n, c->textures);
			return false;
		}
		case CommandOpcode::CreateBuffers: {
			const auto* c = reinterpret_cast<const CmdCreateBuffers*>(_cmd);
			ptrCreateBuffers(c->n, c->buffers);
			return false;
		}
		case CommandOpcode::CreateFramebuffers: {
			const auto* c = reinterpret_cast<const CmdCreateFramebuffers*>(_cmd);
			ptrCreateFramebuffers(c->n, c->framebuffers);
			return false;
		}
		case CommandOpcode::NamedFramebufferTexture: {
			const auto* c = reinterpret_cast<const CmdNamedFramebufferTexture*>(_cmd);
			ptrNamedFramebufferTexture(c->framebuffer, c->attachment, c->texture, c->level);
			return false;
		}
		case CommandOpcode::DrawRangeElementsBaseVertex: {
			const auto* c = reinterpret_cast<const CmdDrawRangeElementsBaseVertex*>(_cmd);
			ptrDrawRangeElementsBaseVertex(c->mode, c->start, c->end, c->count, c->type, c->indices, c->basevertex);
			return false;
		}
		case CommandOpcode::FlushMappedBufferRange: {
			const auto* c = reinterpret_cast<const CmdFlushMappedBufferRange*>(_cmd);
			ptrFlushMappedBufferRange(c->target, c->offset, c->length);
			return false;
		}
		case CommandOpcode::Finish: {
			ptrFinish();
			return false;
		}
		case CommandOpcode::Flush: {
			ptrFlush();
			return false;
		}
		case CommandOpcode::CopyTexImage2D: {
			const auto* c = reinterpret_cast<const CmdCopyTexImage2D*>(_cmd);
			ptrCopyTexImage2D(c->target, c->level, c->internalformat, c->x, c->y, c->width, c->height, c->border);
			return false;
		}
		case CommandOpcode::DebugMessageCallback: {
			const auto* c = reinterpret_cast<const CmdDebugMessageCallback*>(_cmd);
			ptrDebugMessageCallback(c->callback, c->userParam);
			return false;
		}
		case CommandOpcode::DebugMessageControl: {
			const auto* c = reinterpret_cast<const CmdDebugMessageControl*>(_cmd);
			ptrDebugMessageControl(c->source, c->type, c->severity, c->count, c->ids, c->enabled);
			return false;
		}
		case CommandOpcode::EGLImageTargetTexture2DOES: {
			const auto* c = reinterpret_cast<const CmdEGLImageTargetTexture2DOES*>(_cmd);
			ptrEGLImageTargetTexture2DOES(c->target, c->image);
			return false;
		}
		case CommandOpcode::EGLImageTargetRenderbufferStorageOES: {
			const auto* c = reinterpret_cast<const CmdEGLImageTargetRenderbufferStorageOES*>(_cmd);
			ptrEGLImageTargetRenderbufferStorageOES(c->target, c->image);
			return false;
		}
		case CommandOpcode::Shutdown: {
			return true;
		}
#if defined(OS_ANDROID)
		case CommandOpcode::EglGetNativeClientBufferANDROID: {
			const auto* c = reinterpret_cast<const CmdEglGetNativeClientBufferANDROID*>(_cmd);
			*c->returnValue = ptrGetNativeClientBufferANDROID(c->buffer);
			return false;
		}
#ifdef EGL
		case CommandOpcode::EglCreateNativeFenceFD: {
			auto state = EglNativeFenceQueue::pop();
			createNativeFenceOnCurrentThread(state);
			return false;
		}
#endif
#endif
#ifdef MUPENPLUSAPI
		case CommandOpcode::CoreVideoInit: {
			const auto* c = reinterpret_cast<const CmdCoreVideoInit*>(_cmd);
			*c->returnValue = ::CoreVideo_Init();
			return false;
		}
		case CommandOpcode::CoreVideoQuit: {
			::CoreVideo_Quit();
			return false;
		}
		case CommandOpcode::CoreVideoSetVideoMode: {
			const auto* c = reinterpret_cast<const CmdCoreVideoSetVideoMode*>(_cmd);
			*c->returnValue = ::CoreVideo_SetVideoMode(c->screenWidth, c->screenHeight, c->bitsPerPixel, c->mode, c->flags);
			initGLFunctions();
			return false;
		}
		case CommandOpcode::CoreVideoSetVideoModeWithRate: {
			const auto* c = reinterpret_cast<const CmdCoreVideoSetVideoModeWithRate*>(_cmd);
			*c->returnValue = ::CoreVideo_SetVideoModeWithRate(c->screenWidth, c->screenHeight, c->refreshRate, c->bitsPerPixel, c->mode, c->flags);
			initGLFunctions();
			return false;
		}
		case CommandOpcode::CoreVideoGLSetAttribute: {
			const auto* c = reinterpret_cast<const CmdCoreVideoGLSetAttribute*>(_cmd);
			::CoreVideo_GL_SetAttribute(c->attribute, c->value);
			return false;
		}
		case CommandOpcode::CoreVideoGLGetAttribute: {
			const auto* c = reinterpret_cast<const CmdCoreVideoGLGetAttribute*>(_cmd);
			::CoreVideo_GL_GetAttribute(c->attribute, c->value);
			return false;
		}
		case CommandOpcode::CoreVideoGLSwapBuffers: {
			::CoreVideo_GL_SwapBuffers();
			FunctionWrapper::ReduceSwapBuffersQueued();
			return false;
		}
#else
		case CommandOpcode::WindowsStart: {
			const auto* c = reinterpret_cast<const CmdWindowsStart*>(_cmd);
			*c->returnValue = WindowsWGL::start();
			return false;
		}
		case CommandOpcode::WindowsStop: {
			WindowsWGL::stop();
			return false;
		}
		case CommandOpcode::WindowsSwapBuffers: {
			WindowsWGL::swapBuffers();
			FunctionWrapper::ReduceSwapBuffersQueued();
			return false;
		}
#endif
		}
		return false;
	}

}
