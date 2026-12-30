#include <Config.h>
#include <CRC.h>
#include "GLFunctions.h"
#include "opengl_Attributes.h"
#include "opengl_BufferedDrawer.h"

#ifdef __NEON_OPT
#include <arm_neon.h>
#endif

using namespace graphics;
using namespace opengl;

const u32 BufferedDrawer::m_bufMaxSize = 8 * 1024 * 1024; // 8 MB
#ifndef GL_DEBUG
const GLbitfield BufferedDrawer::m_bufAccessBits = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
const GLbitfield BufferedDrawer::m_bufMapBits = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
#else
const GLbitfield BufferedDrawer::m_bufAccessBits = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT;
const GLbitfield BufferedDrawer::m_bufMapBits = GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_FLUSH_EXPLICIT_BIT;
#endif

BufferedDrawer::BufferedDrawer(const GLInfo & _glinfo, CachedVertexAttribArray * _cachedAttribArray, CachedBindBuffer * _bindBuffer)
: m_glInfo(_glinfo)
, m_useFenceSync(!_glinfo.isGLES2 && IS_GL_FUNCTION_VALID(FenceSync) && IS_GL_FUNCTION_VALID(ClientWaitSync) && IS_GL_FUNCTION_VALID(DeleteSync))
, m_cachedAttribArray(_cachedAttribArray)
, m_bindBuffer(_bindBuffer)
{
	m_vertices.resize(VERTBUFF_SIZE);
	/* Init buffers for rects */
	glGenVertexArrays(1, &m_rectsBuffers.vao);
	glBindVertexArray(m_rectsBuffers.vao);
	_initBuffer(m_rectsBuffers.vbo, m_bufMaxSize);
	m_cachedAttribArray->enableVertexAttribArray(rectAttrib::position, true);
	m_cachedAttribArray->enableVertexAttribArray(rectAttrib::texcoord0, true);
	m_cachedAttribArray->enableVertexAttribArray(rectAttrib::texcoord1, true);
	m_cachedAttribArray->enableVertexAttribArray(rectAttrib::barycoords, true);
	glVertexAttribPointer(rectAttrib::position, 4, GL_FLOAT, GL_FALSE, sizeof(RectVertex), (const GLvoid *)(offsetof(RectVertex, x)));
	glVertexAttribPointer(rectAttrib::texcoord0, 2, GL_FLOAT, GL_FALSE, sizeof(RectVertex), (const GLvoid *)(offsetof(RectVertex, s0)));
	glVertexAttribPointer(rectAttrib::texcoord1, 2, GL_FLOAT, GL_FALSE, sizeof(RectVertex), (const GLvoid *)(offsetof(RectVertex, s1)));
	if (_glinfo.coverage)
		glVertexAttribPointer(rectAttrib::barycoords, 2, GL_FLOAT, GL_FALSE, sizeof(RectVertex), (const GLvoid *)(offsetof(RectVertex, bc0)));

	/* Init buffers for triangles */
	glGenVertexArrays(1, &m_trisBuffers.vao);
	glBindVertexArray(m_trisBuffers.vao);
	_initBuffer(m_trisBuffers.vbo, m_bufMaxSize);
	_initBuffer(m_trisBuffers.ebo, m_bufMaxSize);
	m_cachedAttribArray->enableVertexAttribArray(triangleAttrib::position, true);
	m_cachedAttribArray->enableVertexAttribArray(triangleAttrib::color, true);
	m_cachedAttribArray->enableVertexAttribArray(triangleAttrib::texcoord, true);
	m_cachedAttribArray->enableVertexAttribArray(triangleAttrib::modify, true);
	m_cachedAttribArray->enableVertexAttribArray(triangleAttrib::numlights, false);
	glVertexAttribPointer(triangleAttrib::position, 4, GL_FLOAT, GL_FALSE, sizeof(Vertex), (const GLvoid *)(offsetof(Vertex, x)));
	glVertexAttribPointer(triangleAttrib::color, 4, GL_FLOAT, GL_FALSE, sizeof(Vertex), (const GLvoid *)(offsetof(Vertex, r)));
	glVertexAttribPointer(triangleAttrib::texcoord, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex), (const GLvoid *)(offsetof(Vertex, s)));
	glVertexAttribPointer(triangleAttrib::modify, 4, GL_BYTE, GL_TRUE, sizeof(Vertex), (const GLvoid *)(offsetof(Vertex, modify)));
	if (_glinfo.coverage) {
		m_cachedAttribArray->enableVertexAttribArray(triangleAttrib::barycoords, true);
		glVertexAttribPointer(triangleAttrib::barycoords, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex), (const GLvoid*)(offsetof(Vertex, bc0)));
	}
}

void BufferedDrawer::_initBuffer(Buffer & _buffer, GLuint _bufSize)
{
	_buffer.size = _bufSize;
	glGenBuffers(1, &_buffer.handle);
	m_bindBuffer->bind(Parameter(_buffer.type), ObjectHandle(_buffer.handle));
	if (m_glInfo.bufferStorage) {
		glBufferStorage(_buffer.type, _bufSize, nullptr, m_bufAccessBits);
		_buffer.data = (GLubyte*)glMapBufferRange(_buffer.type, 0, _bufSize, m_bufMapBits);
		if (_buffer.data == nullptr)
			LOG(LOG_ERROR, "Failed to persistently map %u bytes of buffer 0x%x; "
				"draws using it will be skipped", _bufSize, _buffer.type);
	} else {
		glBufferData(_buffer.type, _bufSize, nullptr, GL_DYNAMIC_DRAW);
	}
}

void BufferedDrawer::_destroyBufferFences(Buffer & _buffer)
{
	if (!m_useFenceSync)
		return;

	for (GLsync & fence : _buffer.regionFence) {
		if (fence != nullptr) {
			glDeleteSync(fence);
			fence = nullptr;
		}
	}
	_buffer.fence0Pending = false;
}

void BufferedDrawer::_syncBufferBeforeWrite(Buffer & _buffer, u32 _dataSize)
{
	const GLintptr halfSize = static_cast<GLintptr>(_buffer.size / 2);

	if (m_glInfo.bufferStorage && m_useFenceSync) {
		// Once offset has moved past the midpoint, no further draws before the
		// next wrap will read [0, halfSize), so fence region 0 now (after the
		// previous draw that may have straddled the midpoint was queued).
		if (_buffer.offset >= halfSize && !_buffer.fence0Pending) {
			if (_buffer.regionFence[0] != nullptr) {
				glDeleteSync(_buffer.regionFence[0]);
			}
			_buffer.regionFence[0] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
			_buffer.fence0Pending = true;
		}
	}

	if (_buffer.offset + _dataSize >= _buffer.size) {
		if (m_glInfo.bufferStorage && m_useFenceSync) {
			if (_buffer.regionFence[1] != nullptr) {
				glDeleteSync(_buffer.regionFence[1]);
			}
			_buffer.regionFence[1] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);

			if (_buffer.regionFence[0] != nullptr) {
				glClientWaitSync(_buffer.regionFence[0], GL_SYNC_FLUSH_COMMANDS_BIT, GL_TIMEOUT_IGNORED);
				glDeleteSync(_buffer.regionFence[0]);
				_buffer.regionFence[0] = nullptr;
			} else if (!_buffer.fence0Pending && _buffer.regionFence[1] != nullptr) {
				// Degenerate case: wrapped before any subsequent draw fenced region 0.
				glClientWaitSync(_buffer.regionFence[1], GL_SYNC_FLUSH_COMMANDS_BIT, GL_TIMEOUT_IGNORED);
				glDeleteSync(_buffer.regionFence[1]);
				_buffer.regionFence[1] = nullptr;
			}
			_buffer.fence0Pending = false;
		}
		_buffer.offset = 0;
		_buffer.pos = 0;
	}

	if (m_glInfo.bufferStorage && m_useFenceSync &&
		_buffer.offset + _dataSize > halfSize && _buffer.regionFence[1] != nullptr) {
		glClientWaitSync(_buffer.regionFence[1], GL_SYNC_FLUSH_COMMANDS_BIT, GL_TIMEOUT_IGNORED);
		glDeleteSync(_buffer.regionFence[1]);
		_buffer.regionFence[1] = nullptr;
	}
}

BufferedDrawer::~BufferedDrawer()
{
	_destroyBufferFences(m_rectsBuffers.vbo);
	_destroyBufferFences(m_trisBuffers.vbo);
	_destroyBufferFences(m_trisBuffers.ebo);
	m_bindBuffer->bind(Parameter(GL_ARRAY_BUFFER), ObjectHandle::null);
	m_bindBuffer->bind(Parameter(GL_ELEMENT_ARRAY_BUFFER), ObjectHandle::null);
	GLuint buffers[3] = { m_rectsBuffers.vbo.handle, m_trisBuffers.vbo.handle, m_trisBuffers.ebo.handle };
	glDeleteBuffers(3, buffers);
	glBindVertexArray(0);
	GLuint arrays[2] = { m_rectsBuffers.vao, m_trisBuffers.vao };
	glDeleteVertexArrays(2, arrays);
}

// Returns false if the buffer could not be written, in which case offset and
// pos are left alone and the caller must skip the draw: the data the draw
// would read was never uploaded.
bool BufferedDrawer::_updateBuffer(Buffer & _buffer, u32 _count, u32 _dataSize, const void * _data)
{
	_syncBufferBeforeWrite(_buffer, _dataSize);

	if (m_glInfo.bufferStorage) {
		// The persistent mapping is made once in _initBuffer and may have
		// failed there.
		if (_buffer.data == nullptr)
			return false;
		memcpy(&_buffer.data[_buffer.offset], _data, _dataSize);
	} else {
		m_bindBuffer->bind(Parameter(_buffer.type), ObjectHandle(_buffer.handle));
		void* buffer_pointer = glMapBufferRange(_buffer.type, _buffer.offset, _dataSize, GL_MAP_WRITE_BIT | GL_MAP_UNSYNCHRONIZED_BIT);
		if (buffer_pointer == nullptr) {
			// Nothing to unmap: the mapping is what failed.
			LOG(LOG_ERROR, "glMapBufferRange failed for %u bytes at offset %lld of buffer 0x%x",
				_dataSize, static_cast<long long>(_buffer.offset), _buffer.type);
			return false;
		}
		memcpy(buffer_pointer, _data, _dataSize);
		glUnmapBuffer(_buffer.type);
	}

	_buffer.offset += _dataSize;
	_buffer.pos += _count;
	return true;
}

bool BufferedDrawer::_updateRectBuffer(const graphics::Context::DrawRectParameters & _params)
{
	const BuffersType type = BuffersType::rects;
	if (m_type != type) {
		glBindVertexArray(m_rectsBuffers.vao);
		m_type = type;
	}

	Buffer & buffer = m_rectsBuffers.vbo;
	const u32 dataSize = _params.verticesCount * static_cast<u32>(sizeof(RectVertex));

	if (m_glInfo.bufferStorage)
		return _updateBuffer(buffer, _params.verticesCount, dataSize, _params.vertices);

	const u64 crc = CRC_Calculate(UINT64_MAX, _params.vertices, dataSize);
	auto iter = m_rectBufferOffsets.find(crc);
	if (iter != m_rectBufferOffsets.end()) {
		buffer.pos = iter->second;
		return true;
	}

	const GLintptr prevOffset = buffer.offset;
	if (!_updateBuffer(buffer, _params.verticesCount, dataSize, _params.vertices))
		return false;
	if (buffer.offset < prevOffset)
		m_rectBufferOffsets.clear();

	buffer.pos = static_cast<GLint>(buffer.offset / sizeof(RectVertex));
	m_rectBufferOffsets[crc] = buffer.pos;
	return true;
}


void BufferedDrawer::drawRects(const graphics::Context::DrawRectParameters & _params)
{
	if (!_updateRectBuffer(_params))
		return;

	m_cachedAttribArray->enableVertexAttribArray(rectAttrib::texcoord0, _params.texrect);
	m_cachedAttribArray->enableVertexAttribArray(rectAttrib::texcoord1, _params.texrect);

	glDrawArrays(GLenum(_params.mode), m_rectsBuffers.vbo.pos - _params.verticesCount, _params.verticesCount);
}

void BufferedDrawer::_convertFromSPVertex(bool _flatColors, u32 _count, const SPVertex * _data, Vertex * _dst)
{
	if (_flatColors) {
		for (u32 i = 0; i < _count; ++i) {
			const SPVertex & src = _data[i];
			Vertex & dst = _dst[i];
#ifdef __NEON_OPT
			vst1q_f32(&dst.x, vld1q_f32(&src.x));
			vst1q_f32(&dst.r, vld1q_f32(&src.flat_r));
			vst1q_f32(&dst.s, vld1q_f32(&src.s));
			dst.modify = src.modify;
#else
			dst.x = src.x;
			dst.y = src.y;
			dst.z = src.z;
			dst.w = src.w;
			dst.r = src.flat_r;
			dst.g = src.flat_g;
			dst.b = src.flat_b;
			dst.a = src.flat_a;
			dst.s = src.s;
			dst.t = src.t;
			dst.bc0 = src.bc0;
			dst.bc1 = src.bc1;
			dst.modify = src.modify;
#endif
		}
	} else {
		for (u32 i = 0; i < _count; ++i) {
			const SPVertex & src = _data[i];
			Vertex & dst = _dst[i];
#ifdef __NEON_OPT
			vst1q_f32(&dst.x, vld1q_f32(&src.x));
			vst1q_f32(&dst.r, vld1q_f32(&src.r));
			vst1q_f32(&dst.s, vld1q_f32(&src.s));
			dst.modify = src.modify;
#else
			dst.x = src.x;
			dst.y = src.y;
			dst.z = src.z;
			dst.w = src.w;
			dst.r = src.r;
			dst.g = src.g;
			dst.b = src.b;
			dst.a = src.a;
			dst.s = src.s;
			dst.t = src.t;
			dst.bc0 = src.bc0;
			dst.bc1 = src.bc1;
			dst.modify = src.modify;
#endif
		}
	}
}

bool BufferedDrawer::_updateVertexBufferFromSPVertex(Buffer & _buffer, bool _flatColors, u32 _count, const SPVertex * _data)
{
	const u32 dataSize = _count * static_cast<u32>(sizeof(Vertex));
	_syncBufferBeforeWrite(_buffer, dataSize);

	if (m_glInfo.bufferStorage) {
		if (_buffer.data == nullptr)
			return false;
		_convertFromSPVertex(_flatColors, _count, _data, reinterpret_cast<Vertex *>(&_buffer.data[_buffer.offset]));
	} else {
		m_bindBuffer->bind(Parameter(_buffer.type), ObjectHandle(_buffer.handle));
		void* buffer_pointer = glMapBufferRange(_buffer.type, _buffer.offset, dataSize, GL_MAP_WRITE_BIT | GL_MAP_UNSYNCHRONIZED_BIT);
		if (buffer_pointer == nullptr) {
			LOG(LOG_ERROR, "glMapBufferRange failed for %u bytes at offset %lld of buffer 0x%x",
				dataSize, static_cast<long long>(_buffer.offset), _buffer.type);
			return false;
		}
		_convertFromSPVertex(_flatColors, _count, _data, reinterpret_cast<Vertex *>(buffer_pointer));
		glUnmapBuffer(_buffer.type);
	}

	_buffer.offset += dataSize;
	_buffer.pos += _count;
	return true;
}

bool BufferedDrawer::_updateTrianglesBuffers(const graphics::Context::DrawTriangleParameters & _params)
{
	const BuffersType type = BuffersType::triangles;

	if (m_type != type) {
		glBindVertexArray(m_trisBuffers.vao);
		m_type = type;
	}

	if (!_updateVertexBufferFromSPVertex(m_trisBuffers.vbo, _params.flatColors, _params.verticesCount, _params.vertices))
		return false;

	if (_params.elements == nullptr)
		return true;

	const u32 eboDataSize = static_cast<u32>(sizeof(GLushort)) * _params.elementsCount;
	Buffer & eboBuffer = m_trisBuffers.ebo;
	return _updateBuffer(eboBuffer, _params.elementsCount, eboDataSize, _params.elements);
}

void BufferedDrawer::drawTriangles(const graphics::Context::DrawTriangleParameters & _params)
{
	if (!_updateTrianglesBuffers(_params))
		return;

	if (isHWLightingAllowed())
		glVertexAttrib1f(triangleAttrib::numlights, GLfloat(_params.vertices[0].HWLight));

	if (config.frameBufferEmulation.N64DepthCompare != Config::dcCompatible) {
		if (_params.elements == nullptr) {
			glDrawArrays(GLenum(_params.mode), m_trisBuffers.vbo.pos - _params.verticesCount, _params.verticesCount);
			return;
		}

		glDrawRangeElementsBaseVertex(GLenum(_params.mode), 0, _params.verticesCount - 1, _params.elementsCount, GL_UNSIGNED_SHORT,
			(u16*)nullptr + m_trisBuffers.ebo.pos - _params.elementsCount, m_trisBuffers.vbo.pos - _params.verticesCount);
		return;
	}

	// Draw polygons one by one

	if (_params.elements == nullptr) {
		const GLint vboStartPos = m_trisBuffers.vbo.pos - _params.verticesCount;
		if (_params.mode != graphics::drawmode::TRIANGLES) {
			glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
			glDrawArrays(GLenum(_params.mode), m_trisBuffers.vbo.pos - _params.verticesCount, _params.verticesCount);
			return;
		}

		for (GLint i = 0; i < GLint(_params.verticesCount); i += 3) {
			glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
			glDrawArrays(GLenum(_params.mode), vboStartPos + i, 3);
		}
		return;
	}

	const GLint eboStartPos = m_trisBuffers.ebo.pos - _params.elementsCount;
	const GLint vboStartPos = m_trisBuffers.vbo.pos - _params.verticesCount;
	for (GLint i = 0; i < GLint(_params.elementsCount); i += 3) {
		glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
		glDrawRangeElementsBaseVertex(GLenum(_params.mode), i, i + 2, 3, GL_UNSIGNED_SHORT,
			(u16*)nullptr + eboStartPos + i, vboStartPos);
	}
}

void BufferedDrawer::drawLine(f32 _width, SPVertex * _vertices)
{
	const BuffersType type = BuffersType::triangles;

	if (m_type != type) {
		glBindVertexArray(m_trisBuffers.vao);
		m_type = type;
	}

	if (!_updateVertexBufferFromSPVertex(m_trisBuffers.vbo, false, 2, _vertices))
		return;

	glLineWidth(_width);
	glDrawArrays(GL_LINES, m_trisBuffers.vbo.pos - 2, 2);
}
