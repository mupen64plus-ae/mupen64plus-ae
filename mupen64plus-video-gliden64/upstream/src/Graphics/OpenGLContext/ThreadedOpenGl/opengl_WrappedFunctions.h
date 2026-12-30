#pragma once

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "Graphics/OpenGLContext/GLFunctions.h"
#include "Graphics/OpenGLContext/opengl_Attributes.h"
#include "opengl_Command.h"
#include "RingBufferPool.h"

#if defined(EGL) && defined(OS_ANDROID)
#include <errno.h>
#include <poll.h>
#include <unistd.h>
#endif

#ifdef MUPENPLUSAPI
#include <mupenplus/GLideN64_mupenplus.h>
#else
#include <Graphics/OpenGLContext/windows/WindowsWGL.h>
#endif

namespace opengl {

// ---------------------------------------------------------------------------
// Stateful helper managers shared between producer and render thread
// ---------------------------------------------------------------------------

class GlReadPixelsAsyncCommand
{
public:
	static GLuint getBoundBuffer() { return m_readPixelsBoundBuffer; }
	static void setBoundBuffer(GLuint buffer) { m_readPixelsBoundBuffer = buffer; }
	static void reset() { m_readPixelsBoundBuffer = 0; }

private:
	static GLuint m_readPixelsBoundBuffer;
};

class GlVertexAttribPointerManager
{
public:
	struct VertexAttributeData
	{
		GLuint m_index = 0;
		GLint m_size = 0;
		GLenum m_type = 0;
		GLboolean m_normalized = GL_FALSE;
		GLsizei m_stride = 0;
		const void* m_pointer = nullptr;
		bool m_enabled = false;
		bool m_updated = false;
	};

	static void enableVertexAttributeIndexRender(unsigned int index)
	{
		m_vertexAttributePointersRender[index].m_enabled = true;
		updatedSmallestPtrRender();
	}

	static void disableVertexAttributeIndexRender(unsigned int index)
	{
		m_vertexAttributePointersRender[index].m_enabled = false;
		updatedSmallestPtrRender();
	}

	static std::unordered_map<int, VertexAttributeData>& getVertexAttributesRender()
	{
		return m_vertexAttributePointersRender;
	}

	static void updateRender(GLuint index, GLint size, GLenum type, GLboolean normalized, GLsizei stride, const void* pointer)
	{
		VertexAttributeData& vertexAttributeData = m_vertexAttributePointersRender[index];
		vertexAttributeData.m_index = index;
		vertexAttributeData.m_size = size;
		vertexAttributeData.m_type = type;
		vertexAttributeData.m_normalized = normalized;
		vertexAttributeData.m_stride = stride;
		vertexAttributeData.m_pointer = pointer;
		vertexAttributeData.m_updated = true;
		updatedSmallestPtrRender();
	}

	static const char* getSmallestPtrRender()
	{
		return reinterpret_cast<const char*>(smallestDataPtrRender);
	}

	static void enableVertexAttributeIndex(unsigned int index)
	{
		m_vertexAttributePointers[index].m_enabled = true;
		updatedSmallestPtr();
	}

	static void disableVertexAttributeIndex(int index)
	{
		m_vertexAttributePointers[index].m_enabled = false;
		updatedSmallestPtr();
	}

	static int getStride()
	{
		int stride = 0;
		for (auto& data : m_vertexAttributePointers) {
			if (data.second.m_pointer && data.second.m_enabled) {
				stride = data.second.m_stride;
				break;
			}
		}
		return stride;
	}

	static void update(GLuint index, GLint size, GLenum type, GLboolean normalized, GLsizei stride, const void* pointer)
	{
		VertexAttributeData& vertexAttributeData = m_vertexAttributePointers[index];
		vertexAttributeData.m_index = index;
		vertexAttributeData.m_size = size;
		vertexAttributeData.m_type = type;
		vertexAttributeData.m_normalized = normalized;
		vertexAttributeData.m_stride = stride;
		vertexAttributeData.m_pointer = pointer;
		updatedSmallestPtr();
	}

	static const char* getSmallestPtr()
	{
		return reinterpret_cast<const char*>(smallestDataPtr);
	}

	static void reset()
	{
		m_vertexAttributePointersRender.clear();
		smallestDataPtrRender = nullptr;
		m_vertexAttributePointers.clear();
		smallestDataPtr = nullptr;
	}

private:
	static void updatedSmallestPtrRender()
	{
		smallestDataPtrRender = nullptr;
		for (auto& data : m_vertexAttributePointersRender) {
			if (data.second.m_pointer && data.second.m_enabled &&
				(smallestDataPtrRender == nullptr || data.second.m_pointer < smallestDataPtrRender)) {
				smallestDataPtrRender = data.second.m_pointer;
			}
		}
	}

	static void updatedSmallestPtr()
	{
		smallestDataPtr = nullptr;
		for (auto& data : m_vertexAttributePointers) {
			if (data.second.m_pointer && data.second.m_enabled &&
				(smallestDataPtr == nullptr || data.second.m_pointer < smallestDataPtr)) {
				smallestDataPtr = data.second.m_pointer;
			}
		}
	}

	static std::unordered_map<int, VertexAttributeData> m_vertexAttributePointersRender;
	static const void* smallestDataPtrRender;
	static std::unordered_map<int, VertexAttributeData> m_vertexAttributePointers;
	static const void* smallestDataPtr;
};

class GlBindBufferCommand
{
public:
	static GLuint getBoundBufferRender(GLenum target) { return m_boundBuffersRender[target]; }
	static void setBoundBufferRender(GLenum target, GLuint buffer) { m_boundBuffersRender[target] = buffer; }
	static void setBoundBuffer(GLenum target, GLuint buffer) { m_boundBuffers[target] = buffer; }
	static GLuint getBoundBuffer(GLenum target) { return m_boundBuffers[target]; }

	static void reset()
	{
		m_boundBuffersRender.clear();
		m_boundBuffers.clear();
	}

private:
	static std::unordered_map<GLenum, GLuint> m_boundBuffersRender;
	static std::unordered_map<GLenum, GLuint> m_boundBuffers;
};

class GlMapBufferRangeWriteAsyncCommand
{
public:
	static std::shared_ptr<std::vector<u8>> getData(GLuint buffer, GLsizeiptr length)
	{
		verifyBuffer(buffer, length);
		return m_TempData[buffer];
	}

	static void setTemp(GLenum target, GLintptr offset, GLsizeiptr length, GLbitfield access)
	{
		m_targetTemp = target;
		m_offsetTemp = offset;
		m_lengthTemp = length;
		m_accessTemp = access;
	}

	static GLenum getTempTarget() { return m_targetTemp; }
	static GLintptr getTempOffset() { return m_offsetTemp; }
	static GLsizeiptr getTempLength() { return m_lengthTemp; }
	static GLbitfield getTempAccess() { return m_accessTemp; }

	static void reset()
	{
		m_targetTemp = 0;
		m_offsetTemp = 0;
		m_lengthTemp = 0;
		m_accessTemp = 0;
		m_TempData.clear();
	}

	static const GLbitfield WRITE_ACCESS_ASYNC = GL_MAP_WRITE_BIT | GL_MAP_UNSYNCHRONIZED_BIT;

private:
	static void verifyBuffer(GLuint buffer, GLsizeiptr length)
	{
		if (m_TempData[buffer] == nullptr || static_cast<GLsizeiptr>(m_TempData[buffer]->size()) < length) {
			m_TempData[buffer] = std::make_shared<std::vector<u8>>(length);
		}
	}

	static GLenum m_targetTemp;
	static GLintptr m_offsetTemp;
	static GLsizeiptr m_lengthTemp;
	static GLbitfield m_accessTemp;
	static std::unordered_map<int, std::shared_ptr<std::vector<u8>>> m_TempData;
};

class GlMapBufferRangeReadAsyncCommand
{
public:
	static void executeOnRenderThread(GLenum target, GLintptr offset, GLsizeiptr length, GLbitfield access)
	{
		void* buffer_pointer = ptrMapBufferRange(target, offset, length, access);
		if (buffer_pointer == nullptr)
			return;

		const GLuint buffer = GlBindBufferCommand::getBoundBufferRender(target);
		std::shared_ptr<std::vector<u8>> dest;
		{
			std::unique_lock<std::mutex> lock(m_mapMutex);
			auto& spare = m_spareData[buffer];
			if (spare && spare.use_count() == 1) {
				dest = std::move(spare);
			}
		}

		if (!dest) {
			dest = std::make_shared<std::vector<u8>>(length);
		} else if (static_cast<GLsizeiptr>(dest->size()) < length) {
			dest->resize(length);
		}

		if (length > 0) {
			memcpy(dest->data(), buffer_pointer, length);
		}
		ptrUnmapBuffer(target);

		std::unique_lock<std::mutex> lock(m_mapMutex);
		auto old = std::move(m_data[buffer]);
		m_data[buffer] = std::move(dest);
		if (old && old.use_count() == 1 && !m_spareData[buffer]) {
			m_spareData[buffer] = std::move(old);
		}
	}

	static void* acquireSnapshot(GLuint buffer, GLsizeiptr length)
	{
		std::shared_ptr<std::vector<u8>> snapshot;
		{
			std::unique_lock<std::mutex> lock(m_mapMutex);
			auto& latest = m_data[buffer];
			if (!latest || static_cast<GLsizeiptr>(latest->size()) < length) {
				latest = std::make_shared<std::vector<u8>>(length);
			}
			snapshot = latest;
		}
		m_activeSnapshot = std::move(snapshot);
		m_activeReadBuffer = buffer;
		m_asyncReadMapped = true;
		return m_activeSnapshot->data();
	}

	static bool isMapped() { return m_asyncReadMapped; }

	static void releaseSnapshot()
	{
		m_asyncReadMapped = false;
		auto old = std::move(m_activeSnapshot);
		if (old) {
			std::unique_lock<std::mutex> lock(m_mapMutex);
			if (old.use_count() == 1 && !m_spareData[m_activeReadBuffer]) {
				m_spareData[m_activeReadBuffer] = std::move(old);
			}
		}
	}

	static void reset()
	{
		m_asyncReadMapped = false;
		m_activeReadBuffer = 0;
		m_activeSnapshot.reset();
		std::unique_lock<std::mutex> lock(m_mapMutex);
		m_data.clear();
		m_spareData.clear();
	}

private:
	static std::unordered_map<int, std::shared_ptr<std::vector<u8>>> m_data;
	static std::unordered_map<int, std::shared_ptr<std::vector<u8>>> m_spareData;
	static std::shared_ptr<std::vector<u8>> m_activeSnapshot;
	static GLuint m_activeReadBuffer;
	static bool m_asyncReadMapped;
	static std::mutex m_mapMutex;
};

#if defined(OS_ANDROID) && defined(EGL)
struct NativeFenceState
{
	std::mutex mutex;
	std::condition_variable cv;
	int fd = EGL_NO_NATIVE_FENCE_FD_ANDROID;
	bool ready = false;
	bool failed = false;

	~NativeFenceState()
	{
		if (fd >= 0) {
			close(fd);
			fd = EGL_NO_NATIVE_FENCE_FD_ANDROID;
		}
	}

	void signal(int _fd, bool _failed)
	{
		{
			std::lock_guard<std::mutex> lock(mutex);
			if (fd >= 0)
				close(fd);
			fd = _fd;
			failed = _failed;
			ready = true;
		}
		cv.notify_all();
	}

	bool waitAndConsume()
	{
		int localFd = EGL_NO_NATIVE_FENCE_FD_ANDROID;
		bool localFailed = false;
		{
			std::unique_lock<std::mutex> lock(mutex);
			cv.wait(lock, [this]() { return ready; });
			localFd = fd;
			localFailed = failed;
			fd = EGL_NO_NATIVE_FENCE_FD_ANDROID;
		}

		if (localFailed || localFd < 0)
			return false;

		struct pollfd pfd;
		pfd.fd = localFd;
		pfd.events = POLLIN;
		pfd.revents = 0;

		int ret = 0;
		do {
			ret = poll(&pfd, 1, -1);
		} while (ret < 0 && errno == EINTR);

		close(localFd);
		return ret > 0 && (pfd.revents & (POLLERR | POLLNVAL)) == 0;
	}
};

inline void createNativeFenceOnCurrentThread(const std::shared_ptr<NativeFenceState>& _state)
{
	if (!_state)
		return;

	if (ptrCreateSyncKHR == nullptr || ptrDestroySyncKHR == nullptr || ptrDupNativeFenceFDANDROID == nullptr) {
		_state->signal(EGL_NO_NATIVE_FENCE_FD_ANDROID, true);
		return;
	}

	EGLDisplay display = eglGetCurrentDisplay();
	if (display == EGL_NO_DISPLAY)
		display = eglGetDisplay(EGL_DEFAULT_DISPLAY);

	EGLSyncKHR sync = ptrCreateSyncKHR(display, EGL_SYNC_NATIVE_FENCE_ANDROID, nullptr);
	if (sync == EGL_NO_SYNC_KHR) {
		_state->signal(EGL_NO_NATIVE_FENCE_FD_ANDROID, true);
		return;
	}

	// EGL_ANDROID_native_fence_sync requires flushing the command stream before
	// duplicating the native fence file descriptor.
	ptrFlush();

	const int fenceFd = ptrDupNativeFenceFDANDROID(display, sync);
	ptrDestroySyncKHR(display, sync);

	if (fenceFd == EGL_NO_NATIVE_FENCE_FD_ANDROID) {
		_state->signal(EGL_NO_NATIVE_FENCE_FD_ANDROID, true);
		return;
	}

	_state->signal(fenceFd, false);
}

class EglNativeFenceQueue
{
public:
	static void push(std::shared_ptr<NativeFenceState> _state)
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		m_queue.push_back(std::move(_state));
	}

	static std::shared_ptr<NativeFenceState> pop()
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		if (m_queue.empty())
			return nullptr;
		auto state = std::move(m_queue.front());
		m_queue.pop_front();
		return state;
	}

	static void failAllAndClear()
	{
		std::deque<std::shared_ptr<NativeFenceState>> pending;
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			pending.swap(m_queue);
		}
		for (auto& state : pending) {
			if (state)
				state->signal(EGL_NO_NATIVE_FENCE_FD_ANDROID, true);
		}
	}

private:
	static std::mutex m_mutex;
	static std::deque<std::shared_ptr<NativeFenceState>> m_queue;
};
#endif

// ---------------------------------------------------------------------------
// Flat POD command structs encoded inline into CommandBatch
// ---------------------------------------------------------------------------

struct CmdBlendFunc {
	static constexpr CommandOpcode OPCODE = CommandOpcode::BlendFunc;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum sfactor, dfactor;
};

struct CmdBlendFuncSeparate {
	static constexpr CommandOpcode OPCODE = CommandOpcode::BlendFuncSeparate;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum sfactorcolor, dfactorcolor, sfactoralpha, dfactoralpha;
};

struct CmdPixelStorei {
	static constexpr CommandOpcode OPCODE = CommandOpcode::PixelStorei;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum pname;
	GLint param;
};

struct CmdClearColor {
	static constexpr CommandOpcode OPCODE = CommandOpcode::ClearColor;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLfloat red, green, blue, alpha;
};

struct CmdCullFace {
	static constexpr CommandOpcode OPCODE = CommandOpcode::CullFace;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum mode;
};

struct CmdDepthFunc {
	static constexpr CommandOpcode OPCODE = CommandOpcode::DepthFunc;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum func;
};

struct CmdDepthMask {
	static constexpr CommandOpcode OPCODE = CommandOpcode::DepthMask;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLboolean flag;
};

struct CmdDisable {
	static constexpr CommandOpcode OPCODE = CommandOpcode::Disable;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum cap;
};

struct CmdEnable {
	static constexpr CommandOpcode OPCODE = CommandOpcode::Enable;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum cap;
};

struct CmdDisablei {
	static constexpr CommandOpcode OPCODE = CommandOpcode::Disablei;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum target;
	GLuint index;
};

struct CmdEnablei {
	static constexpr CommandOpcode OPCODE = CommandOpcode::Enablei;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum target;
	GLuint index;
};

struct CmdPolygonOffset {
	static constexpr CommandOpcode OPCODE = CommandOpcode::PolygonOffset;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLfloat factor, units;
};

struct CmdScissor {
	static constexpr CommandOpcode OPCODE = CommandOpcode::Scissor;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLint x, y;
	GLsizei width, height;
};

struct CmdViewport {
	static constexpr CommandOpcode OPCODE = CommandOpcode::Viewport;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLint x, y;
	GLsizei width, height;
};

struct CmdBindTexture {
	static constexpr CommandOpcode OPCODE = CommandOpcode::BindTexture;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum target;
	GLuint texture;
};

struct CmdTexImage2D {
	static constexpr CommandOpcode OPCODE = CommandOpcode::TexImage2D;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum target;
	GLint level, internalformat;
	GLsizei width, height;
	GLint border;
	GLenum format, type;
	PayloadRef pixels;
};

struct CmdTexParameteri {
	static constexpr CommandOpcode OPCODE = CommandOpcode::TexParameteri;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum target, pname;
	GLint param;
};

struct CmdGetIntegerv {
	static constexpr CommandOpcode OPCODE = CommandOpcode::GetIntegerv;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum pname;
	GLint* data;
};

struct CmdGetString {
	static constexpr CommandOpcode OPCODE = CommandOpcode::GetString;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum name;
	const GLubyte** returnValue;
};

struct CmdReadPixels {
	static constexpr CommandOpcode OPCODE = CommandOpcode::ReadPixels;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL | CMD_FLAG_LOG_IF_SYNCED;
	CommandHeader header;
	GLint x, y;
	GLsizei width, height;
	GLenum format, type;
	void* pixels;
};

struct CmdReadPixelsAsync {
	static constexpr CommandOpcode OPCODE = CommandOpcode::ReadPixelsAsync;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLint x, y;
	GLsizei width, height;
	GLenum format, type;
};

struct CmdTexSubImage2D {
	static constexpr CommandOpcode OPCODE = CommandOpcode::TexSubImage2D;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum target;
	GLint level, xoffset, yoffset;
	GLsizei width, height;
	GLenum format, type;
	PayloadRef pixels;
};

struct CmdDrawArrays {
	static constexpr CommandOpcode OPCODE = CommandOpcode::DrawArrays;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum mode;
	GLint first;
	GLsizei count;
};

struct CmdDrawArraysUnbuffered {
	static constexpr CommandOpcode OPCODE = CommandOpcode::DrawArraysUnbuffered;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum mode;
	GLint first;
	GLsizei count;
	PayloadRef data;
};

struct CmdGetError {
	static constexpr CommandOpcode OPCODE = CommandOpcode::GetError;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL | CMD_FLAG_LOG_IF_SYNCED;
	CommandHeader header;
	GLenum* returnValue;
};

struct CmdDrawElementsUnbuffered {
	static constexpr CommandOpcode OPCODE = CommandOpcode::DrawElementsUnbuffered;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum mode;
	GLsizei count;
	GLenum type;
	PayloadRef data;
	PayloadRef indices;
};

struct CmdLineWidth {
	static constexpr CommandOpcode OPCODE = CommandOpcode::LineWidth;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLfloat width;
};

struct CmdClear {
	static constexpr CommandOpcode OPCODE = CommandOpcode::Clear;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLbitfield mask;
};

struct CmdClearBufferfv {
	static constexpr CommandOpcode OPCODE = CommandOpcode::ClearBufferfv;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum buffer;
	GLint drawbuffer;
	PayloadRef value;
};

struct CmdGetFloatv {
	static constexpr CommandOpcode OPCODE = CommandOpcode::GetFloatv;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum pname;
	GLfloat* data;
};

struct CmdDeleteTextures {
	static constexpr CommandOpcode OPCODE = CommandOpcode::DeleteTextures;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLsizei n;
	PayloadRef textures;
};

struct CmdGenTextures {
	static constexpr CommandOpcode OPCODE = CommandOpcode::GenTextures;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLsizei n;
	GLuint* textures;
};

struct CmdTexParameterf {
	static constexpr CommandOpcode OPCODE = CommandOpcode::TexParameterf;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum target, pname;
	GLfloat param;
};

struct CmdActiveTexture {
	static constexpr CommandOpcode OPCODE = CommandOpcode::ActiveTexture;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum texture;
};

struct CmdBlendColor {
	static constexpr CommandOpcode OPCODE = CommandOpcode::BlendColor;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLfloat red, green, blue, alpha;
};

struct CmdReadBuffer {
	static constexpr CommandOpcode OPCODE = CommandOpcode::ReadBuffer;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum src;
};

struct CmdCreateShader {
	static constexpr CommandOpcode OPCODE = CommandOpcode::CreateShader;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL | CMD_FLAG_LOG_IF_SYNCED;
	CommandHeader header;
	GLenum type;
	GLuint* returnValue;
};

struct CmdCompileShader {
	static constexpr CommandOpcode OPCODE = CommandOpcode::CompileShader;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLuint shader;
};

struct CmdShaderSource {
	static constexpr CommandOpcode OPCODE = CommandOpcode::ShaderSource;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLuint shader;
	GLsizei count;
	// Packed blob: [uint32_t len_0..len_{count-1}][raw bytes of str_0..str_{count-1}]
	PayloadRef packedStrings;
};

struct CmdCreateProgram {
	static constexpr CommandOpcode OPCODE = CommandOpcode::CreateProgram;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL | CMD_FLAG_LOG_IF_SYNCED;
	CommandHeader header;
	GLuint* returnValue;
};

struct CmdAttachShader {
	static constexpr CommandOpcode OPCODE = CommandOpcode::AttachShader;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLuint program, shader;
};

struct CmdLinkProgram {
	static constexpr CommandOpcode OPCODE = CommandOpcode::LinkProgram;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLuint program;
};

struct CmdMaxShaderCompilerThreads {
	static constexpr CommandOpcode OPCODE = CommandOpcode::MaxShaderCompilerThreads;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLuint count;
};

struct CmdUseProgram {
	static constexpr CommandOpcode OPCODE = CommandOpcode::UseProgram;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLuint program;
};

struct CmdGetUniformLocation {
	static constexpr CommandOpcode OPCODE = CommandOpcode::GetUniformLocation;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL | CMD_FLAG_LOG_IF_SYNCED;
	CommandHeader header;
	GLuint program;
	const GLchar* name;
	GLint* returnValue;
};

struct CmdUniform1i {
	static constexpr CommandOpcode OPCODE = CommandOpcode::Uniform1i;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLint location, v0;
};

struct CmdUniform1f {
	static constexpr CommandOpcode OPCODE = CommandOpcode::Uniform1f;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLint location;
	GLfloat v0;
};

struct CmdUniform2f {
	static constexpr CommandOpcode OPCODE = CommandOpcode::Uniform2f;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLint location;
	GLfloat v0, v1;
};

struct CmdUniform2i {
	static constexpr CommandOpcode OPCODE = CommandOpcode::Uniform2i;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLint location, v0, v1;
};

struct CmdUniform4i {
	static constexpr CommandOpcode OPCODE = CommandOpcode::Uniform4i;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLint location, v0, v1, v2, v3;
};

struct CmdUniform4f {
	static constexpr CommandOpcode OPCODE = CommandOpcode::Uniform4f;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLint location;
	GLfloat v0, v1, v2, v3;
};

struct CmdUniform3fv {
	static constexpr CommandOpcode OPCODE = CommandOpcode::Uniform3fv;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLint location;
	GLsizei count;
	PayloadRef value;
};

struct CmdUniform4fv {
	static constexpr CommandOpcode OPCODE = CommandOpcode::Uniform4fv;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLint location;
	GLsizei count;
	PayloadRef value;
};

struct CmdDetachShader {
	static constexpr CommandOpcode OPCODE = CommandOpcode::DetachShader;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLuint program, shader;
};

struct CmdDeleteShader {
	static constexpr CommandOpcode OPCODE = CommandOpcode::DeleteShader;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLuint shader;
};

struct CmdDeleteProgram {
	static constexpr CommandOpcode OPCODE = CommandOpcode::DeleteProgram;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLuint program;
};

struct CmdGetProgramInfoLog {
	static constexpr CommandOpcode OPCODE = CommandOpcode::GetProgramInfoLog;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL | CMD_FLAG_LOG_IF_SYNCED;
	CommandHeader header;
	GLuint program;
	GLsizei bufSize;
	GLsizei* length;
	GLchar* infoLog;
};

struct CmdGetShaderInfoLog {
	static constexpr CommandOpcode OPCODE = CommandOpcode::GetShaderInfoLog;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL | CMD_FLAG_LOG_IF_SYNCED;
	CommandHeader header;
	GLuint shader;
	GLsizei bufSize;
	GLsizei* length;
	GLchar* infoLog;
};

struct CmdGetShaderiv {
	static constexpr CommandOpcode OPCODE = CommandOpcode::GetShaderiv;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL | CMD_FLAG_LOG_IF_SYNCED;
	CommandHeader header;
	GLuint shader;
	GLenum pname;
	GLint* params;
};

struct CmdGetProgramiv {
	static constexpr CommandOpcode OPCODE = CommandOpcode::GetProgramiv;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL | CMD_FLAG_LOG_IF_SYNCED;
	CommandHeader header;
	GLuint program;
	GLenum pname;
	GLint* params;
};

struct CmdEnableVertexAttribArray {
	static constexpr CommandOpcode OPCODE = CommandOpcode::EnableVertexAttribArray;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLuint index;
};

struct CmdDisableVertexAttribArray {
	static constexpr CommandOpcode OPCODE = CommandOpcode::DisableVertexAttribArray;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLuint index;
};

struct CmdVertexAttribPointerBuffered {
	static constexpr CommandOpcode OPCODE = CommandOpcode::VertexAttribPointerBuffered;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLuint index;
	GLint size;
	GLenum type;
	GLboolean normalized;
	GLsizei stride;
	const void* pointer;
};

struct CmdVertexAttribPointerUnbuffered {
	static constexpr CommandOpcode OPCODE = CommandOpcode::VertexAttribPointerUnbuffered;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLuint index;
	GLint size;
	GLenum type;
	GLboolean normalized;
	GLsizei stride;
	const void* pointer;
};

struct CmdBindAttribLocation {
	static constexpr CommandOpcode OPCODE = CommandOpcode::BindAttribLocation;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL | CMD_FLAG_LOG_IF_SYNCED;
	CommandHeader header;
	GLuint program, index;
	const GLchar* name;
};

struct CmdVertexAttrib1f {
	static constexpr CommandOpcode OPCODE = CommandOpcode::VertexAttrib1f;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLuint index;
	GLfloat x;
};

struct CmdVertexAttrib4f {
	static constexpr CommandOpcode OPCODE = CommandOpcode::VertexAttrib4f;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLuint index;
	GLfloat x, y, z, w;
};

struct CmdVertexAttrib4fv {
	static constexpr CommandOpcode OPCODE = CommandOpcode::VertexAttrib4fv;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLuint index;
	PayloadRef v;
};

struct CmdDepthRangef {
	static constexpr CommandOpcode OPCODE = CommandOpcode::DepthRangef;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLfloat n, f;
};

struct CmdClearDepthf {
	static constexpr CommandOpcode OPCODE = CommandOpcode::ClearDepthf;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLfloat d;
};

struct CmdDrawBuffers {
	static constexpr CommandOpcode OPCODE = CommandOpcode::DrawBuffers;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLsizei n;
	PayloadRef bufs;
};

struct CmdGenFramebuffers {
	static constexpr CommandOpcode OPCODE = CommandOpcode::GenFramebuffers;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLsizei n;
	GLuint* framebuffers;
};

struct CmdBindFramebuffer {
	static constexpr CommandOpcode OPCODE = CommandOpcode::BindFramebuffer;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum target;
	GLuint framebuffer;
};

struct CmdDeleteFramebuffers {
	static constexpr CommandOpcode OPCODE = CommandOpcode::DeleteFramebuffers;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLsizei n;
	PayloadRef framebuffers;
};

struct CmdFramebufferTexture2D {
	static constexpr CommandOpcode OPCODE = CommandOpcode::FramebufferTexture2D;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum target, attachment, textarget;
	GLuint texture;
	GLint level;
};

struct CmdTexImage2DMultisample {
	static constexpr CommandOpcode OPCODE = CommandOpcode::TexImage2DMultisample;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum target;
	GLsizei samples;
	GLenum internalformat;
	GLsizei width, height;
	GLboolean fixedsamplelocations;
};

struct CmdTexStorage2DMultisample {
	static constexpr CommandOpcode OPCODE = CommandOpcode::TexStorage2DMultisample;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum target;
	GLsizei samples;
	GLenum internalformat;
	GLsizei width, height;
	GLboolean fixedsamplelocations;
};

struct CmdGenRenderbuffers {
	static constexpr CommandOpcode OPCODE = CommandOpcode::GenRenderbuffers;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLsizei n;
	GLuint* renderbuffers;
};

struct CmdBindRenderbuffer {
	static constexpr CommandOpcode OPCODE = CommandOpcode::BindRenderbuffer;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum target;
	GLuint renderbuffer;
};

struct CmdRenderbufferStorage {
	static constexpr CommandOpcode OPCODE = CommandOpcode::RenderbufferStorage;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum target, internalformat;
	GLsizei width, height;
};

struct CmdDeleteRenderbuffers {
	static constexpr CommandOpcode OPCODE = CommandOpcode::DeleteRenderbuffers;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLsizei n;
	PayloadRef renderbuffers;
};

struct CmdFramebufferRenderbuffer {
	static constexpr CommandOpcode OPCODE = CommandOpcode::FramebufferRenderbuffer;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum target, attachment, renderbuffertarget;
	GLuint renderbuffer;
};

struct CmdCheckFramebufferStatus {
	static constexpr CommandOpcode OPCODE = CommandOpcode::CheckFramebufferStatus;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL | CMD_FLAG_LOG_IF_SYNCED;
	CommandHeader header;
	GLenum target;
	GLenum* returnValue;
};

struct CmdBlitFramebuffer {
	static constexpr CommandOpcode OPCODE = CommandOpcode::BlitFramebuffer;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLint srcX0, srcY0, srcX1, srcY1;
	GLint dstX0, dstY0, dstX1, dstY1;
	GLbitfield mask;
	GLenum filter;
};

struct CmdGenVertexArrays {
	static constexpr CommandOpcode OPCODE = CommandOpcode::GenVertexArrays;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLsizei n;
	GLuint* arrays;
};

struct CmdBindVertexArray {
	static constexpr CommandOpcode OPCODE = CommandOpcode::BindVertexArray;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLuint array;
};

struct CmdDeleteVertexArrays {
	static constexpr CommandOpcode OPCODE = CommandOpcode::DeleteVertexArrays;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLsizei n;
	PayloadRef arrays;
};

struct CmdGenBuffers {
	static constexpr CommandOpcode OPCODE = CommandOpcode::GenBuffers;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLsizei n;
	GLuint* buffers;
};

struct CmdBindBuffer {
	static constexpr CommandOpcode OPCODE = CommandOpcode::BindBuffer;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum target;
	GLuint buffer;
};

struct CmdBufferData {
	static constexpr CommandOpcode OPCODE = CommandOpcode::BufferData;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum target;
	GLsizeiptr size;
	GLenum usage;
	PayloadRef data;
};

struct CmdMapBuffer {
	static constexpr CommandOpcode OPCODE = CommandOpcode::MapBuffer;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum target, access;
};

struct CmdMapBufferRange {
	static constexpr CommandOpcode OPCODE = CommandOpcode::MapBufferRange;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL | CMD_FLAG_LOG_IF_SYNCED;
	CommandHeader header;
	GLenum target;
	GLintptr offset;
	GLsizeiptr length;
	GLbitfield access;
	void** returnValue;
};

struct CmdMapBufferRangeWriteAsync {
	static constexpr CommandOpcode OPCODE = CommandOpcode::MapBufferRangeWriteAsync;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum target;
	GLintptr offset;
	GLsizeiptr length;
	GLbitfield access;
	PayloadRef data;
};

struct CmdMapBufferRangeReadAsync {
	static constexpr CommandOpcode OPCODE = CommandOpcode::MapBufferRangeReadAsync;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum target;
	GLintptr offset;
	GLsizeiptr length;
	GLbitfield access;
};

struct CmdUnmapBufferAsync {
	static constexpr CommandOpcode OPCODE = CommandOpcode::UnmapBufferAsync;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum target;
};

struct CmdDeleteBuffers {
	static constexpr CommandOpcode OPCODE = CommandOpcode::DeleteBuffers;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLsizei n;
	PayloadRef buffers;
};

struct CmdBindImageTexture {
	static constexpr CommandOpcode OPCODE = CommandOpcode::BindImageTexture;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLuint unit, texture;
	GLint level;
	GLboolean layered;
	GLint layer;
	GLenum access, format;
};

struct CmdMemoryBarrier {
	static constexpr CommandOpcode OPCODE = CommandOpcode::MemoryBarrier;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLbitfield barriers;
};

struct CmdTextureBarrier {
	static constexpr CommandOpcode OPCODE = CommandOpcode::TextureBarrier;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
};

struct CmdTextureBarrierNV {
	static constexpr CommandOpcode OPCODE = CommandOpcode::TextureBarrierNV;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
};

struct CmdGetStringi {
	static constexpr CommandOpcode OPCODE = CommandOpcode::GetStringi;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum name;
	GLuint index;
	const GLubyte** returnValue;
};

struct CmdInvalidateFramebuffer {
	static constexpr CommandOpcode OPCODE = CommandOpcode::InvalidateFramebuffer;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum target;
	GLsizei numAttachments;
	PayloadRef attachments;
};

struct CmdBufferStorage {
	static constexpr CommandOpcode OPCODE = CommandOpcode::BufferStorage;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum target;
	GLsizeiptr size;
	GLbitfield flags;
	PayloadRef data;
};

struct CmdFenceSync {
	static constexpr CommandOpcode OPCODE = CommandOpcode::FenceSync;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum condition;
	GLbitfield flags;
	GLsync* returnValue;
};

struct CmdClientWaitSync {
	static constexpr CommandOpcode OPCODE = CommandOpcode::ClientWaitSync;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLsync sync;
	GLbitfield flags;
	GLuint64 timeout;
};

struct CmdDeleteSync {
	static constexpr CommandOpcode OPCODE = CommandOpcode::DeleteSync;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLsync sync;
};

struct CmdGetUniformBlockIndex {
	static constexpr CommandOpcode OPCODE = CommandOpcode::GetUniformBlockIndex;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL | CMD_FLAG_LOG_IF_SYNCED;
	CommandHeader header;
	GLuint program;
	const GLchar* uniformBlockName;
	GLuint* returnValue;
};

struct CmdUniformBlockBinding {
	static constexpr CommandOpcode OPCODE = CommandOpcode::UniformBlockBinding;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLuint program, uniformBlockIndex, uniformBlockBinding;
};

struct CmdGetActiveUniformBlockiv {
	static constexpr CommandOpcode OPCODE = CommandOpcode::GetActiveUniformBlockiv;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL | CMD_FLAG_LOG_IF_SYNCED;
	CommandHeader header;
	GLuint program, uniformBlockIndex;
	GLenum pname;
	GLint* params;
};

struct CmdGetUniformIndices {
	static constexpr CommandOpcode OPCODE = CommandOpcode::GetUniformIndices;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL | CMD_FLAG_LOG_IF_SYNCED;
	CommandHeader header;
	GLuint program;
	GLsizei uniformCount;
	const GLchar* const* uniformNames;
	GLuint* uniformIndices;
};

struct CmdGetActiveUniformsiv {
	static constexpr CommandOpcode OPCODE = CommandOpcode::GetActiveUniformsiv;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL | CMD_FLAG_LOG_IF_SYNCED;
	CommandHeader header;
	GLuint program;
	GLsizei uniformCount;
	const GLuint* uniformIndices;
	GLenum pname;
	GLint* params;
};

struct CmdBindBufferBase {
	static constexpr CommandOpcode OPCODE = CommandOpcode::BindBufferBase;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum target;
	GLuint index, buffer;
};

struct CmdBindBufferRange {
	static constexpr CommandOpcode OPCODE = CommandOpcode::BindBufferRange;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum target;
	GLuint index, buffer;
	GLintptr offset;
	GLsizeiptr size;
};

struct CmdBufferSubData {
	static constexpr CommandOpcode OPCODE = CommandOpcode::BufferSubData;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum target;
	GLintptr offset;
	GLsizeiptr size;
	PayloadRef data;
};

struct CmdGetProgramBinary {
	static constexpr CommandOpcode OPCODE = CommandOpcode::GetProgramBinary;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL | CMD_FLAG_LOG_IF_SYNCED;
	CommandHeader header;
	GLuint program;
	GLsizei bufSize;
	GLsizei* length;
	GLenum* binaryFormat;
	void* binary;
};

struct CmdProgramBinary {
	static constexpr CommandOpcode OPCODE = CommandOpcode::ProgramBinary;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLuint program;
	GLenum binaryFormat;
	GLsizei length;
	PayloadRef binary;
};

struct CmdProgramParameteri {
	static constexpr CommandOpcode OPCODE = CommandOpcode::ProgramParameteri;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLuint program;
	GLenum pname;
	GLint value;
};

struct CmdTexStorage2D {
	static constexpr CommandOpcode OPCODE = CommandOpcode::TexStorage2D;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum target;
	GLsizei levels;
	GLenum internalformat;
	GLsizei width, height;
};

struct CmdTextureStorage2D {
	static constexpr CommandOpcode OPCODE = CommandOpcode::TextureStorage2D;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLuint texture;
	GLsizei levels;
	GLenum internalformat;
	GLsizei width, height;
};

struct CmdTextureSubImage2D {
	static constexpr CommandOpcode OPCODE = CommandOpcode::TextureSubImage2D;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLuint texture;
	GLint level, xoffset, yoffset;
	GLsizei width, height;
	GLenum format, type;
	PayloadRef pixels;
};

struct CmdTextureStorage2DMultisample {
	static constexpr CommandOpcode OPCODE = CommandOpcode::TextureStorage2DMultisample;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLuint texture;
	GLenum target;
	GLsizei samples;
	GLenum internalformat;
	GLsizei width, height;
	GLboolean fixedsamplelocations;
};

struct CmdTextureParameteri {
	static constexpr CommandOpcode OPCODE = CommandOpcode::TextureParameteri;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLuint texture;
	GLenum pname;
	GLint param;
};

struct CmdTextureParameterf {
	static constexpr CommandOpcode OPCODE = CommandOpcode::TextureParameterf;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLuint texture;
	GLenum pname;
	GLfloat param;
};

struct CmdCreateTextures {
	static constexpr CommandOpcode OPCODE = CommandOpcode::CreateTextures;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum target;
	GLsizei n;
	GLuint* textures;
};

struct CmdCreateBuffers {
	static constexpr CommandOpcode OPCODE = CommandOpcode::CreateBuffers;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLsizei n;
	GLuint* buffers;
};

struct CmdCreateFramebuffers {
	static constexpr CommandOpcode OPCODE = CommandOpcode::CreateFramebuffers;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLsizei n;
	GLuint* framebuffers;
};

struct CmdNamedFramebufferTexture {
	static constexpr CommandOpcode OPCODE = CommandOpcode::NamedFramebufferTexture;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLuint framebuffer;
	GLenum attachment;
	GLuint texture;
	GLint level;
};

struct CmdDrawRangeElementsBaseVertex {
	static constexpr CommandOpcode OPCODE = CommandOpcode::DrawRangeElementsBaseVertex;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum mode;
	GLuint start, end;
	GLsizei count;
	GLenum type;
	const u16* indices;
	GLint basevertex;
};

struct CmdFlushMappedBufferRange {
	static constexpr CommandOpcode OPCODE = CommandOpcode::FlushMappedBufferRange;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum target;
	GLintptr offset;
	GLsizeiptr length;
};

struct CmdFinish {
	static constexpr CommandOpcode OPCODE = CommandOpcode::Finish;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL | CMD_FLAG_LOG_IF_SYNCED;
	CommandHeader header;
};

struct CmdFlush {
	static constexpr CommandOpcode OPCODE = CommandOpcode::Flush;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL | CMD_FLAG_LOG_IF_SYNCED;
	CommandHeader header;
};

struct CmdCopyTexImage2D {
	static constexpr CommandOpcode OPCODE = CommandOpcode::CopyTexImage2D;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum target;
	GLint level;
	GLenum internalformat;
	GLint x, y;
	GLsizei width, height;
	GLint border;
};

struct CmdDebugMessageCallback {
	static constexpr CommandOpcode OPCODE = CommandOpcode::DebugMessageCallback;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLDEBUGPROC callback;
	const void* userParam;
};

struct CmdDebugMessageControl {
	static constexpr CommandOpcode OPCODE = CommandOpcode::DebugMessageControl;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum source, type, severity;
	GLsizei count;
	const GLuint* ids;
	GLboolean enabled;
};

struct CmdEGLImageTargetTexture2DOES {
	static constexpr CommandOpcode OPCODE = CommandOpcode::EGLImageTargetTexture2DOES;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum target;
	void* image;
};

struct CmdEGLImageTargetRenderbufferStorageOES {
	static constexpr CommandOpcode OPCODE = CommandOpcode::EGLImageTargetRenderbufferStorageOES;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
	GLenum target;
	void* image;
};

struct CmdShutdown {
	static constexpr CommandOpcode OPCODE = CommandOpcode::Shutdown;
	static constexpr uint16_t FLAGS = CMD_FLAG_NONE;
	CommandHeader header;
};

#if defined(OS_ANDROID)
struct CmdEglGetNativeClientBufferANDROID {
	static constexpr CommandOpcode OPCODE = CommandOpcode::EglGetNativeClientBufferANDROID;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL | CMD_FLAG_LOG_IF_SYNCED;
	CommandHeader header;
	const struct AHardwareBuffer* buffer;
	EGLClientBuffer* returnValue;
};

#ifdef EGL
struct CmdEglCreateNativeFenceFD {
	static constexpr CommandOpcode OPCODE = CommandOpcode::EglCreateNativeFenceFD;
	static constexpr uint16_t FLAGS = CMD_FLAG_IS_GL;
	CommandHeader header;
};
#endif
#endif

#ifdef MUPENPLUSAPI
struct CmdCoreVideoInit {
	static constexpr CommandOpcode OPCODE = CommandOpcode::CoreVideoInit;
	static constexpr uint16_t FLAGS = CMD_FLAG_NONE;
	CommandHeader header;
	m64p_error* returnValue;
};

struct CmdCoreVideoQuit {
	static constexpr CommandOpcode OPCODE = CommandOpcode::CoreVideoQuit;
	static constexpr uint16_t FLAGS = CMD_FLAG_NONE;
	CommandHeader header;
};

struct CmdCoreVideoSetVideoMode {
	static constexpr CommandOpcode OPCODE = CommandOpcode::CoreVideoSetVideoMode;
	static constexpr uint16_t FLAGS = CMD_FLAG_NONE;
	CommandHeader header;
	int screenWidth, screenHeight, bitsPerPixel;
	m64p_video_mode mode;
	m64p_video_flags flags;
	m64p_error* returnValue;
};

struct CmdCoreVideoSetVideoModeWithRate {
	static constexpr CommandOpcode OPCODE = CommandOpcode::CoreVideoSetVideoModeWithRate;
	static constexpr uint16_t FLAGS = CMD_FLAG_NONE;
	CommandHeader header;
	int screenWidth, screenHeight, refreshRate, bitsPerPixel;
	m64p_video_mode mode;
	m64p_video_flags flags;
	m64p_error* returnValue;
};

struct CmdCoreVideoGLSetAttribute {
	static constexpr CommandOpcode OPCODE = CommandOpcode::CoreVideoGLSetAttribute;
	static constexpr uint16_t FLAGS = CMD_FLAG_NONE;
	CommandHeader header;
	m64p_GLattr attribute;
	int value;
};

struct CmdCoreVideoGLGetAttribute {
	static constexpr CommandOpcode OPCODE = CommandOpcode::CoreVideoGLGetAttribute;
	static constexpr uint16_t FLAGS = CMD_FLAG_NONE;
	CommandHeader header;
	m64p_GLattr attribute;
	int* value;
};

struct CmdCoreVideoGLSwapBuffers {
	static constexpr CommandOpcode OPCODE = CommandOpcode::CoreVideoGLSwapBuffers;
	static constexpr uint16_t FLAGS = CMD_FLAG_NONE;
	CommandHeader header;
};
#else
struct CmdWindowsStart {
	static constexpr CommandOpcode OPCODE = CommandOpcode::WindowsStart;
	static constexpr uint16_t FLAGS = CMD_FLAG_NONE;
	CommandHeader header;
	bool* returnValue;
};

struct CmdWindowsStop {
	static constexpr CommandOpcode OPCODE = CommandOpcode::WindowsStop;
	static constexpr uint16_t FLAGS = CMD_FLAG_NONE;
	CommandHeader header;
};

struct CmdWindowsSwapBuffers {
	static constexpr CommandOpcode OPCODE = CommandOpcode::WindowsSwapBuffers;
	static constexpr uint16_t FLAGS = CMD_FLAG_NONE;
	CommandHeader header;
};
#endif

// Dispatches a single encoded command on the GL thread.
// Returns true if the render loop should shut down.
bool dispatchCommand(const CommandHeader* _cmd);

}
