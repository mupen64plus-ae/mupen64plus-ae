#include "opengl_Wrapper.h"
#include "opengl_WrappedFunctions.h"
#include "Graphics/OpenGLContext/GLFunctions.h"
#include <cstring>
#include <functional>
#include <memory>
#include <set>
#include <sstream>
#include <stdexcept>
#include <Log.h>

namespace opengl {

	CommandBatchPool FunctionWrapper::m_batchPool;
	CommandBatch* FunctionWrapper::m_currentBatch = nullptr;
	CommandBatch FunctionWrapper::m_priorityBatch;
#ifdef GL_DEBUG
	CommandBatch FunctionWrapper::m_debugBatch;
#endif

	std::mutex FunctionWrapper::m_syncMutex;
	std::condition_variable FunctionWrapper::m_syncCondition;
	bool FunctionWrapper::m_syncDone = false;

	std::mutex FunctionWrapper::m_priorityMutex;
	std::condition_variable FunctionWrapper::m_priorityCondition;
	std::atomic<bool> FunctionWrapper::m_hasPriorityCommand{false};
	bool FunctionWrapper::m_priorityDone = false;

	bool FunctionWrapper::m_threaded_wrapper = false;
	std::atomic<bool> FunctionWrapper::m_shutdown{false};
	std::atomic<int> FunctionWrapper::m_swapBuffersQueued{0};
	bool FunctionWrapper::m_fastVertexAttributes = false;
	std::thread FunctionWrapper::m_commandExecutionThread;
	std::mutex FunctionWrapper::m_condvarMutex;
	std::condition_variable FunctionWrapper::m_condition;

#if defined(GL_DEBUG) && defined(GL_PROFILE)
	std::map<std::string, FunctionWrapper::FunctionProfilingData> FunctionWrapper::m_functionProfiling;
	std::chrono::time_point<std::chrono::high_resolution_clock> FunctionWrapper::m_lastProfilingOutput;
#endif

	void FunctionWrapper::flushPendingBatch()
	{
#ifndef GL_DEBUG
		flushCurrentBatch();
#endif
	}

	void FunctionWrapper::flushCurrentBatch()
	{
#ifndef GL_DEBUG
		if (m_currentBatch != nullptr && m_currentBatch->used > 0) {
			m_batchPool.submitBatch(m_currentBatch);
			m_currentBatch = nullptr;
		}
#endif
	}

	void FunctionWrapper::flushCurrentBatchAndWait()
	{
#ifndef GL_DEBUG
		if (m_currentBatch == nullptr || m_currentBatch->used == 0)
			return;

		std::unique_lock<std::mutex> lock(m_syncMutex);
		m_syncDone = false;
		m_currentBatch->notifySync = true;
		CommandBatch* batch = m_currentBatch;
		m_currentBatch = nullptr;
		m_batchPool.submitBatch(batch);
		m_syncCondition.wait(lock, [] { return m_syncDone; });
#endif
	}

	void* FunctionWrapper::allocBatchCommand(CommandOpcode _opcode, uint16_t _flags, size_t _totalSize)
	{
		const size_t alignedSize = alignCommandSize(_totalSize);
#ifdef GL_DEBUG
		m_debugBatch.reset();
		auto* hdr = reinterpret_cast<CommandHeader*>(m_debugBatch.data);
		hdr->opcode = _opcode;
		hdr->flags = _flags;
		hdr->size = static_cast<uint32_t>(alignedSize);
		m_debugBatch.used = alignedSize;
		return hdr;
#else
		if (m_currentBatch != nullptr && m_currentBatch->used + alignedSize > CommandBatch::CAPACITY) {
			flushCurrentBatch();
		}
		if (m_currentBatch == nullptr) {
			m_currentBatch = m_batchPool.acquireFreeBatch();
		}
		auto* hdr = reinterpret_cast<CommandHeader*>(m_currentBatch->data + m_currentBatch->used);
		hdr->opcode = _opcode;
		hdr->flags = _flags;
		hdr->size = static_cast<uint32_t>(alignedSize);
		m_currentBatch->used += alignedSize;
		return hdr;
#endif
	}

	void* FunctionWrapper::allocPriorityCommand(CommandOpcode _opcode, uint16_t _flags, size_t _totalSize)
	{
		const size_t alignedSize = alignCommandSize(_totalSize);
#ifdef GL_DEBUG
		return allocBatchCommand(_opcode, _flags, alignedSize);
#else
		m_priorityBatch.reset();
		auto* hdr = reinterpret_cast<CommandHeader*>(m_priorityBatch.data);
		hdr->opcode = _opcode;
		hdr->flags = _flags;
		hdr->size = static_cast<uint32_t>(alignedSize);
		m_priorityBatch.used = alignedSize;
		return hdr;
#endif
	}

	void FunctionWrapper::submitPriorityCommandAndWait()
	{
#ifdef GL_DEBUG
		executeCommandDebug(reinterpret_cast<const CommandHeader*>(m_debugBatch.data), true);
#else
		std::unique_lock<std::mutex> lock(m_priorityMutex);
		m_priorityDone = false;
		m_hasPriorityCommand.store(true, std::memory_order_release);
		m_batchPool.wakeConsumer();
		m_priorityCondition.wait(lock, [] { return m_priorityDone; });
#endif
	}

	void FunctionWrapper::executePendingPriorityCommand()
	{
		// Pair with the release store of m_hasPriorityCommand so ARM/weakly-ordered
		// CPUs observe all writes to m_priorityBatch even when triggered from the
		// relaxed fast-path check inside commandLoop().
		std::atomic_thread_fence(std::memory_order_acquire);
		const auto* cmd = reinterpret_cast<const CommandHeader*>(m_priorityBatch.data);
		dispatchCommand(cmd);
		m_hasPriorityCommand.store(false, std::memory_order_release);
		{
			std::lock_guard<std::mutex> lock(m_priorityMutex);
			m_priorityDone = true;
		}
		m_priorityCondition.notify_one();
	}

#ifdef GL_DEBUG
	void FunctionWrapper::executeCommandDebug(const CommandHeader* _cmd, bool _synced)
	{
#ifdef GL_PROFILE
		auto callStartTime = std::chrono::high_resolution_clock::now();
#endif
		dispatchCommand(_cmd);
		if ((_cmd->flags & CMD_FLAG_IS_GL) != 0) {
			auto error = ptrGetError();
			if (error != GL_NO_ERROR) {
				std::stringstream errorString;
				errorString << " OpenGL error: 0x" << std::hex << error << ", on function: "
					<< OpenGlCommand::getCommandName(_cmd->opcode);
				LOG(LOG_ERROR, errorString.str().c_str());
				throw std::runtime_error(errorString.str().c_str());
			}
		}
		if (_synced && (_cmd->flags & CMD_FLAG_LOG_IF_SYNCED) != 0) {
			std::stringstream msg;
			msg << " Executing synced: " << OpenGlCommand::getCommandName(_cmd->opcode);
			LOG(LOG_ERROR, msg.str().c_str());
		}
#ifdef GL_PROFILE
		std::chrono::duration<double> callDuration = std::chrono::high_resolution_clock::now() - callStartTime;
		const char* name = OpenGlCommand::getCommandName(_cmd->opcode);
		++m_functionProfiling[name].m_callCount;
		m_functionProfiling[name].m_totalTime += callDuration.count();
		logProfilingData();
#endif
	}
#endif

	void FunctionWrapper::commandLoop()
	{
		bool timeToShutdown = false;
		while (!timeToShutdown) {
			if (m_hasPriorityCommand.load(std::memory_order_acquire)) {
				executePendingPriorityCommand();
				continue;
			}

			CommandBatch* batch = nullptr;
			if (!m_batchPool.waitReadyBatch(batch, std::chrono::milliseconds(10))) {
				continue;
			}

			if (batch == nullptr) {
				if (m_hasPriorityCommand.load(std::memory_order_acquire)) {
					executePendingPriorityCommand();
				}
				continue;
			}

			const char* cursor = batch->data;
			const char* const end = batch->data + batch->used;
			while (cursor < end) {
				if (m_hasPriorityCommand.load(std::memory_order_relaxed)) {
					executePendingPriorityCommand();
				}
				const auto* cmd = reinterpret_cast<const CommandHeader*>(cursor);
				if (dispatchCommand(cmd)) {
					timeToShutdown = true;
				}
				cursor += cmd->size;
			}

			const bool notifySync = batch->notifySync;
			m_batchPool.releaseBatch(batch);

			if (notifySync) {
				{
					std::lock_guard<std::mutex> lock(m_syncMutex);
					m_syncDone = true;
				}
				m_syncCondition.notify_one();
			}
		}
	}

	// Internal encoding helpers (used only inside this translation unit)
	namespace {

		struct PreparedPayload {
			size_t inlineBytes = 0;
			PoolBufferPointer poolPtr;
		};

		PreparedPayload preparePayload(const void* _src, size_t _bytes, void (*_flushFn)())
		{
			PreparedPayload result;
			if (_src == nullptr || _bytes == 0)
				return result;
			if (_bytes <= INLINE_PAYLOAD_MAX) {
				result.inlineBytes = _bytes;
			} else {
				result.poolPtr = OpenGlCommand::m_ringBufferPool.createPoolBuffer(
					reinterpret_cast<const char*>(_src), _bytes, _flushFn);
			}
			return result;
		}

		inline void writePayload(void* _cmdBase, size_t _inlineOffset, PayloadRef& _dstRef,
			const PreparedPayload& _prepared, const void* _src)
		{
			_dstRef.inlineBytes = static_cast<uint32_t>(_prepared.inlineBytes);
			_dstRef.poolPtr = _prepared.poolPtr;
			if (_prepared.inlineBytes > 0) {
				memcpy(reinterpret_cast<char*>(_cmdBase) + _inlineOffset, _src, _prepared.inlineBytes);
			}
		}

	} // namespace

#define ALLOC_CMD(CmdT) \
	reinterpret_cast<CmdT*>(allocBatchCommand(CmdT::OPCODE, CmdT::FLAGS, sizeof(CmdT)))

#define ALLOC_CMD_EXTRA(CmdT, extraBytes) \
	reinterpret_cast<CmdT*>(allocBatchCommand(CmdT::OPCODE, CmdT::FLAGS, alignCommandSize(sizeof(CmdT)) + (extraBytes)))

#define ALLOC_PRIORITY_CMD(CmdT) \
	reinterpret_cast<CmdT*>(allocPriorityCommand(CmdT::OPCODE, CmdT::FLAGS, sizeof(CmdT)))

#ifdef GL_DEBUG
#define FINISH_ASYNC(cmdPtr) executeCommandDebug(&(cmdPtr)->header, false)
#define FINISH_ASYNC_FLUSH(cmdPtr) executeCommandDebug(&(cmdPtr)->header, false)
#define FINISH_SYNCED(cmdPtr) executeCommandDebug(&(cmdPtr)->header, true)
#else
#define FINISH_ASYNC(cmdPtr) ((void)(cmdPtr))
#define FINISH_ASYNC_FLUSH(cmdPtr) do { (void)(cmdPtr); flushCurrentBatch(); } while (0)
#define FINISH_SYNCED(cmdPtr) do { (void)(cmdPtr); flushCurrentBatchAndWait(); } while (0)
#endif

#if defined(GL_DEBUG) && defined(GL_PROFILE)
	void FunctionWrapper::logProfilingData()
	{
		std::chrono::duration<double> timeSinceLastOutput = std::chrono::high_resolution_clock::now() - m_lastProfilingOutput;

		static const double profilingOutputInterval = 10.0;
		if (timeSinceLastOutput.count() > profilingOutputInterval) {

			typedef std::function<bool(std::pair<std::string, FunctionProfilingData>, std::pair<std::string, FunctionProfilingData>)> Comparator;

			Comparator compFunctor =
					[](std::pair<std::string, FunctionProfilingData> elem1, std::pair<std::string, FunctionProfilingData> elem2)
					{
						return elem1.second.m_totalTime > elem2.second.m_totalTime;
					};
			std::set<std::pair<std::string, FunctionProfilingData>, Comparator> functionSet(m_functionProfiling.begin(), m_functionProfiling.end(), compFunctor);

			LOG(LOG_ERROR, "Profiling output");
			for (auto element : functionSet) {
				std::stringstream output;
				output << element.first << ": call_count=" << element.second.m_callCount
					   << " duration=" << element.second.m_totalTime
					   << " average_per_call=" << element.second.m_totalTime / element.second.m_callCount;
				LOG(LOG_ERROR, output.str().c_str());
			}

			m_functionProfiling.clear();
			m_lastProfilingOutput = std::chrono::high_resolution_clock::now();
		}
	}
#endif

	static void resetWrappedGlState()
	{
		GlReadPixelsAsyncCommand::reset();
		GlVertexAttribPointerManager::reset();
		GlBindBufferCommand::reset();
		GlMapBufferRangeWriteAsyncCommand::reset();
		GlMapBufferRangeReadAsyncCommand::reset();
#if defined(OS_ANDROID) && defined(EGL)
		EglNativeFenceQueue::failAllAndClear();
#endif
	}

	void FunctionWrapper::setThreadedMode(u32 _threaded)
	{
#ifdef GL_DEBUG
		m_threaded_wrapper = true;
		m_shutdown = false;
#ifdef GL_PROFILE
		m_lastProfilingOutput = std::chrono::high_resolution_clock::now();
#endif
#else
		if (m_commandExecutionThread.joinable()) {
			auto* cmd = ALLOC_CMD(CmdShutdown);
			FINISH_ASYNC_FLUSH(cmd);
			m_shutdown = true;
			{
				std::lock_guard<std::mutex> lock(m_condvarMutex);
				m_condition.notify_all();
			}
			m_commandExecutionThread.join();
		}

		m_currentBatch = nullptr;
		m_batchPool.reset();
		m_hasPriorityCommand.store(false, std::memory_order_relaxed);
		m_fastVertexAttributes = false;
		m_swapBuffersQueued = 0;
		resetWrappedGlState();

		if (_threaded == 1) {
			m_threaded_wrapper = true;
			m_shutdown = false;
			m_commandExecutionThread = std::thread(&FunctionWrapper::commandLoop);
		} else {
			m_threaded_wrapper = false;
			m_shutdown = true;
		}
#endif
	}

	void FunctionWrapper::wrBlendFunc(GLenum sfactor, GLenum dfactor)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdBlendFunc);
			cmd->sfactor = sfactor;
			cmd->dfactor = dfactor;
			FINISH_ASYNC(cmd);
		} else
			ptrBlendFunc(sfactor, dfactor);
	}

	void FunctionWrapper::wrBlendFuncSeparate(GLenum sfactorcolor, GLenum dfactorcolor, GLenum sfactoralpha, GLenum dfactoralpha)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdBlendFuncSeparate);
			cmd->sfactorcolor = sfactorcolor;
			cmd->dfactorcolor = dfactorcolor;
			cmd->sfactoralpha = sfactoralpha;
			cmd->dfactoralpha = dfactoralpha;
			FINISH_ASYNC(cmd);
		} else
			ptrBlendFuncSeparate(sfactorcolor, dfactorcolor, sfactoralpha, dfactoralpha);
	}

	void FunctionWrapper::wrPixelStorei(GLenum pname, GLint param)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdPixelStorei);
			cmd->pname = pname;
			cmd->param = param;
			FINISH_ASYNC(cmd);
		} else
			ptrPixelStorei(pname, param);
	}

	void FunctionWrapper::wrClearColor(GLfloat red, GLfloat green, GLfloat blue, GLfloat alpha)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdClearColor);
			cmd->red = red;
			cmd->green = green;
			cmd->blue = blue;
			cmd->alpha = alpha;
			FINISH_ASYNC(cmd);
		} else
			ptrClearColor(red, green, blue, alpha);
	}

	void FunctionWrapper::wrCullFace(GLenum mode)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdCullFace);
			cmd->mode = mode;
			FINISH_ASYNC(cmd);
		} else
			ptrCullFace(mode);
	}

	void FunctionWrapper::wrDepthFunc(GLenum func)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdDepthFunc);
			cmd->func = func;
			FINISH_ASYNC(cmd);
		} else
			ptrDepthFunc(func);
	}

	void FunctionWrapper::wrDepthMask(GLboolean flag)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdDepthMask);
			cmd->flag = flag;
			FINISH_ASYNC(cmd);
		} else
			ptrDepthMask(flag);
	}

	void FunctionWrapper::wrDisable(GLenum cap)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdDisable);
			cmd->cap = cap;
			FINISH_ASYNC(cmd);
		} else
			ptrDisable(cap);
	}

	void FunctionWrapper::wrEnable(GLenum cap)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdEnable);
			cmd->cap = cap;
			FINISH_ASYNC(cmd);
		} else
			ptrEnable(cap);
	}

	void FunctionWrapper::wrDisablei(GLenum target, GLuint index)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdDisablei);
			cmd->target = target;
			cmd->index = index;
			FINISH_ASYNC(cmd);
		} else
			ptrDisablei(target, index);
	}

	void FunctionWrapper::wrEnablei(GLenum target, GLuint index)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdEnablei);
			cmd->target = target;
			cmd->index = index;
			FINISH_ASYNC(cmd);
		} else
			ptrEnablei(target, index);
	}

	void FunctionWrapper::wrPolygonOffset(GLfloat factor, GLfloat units)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdPolygonOffset);
			cmd->factor = factor;
			cmd->units = units;
			FINISH_ASYNC(cmd);
		} else
			ptrPolygonOffset(factor, units);
	}

	void FunctionWrapper::wrScissor(GLint x, GLint y, GLsizei width, GLsizei height)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdScissor);
			cmd->x = x;
			cmd->y = y;
			cmd->width = width;
			cmd->height = height;
			FINISH_ASYNC(cmd);
		} else
			ptrScissor(x, y, width, height);
	}

	void FunctionWrapper::wrViewport(GLint x, GLint y, GLsizei width, GLsizei height)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdViewport);
			cmd->x = x;
			cmd->y = y;
			cmd->width = width;
			cmd->height = height;
			FINISH_ASYNC(cmd);
		} else
			ptrViewport(x, y, width, height);
	}

	void FunctionWrapper::wrBindTexture(GLenum target, GLuint texture)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdBindTexture);
			cmd->target = target;
			cmd->texture = texture;
			FINISH_ASYNC(cmd);
		} else
			ptrBindTexture(target, texture);
	}

	void FunctionWrapper::wrTexImage2D(GLenum target, GLint level, GLint internalformat, GLsizei width, GLsizei height, GLint border, GLenum format, GLenum type, const void *pixels)
	{
		if (m_threaded_wrapper) {
			int totalBytes = getTextureBytes(format, type, width, height);
			if (totalBytes < 0) {
				LOG(LOG_ERROR, "INVALID TEXTURE: format=%d type=%d total=%d", format, type, totalBytes);
			}
			const size_t bytes = (totalBytes > 0 && pixels != nullptr) ? static_cast<size_t>(totalBytes) : 0;
			PreparedPayload payload = preparePayload(pixels, bytes, &FunctionWrapper::flushPendingBatch);
			auto* cmd = ALLOC_CMD_EXTRA(CmdTexImage2D, alignCommandSize(payload.inlineBytes));
			cmd->target = target;
			cmd->level = level;
			cmd->internalformat = internalformat;
			cmd->width = width;
			cmd->height = height;
			cmd->border = border;
			cmd->format = format;
			cmd->type = type;
			writePayload(cmd, alignCommandSize(sizeof(*cmd)), cmd->pixels, payload, pixels);
			FINISH_ASYNC(cmd);
		} else
			ptrTexImage2D(target, level, internalformat, width, height, border, format, type, pixels);
	}

	void FunctionWrapper::wrTexParameteri(GLenum target, GLenum pname, GLint param)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdTexParameteri);
			cmd->target = target;
			cmd->pname = pname;
			cmd->param = param;
			FINISH_ASYNC(cmd);
		} else
			ptrTexParameteri(target, pname, param);
	}

	void FunctionWrapper::wrGetIntegerv(GLenum pname, GLint* data)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdGetIntegerv);
			cmd->pname = pname;
			cmd->data = data;
			FINISH_SYNCED(cmd);
		} else
			ptrGetIntegerv(pname, data);
	}

	const GLubyte* FunctionWrapper::wrGetString(GLenum name)
	{
		const GLubyte* returnValue = nullptr;
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdGetString);
			cmd->name = name;
			cmd->returnValue = &returnValue;
			FINISH_SYNCED(cmd);
		} else
			returnValue = ptrGetString(name);
		return returnValue;
	}

	void FunctionWrapper::wrReadPixels(GLint x, GLint y, GLsizei width, GLsizei height, GLenum format, GLenum type, void *pixels)
	{
		if (m_threaded_wrapper) {
			if (pixels == nullptr) {
				GlReadPixelsAsyncCommand::setBoundBuffer(GlBindBufferCommand::getBoundBuffer(GL_PIXEL_PACK_BUFFER));
				auto* cmd = ALLOC_CMD(CmdReadPixelsAsync);
				cmd->x = x;
				cmd->y = y;
				cmd->width = width;
				cmd->height = height;
				cmd->format = format;
				cmd->type = type;
				FINISH_ASYNC(cmd);
			} else {
				auto* cmd = ALLOC_CMD(CmdReadPixels);
				cmd->x = x;
				cmd->y = y;
				cmd->width = width;
				cmd->height = height;
				cmd->format = format;
				cmd->type = type;
				cmd->pixels = pixels;
				FINISH_SYNCED(cmd);
			}
		} else
			ptrReadPixels(x, y, width, height, format, type, pixels);
	}

	void FunctionWrapper::wrTexSubImage2D(GLenum target, GLint level, GLint xoffset, GLint yoffset, GLsizei width, GLsizei height, GLenum format, GLenum type, const void *pixels)
	{
		if (m_threaded_wrapper) {
			int totalBytes = getTextureBytes(format, type, width, height);
			if (totalBytes < 0) {
				LOG(LOG_ERROR, "INVALID TEXTURE: format=%d type=%d total=%d", format, type, totalBytes);
			}
			const size_t bytes = (totalBytes > 0 && pixels != nullptr) ? static_cast<size_t>(totalBytes) : 0;
			PreparedPayload payload = preparePayload(pixels, bytes, &FunctionWrapper::flushPendingBatch);
			auto* cmd = ALLOC_CMD_EXTRA(CmdTexSubImage2D, alignCommandSize(payload.inlineBytes));
			cmd->target = target;
			cmd->level = level;
			cmd->xoffset = xoffset;
			cmd->yoffset = yoffset;
			cmd->width = width;
			cmd->height = height;
			cmd->format = format;
			cmd->type = type;
			writePayload(cmd, alignCommandSize(sizeof(*cmd)), cmd->pixels, payload, pixels);
			FINISH_ASYNC(cmd);
		} else
			ptrTexSubImage2D(target, level, xoffset, yoffset, width, height, format, type, pixels);
	}

	void FunctionWrapper::wrDrawArrays(GLenum mode, GLint first, GLsizei count)
	{
		if (m_threaded_wrapper) {
			if (m_fastVertexAttributes) {
				auto* cmd = ALLOC_CMD(CmdDrawArrays);
				cmd->mode = mode;
				cmd->first = first;
				cmd->count = count;
				FINISH_ASYNC(cmd);
			} else {
				const char* ptr = GlVertexAttribPointerManager::getSmallestPtr();
				const size_t vertexCount = (first > 0 ? static_cast<size_t>(first) : 0) + (count > 0 ? static_cast<size_t>(count) : 0);
				const size_t bytes = vertexCount * static_cast<size_t>(GlVertexAttribPointerManager::getStride());
				PreparedPayload payload = preparePayload(ptr, bytes, &FunctionWrapper::flushPendingBatch);
				auto* cmd = ALLOC_CMD_EXTRA(CmdDrawArraysUnbuffered, alignCommandSize(payload.inlineBytes));
				cmd->mode = mode;
				cmd->first = first;
				cmd->count = count;
				writePayload(cmd, alignCommandSize(sizeof(*cmd)), cmd->data, payload, ptr);
				FINISH_ASYNC(cmd);
			}
		} else {
			ptrDrawArrays(mode, first, count);
		}
	}

	GLenum FunctionWrapper::wrGetError()
	{
#ifdef GL_DEBUG
		GLenum returnValue = GL_NO_ERROR;
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdGetError);
			cmd->returnValue = &returnValue;
			FINISH_SYNCED(cmd);
		} else
			returnValue = ptrGetError();
		return returnValue;
#else
		return GL_NO_ERROR;
#endif
	}

	void FunctionWrapper::wrDrawElements(GLenum mode, GLsizei count, GLenum type, const void *indices)
	{
		if (!m_threaded_wrapper) {
			ptrDrawElements(mode, count, type, indices);
			return;
		}

		int typeSizeBytes;
		unsigned int maxElementIndex = 0;

		switch (type) {
		case GL_UNSIGNED_BYTE:
			typeSizeBytes = 1;
			for (int index = 0; index < count; ++index) {
				unsigned int value = reinterpret_cast<const uint8_t*>(indices)[index];
				if (maxElementIndex < value) maxElementIndex = value;
			}
			break;
		case GL_UNSIGNED_SHORT:
			typeSizeBytes = 2;
			for (int index = 0; index < count; ++index) {
				unsigned int value = reinterpret_cast<const uint16_t*>(indices)[index];
				if (maxElementIndex < value) maxElementIndex = value;
			}
			break;
		case GL_UNSIGNED_INT:
			typeSizeBytes = 4;
			for (int index = 0; index < count; ++index) {
				unsigned int value = reinterpret_cast<const uint32_t*>(indices)[index];
				if (maxElementIndex < value) maxElementIndex = value;
			}
			break;
		default:
			typeSizeBytes = 1;
			for (int index = 0; index < count; ++index) {
				unsigned int value = reinterpret_cast<const uint8_t*>(indices)[index];
				if (maxElementIndex < value) maxElementIndex = value;
			}
		}

		const char* ptr = GlVertexAttribPointerManager::getSmallestPtr();
		const size_t vertBytes = (static_cast<size_t>(maxElementIndex) + 1) * static_cast<size_t>(GlVertexAttribPointerManager::getStride());
		const size_t idxBytes = (count > 0) ? static_cast<size_t>(count) * static_cast<size_t>(typeSizeBytes) : 0;

		PreparedPayload vertPayload = preparePayload(ptr, vertBytes, &FunctionWrapper::flushPendingBatch);
		PreparedPayload idxPayload = preparePayload(indices, idxBytes, &FunctionWrapper::flushPendingBatch);

		const size_t vertInlineAligned = alignCommandSize(vertPayload.inlineBytes);
		const size_t idxInlineAligned = alignCommandSize(idxPayload.inlineBytes);
		auto* cmd = ALLOC_CMD_EXTRA(CmdDrawElementsUnbuffered, vertInlineAligned + idxInlineAligned);
		cmd->mode = mode;
		cmd->count = count;
		cmd->type = type;
		const size_t dataInlineOffset = alignCommandSize(sizeof(*cmd));
		const size_t indicesInlineOffset = dataInlineOffset + vertInlineAligned;
		writePayload(cmd, dataInlineOffset, cmd->data, vertPayload, ptr);
		writePayload(cmd, indicesInlineOffset, cmd->indices, idxPayload, indices);
		FINISH_ASYNC(cmd);
	}

	void FunctionWrapper::wrLineWidth(GLfloat width)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdLineWidth);
			cmd->width = width;
			FINISH_ASYNC(cmd);
		} else
			ptrLineWidth(width);
	}

	void FunctionWrapper::wrClear(GLbitfield mask)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdClear);
			cmd->mask = mask;
			FINISH_ASYNC(cmd);
		} else
			ptrClear(mask);
	}

	void FunctionWrapper::wrClearBufferfv(GLenum buffer, GLint drawbuffer, const GLfloat *value)
	{
		if (!m_threaded_wrapper) {
			ptrClearBufferfv(buffer, drawbuffer, value);
			return;
		}

		int numValues = (buffer == GL_COLOR) ? 4 : 1;
		const size_t bytes = static_cast<size_t>(numValues) * sizeof(GLfloat);
		PreparedPayload payload = preparePayload(value, bytes, &FunctionWrapper::flushPendingBatch);
		auto* cmd = ALLOC_CMD_EXTRA(CmdClearBufferfv, alignCommandSize(payload.inlineBytes));
		cmd->buffer = buffer;
		cmd->drawbuffer = drawbuffer;
		writePayload(cmd, alignCommandSize(sizeof(*cmd)), cmd->value, payload, value);
		FINISH_ASYNC(cmd);
	}

	void FunctionWrapper::wrGetFloatv(GLenum pname, GLfloat* data)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_PRIORITY_CMD(CmdGetFloatv);
			cmd->pname = pname;
			cmd->data = data;
			submitPriorityCommandAndWait();
		} else
			ptrGetFloatv(pname, data);
	}

	void FunctionWrapper::wrDeleteTextures(GLsizei n, const GLuint *textures)
	{
		if (m_threaded_wrapper) {
			const size_t bytes = (n > 0) ? static_cast<size_t>(n) * sizeof(GLuint) : 0;
			PreparedPayload payload = preparePayload(textures, bytes, &FunctionWrapper::flushPendingBatch);
			auto* cmd = ALLOC_CMD_EXTRA(CmdDeleteTextures, alignCommandSize(payload.inlineBytes));
			cmd->n = n;
			writePayload(cmd, alignCommandSize(sizeof(*cmd)), cmd->textures, payload, textures);
			FINISH_ASYNC(cmd);
		} else
			ptrDeleteTextures(n, textures);
	}

	void FunctionWrapper::wrGenTextures(GLsizei n, GLuint* textures)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_PRIORITY_CMD(CmdGenTextures);
			cmd->n = n;
			cmd->textures = textures;
			submitPriorityCommandAndWait();
		} else
			ptrGenTextures(n, textures);
	}

	void FunctionWrapper::wrTexParameterf(GLenum target, GLenum pname, GLfloat param)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdTexParameterf);
			cmd->target = target;
			cmd->pname = pname;
			cmd->param = param;
			FINISH_ASYNC(cmd);
		} else
			ptrTexParameterf(target, pname, param);
	}

	void FunctionWrapper::wrActiveTexture(GLenum texture)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdActiveTexture);
			cmd->texture = texture;
			FINISH_ASYNC(cmd);
		} else
			ptrActiveTexture(texture);
	}

	void FunctionWrapper::wrBlendColor(GLfloat red, GLfloat green, GLfloat blue, GLfloat alpha)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdBlendColor);
			cmd->red = red;
			cmd->green = green;
			cmd->blue = blue;
			cmd->alpha = alpha;
			FINISH_ASYNC(cmd);
		} else
			ptrBlendColor(red, green, blue, alpha);
	}

	void FunctionWrapper::wrReadBuffer(GLenum src)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdReadBuffer);
			cmd->src = src;
			FINISH_ASYNC(cmd);
		} else
			ptrReadBuffer(src);
	}

	GLuint FunctionWrapper::wrCreateShader(GLenum type)
	{
		GLuint returnValue = 0;
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdCreateShader);
			cmd->type = type;
			cmd->returnValue = &returnValue;
			FINISH_SYNCED(cmd);
		} else
			returnValue = ptrCreateShader(type);
		return returnValue;
	}

	void FunctionWrapper::wrCompileShader(GLuint shader)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdCompileShader);
			cmd->shader = shader;
			FINISH_ASYNC(cmd);
		} else
			ptrCompileShader(shader);
	}

	void FunctionWrapper::wrShaderSource(GLuint shader, GLsizei count, const GLchar *const*string, const GLint *length)
	{
		if (!m_threaded_wrapper) {
			ptrShaderSource(shader, count, string, length);
			return;
		}

		if (count <= 0)
			return;

		const size_t numStrings = static_cast<size_t>(count);
		const size_t headerBytes = alignCommandSize(numStrings * sizeof(uint32_t));
		size_t totalTextBytes = 0;
		std::vector<uint32_t> strLens(numStrings);
		for (size_t i = 0; i < numStrings; ++i) {
			size_t len = 0;
			if (length == nullptr || length[i] < 0) {
				len = (string[i] != nullptr) ? strlen(string[i]) : 0;
			} else {
				len = static_cast<size_t>(length[i]);
			}
			strLens[i] = static_cast<uint32_t>(len);
			totalTextBytes += len;
		}

		const size_t packedBytes = headerBytes + totalTextBytes;
		std::vector<char> packed(packedBytes, 0);
		memcpy(packed.data(), strLens.data(), numStrings * sizeof(uint32_t));
		char* dst = packed.data() + headerBytes;
		for (size_t i = 0; i < numStrings; ++i) {
			if (strLens[i] > 0) {
				memcpy(dst, string[i], strLens[i]);
				dst += strLens[i];
			}
		}

		PreparedPayload payload = preparePayload(packed.data(), packedBytes, &FunctionWrapper::flushPendingBatch);
		auto* cmd = ALLOC_CMD_EXTRA(CmdShaderSource, alignCommandSize(payload.inlineBytes));
		cmd->shader = shader;
		cmd->count = count;
		writePayload(cmd, alignCommandSize(sizeof(*cmd)), cmd->packedStrings, payload, packed.data());
		FINISH_ASYNC(cmd);
	}

	GLuint FunctionWrapper::wrCreateProgram()
	{
		GLuint returnValue = 0;
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdCreateProgram);
			cmd->returnValue = &returnValue;
			FINISH_SYNCED(cmd);
		} else
			returnValue = ptrCreateProgram();
		return returnValue;
	}

	void FunctionWrapper::wrAttachShader(GLuint program, GLuint shader)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdAttachShader);
			cmd->program = program;
			cmd->shader = shader;
			FINISH_ASYNC(cmd);
		} else
			ptrAttachShader(program, shader);
	}

	void FunctionWrapper::wrLinkProgram(GLuint program)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdLinkProgram);
			cmd->program = program;
			FINISH_ASYNC(cmd);
		} else
			ptrLinkProgram(program);
	}

	void FunctionWrapper::wrMaxShaderCompilerThreads(GLuint count)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdMaxShaderCompilerThreads);
			cmd->count = count;
			FINISH_ASYNC(cmd);
		} else if (ptrMaxShaderCompilerThreadsARB != nullptr)
			ptrMaxShaderCompilerThreadsARB(count);
		else if (ptrMaxShaderCompilerThreadsKHR != nullptr)
			ptrMaxShaderCompilerThreadsKHR(count);
	}

	void FunctionWrapper::wrUseProgram(GLuint program)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdUseProgram);
			cmd->program = program;
			FINISH_ASYNC(cmd);
		} else
			ptrUseProgram(program);
	}

	GLint FunctionWrapper::wrGetUniformLocation(GLuint program, const GLchar *name)
	{
		GLint returnValue = -1;
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdGetUniformLocation);
			cmd->program = program;
			cmd->name = name;
			cmd->returnValue = &returnValue;
			FINISH_SYNCED(cmd);
		} else
			returnValue = ptrGetUniformLocation(program, name);
		return returnValue;
	}

	void FunctionWrapper::wrUniform1i(GLint location, GLint v0)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdUniform1i);
			cmd->location = location;
			cmd->v0 = v0;
			FINISH_ASYNC(cmd);
		} else
			ptrUniform1i(location, v0);
	}

	void FunctionWrapper::wrUniform1f(GLint location, GLfloat v0)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdUniform1f);
			cmd->location = location;
			cmd->v0 = v0;
			FINISH_ASYNC(cmd);
		} else
			ptrUniform1f(location, v0);
	}

	void FunctionWrapper::wrUniform2f(GLint location, GLfloat v0, GLfloat v1)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdUniform2f);
			cmd->location = location;
			cmd->v0 = v0;
			cmd->v1 = v1;
			FINISH_ASYNC(cmd);
		} else
			ptrUniform2f(location, v0, v1);
	}

	void FunctionWrapper::wrUniform2i(GLint location, GLint v0, GLint v1)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdUniform2i);
			cmd->location = location;
			cmd->v0 = v0;
			cmd->v1 = v1;
			FINISH_ASYNC(cmd);
		} else
			ptrUniform2i(location, v0, v1);
	}

	void FunctionWrapper::wrUniform4i(GLint location, GLint v0, GLint v1, GLint v2, GLint v3)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdUniform4i);
			cmd->location = location;
			cmd->v0 = v0;
			cmd->v1 = v1;
			cmd->v2 = v2;
			cmd->v3 = v3;
			FINISH_ASYNC(cmd);
		} else
			ptrUniform4i(location, v0, v1, v2, v3);
	}

	void FunctionWrapper::wrUniform4f(GLint location, GLfloat v0, GLfloat v1, GLfloat v2, GLfloat v3)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdUniform4f);
			cmd->location = location;
			cmd->v0 = v0;
			cmd->v1 = v1;
			cmd->v2 = v2;
			cmd->v3 = v3;
			FINISH_ASYNC(cmd);
		} else
			ptrUniform4f(location, v0, v1, v2, v3);
	}

	void FunctionWrapper::wrUniform3fv(GLint location, GLsizei count, const GLfloat *value)
	{
		if (m_threaded_wrapper) {
			const size_t bytes = (count > 0) ? 3 * sizeof(GLfloat) * static_cast<size_t>(count) : 0;
			PreparedPayload payload = preparePayload(value, bytes, &FunctionWrapper::flushPendingBatch);
			auto* cmd = ALLOC_CMD_EXTRA(CmdUniform3fv, alignCommandSize(payload.inlineBytes));
			cmd->location = location;
			cmd->count = count;
			writePayload(cmd, alignCommandSize(sizeof(*cmd)), cmd->value, payload, value);
			FINISH_ASYNC(cmd);
		} else
			ptrUniform3fv(location, count, value);
	}

	void FunctionWrapper::wrUniform4fv(GLint location, GLsizei count, const GLfloat *value)
	{
		if (m_threaded_wrapper) {
			const size_t bytes = (count > 0) ? 4 * sizeof(GLfloat) * static_cast<size_t>(count) : 0;
			PreparedPayload payload = preparePayload(value, bytes, &FunctionWrapper::flushPendingBatch);
			auto* cmd = ALLOC_CMD_EXTRA(CmdUniform4fv, alignCommandSize(payload.inlineBytes));
			cmd->location = location;
			cmd->count = count;
			writePayload(cmd, alignCommandSize(sizeof(*cmd)), cmd->value, payload, value);
			FINISH_ASYNC(cmd);
		} else
			ptrUniform4fv(location, count, value);
	}

	void FunctionWrapper::wrDetachShader(GLuint program, GLuint shader)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdDetachShader);
			cmd->program = program;
			cmd->shader = shader;
			FINISH_ASYNC(cmd);
		} else
			ptrDetachShader(program, shader);
	}

	void FunctionWrapper::wrDeleteShader(GLuint shader)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdDeleteShader);
			cmd->shader = shader;
			FINISH_ASYNC(cmd);
		} else
			ptrDeleteShader(shader);
	}

	void FunctionWrapper::wrDeleteProgram(GLuint program)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdDeleteProgram);
			cmd->program = program;
			FINISH_ASYNC(cmd);
		} else
			ptrDeleteProgram(program);
	}

	void FunctionWrapper::wrGetProgramInfoLog(GLuint program, GLsizei bufSize, GLsizei* length, GLchar *infoLog)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdGetProgramInfoLog);
			cmd->program = program;
			cmd->bufSize = bufSize;
			cmd->length = length;
			cmd->infoLog = infoLog;
			FINISH_SYNCED(cmd);
		} else
			ptrGetProgramInfoLog(program, bufSize, length, infoLog);
	}

	void FunctionWrapper::wrGetShaderInfoLog(GLuint shader, GLsizei bufSize, GLsizei* length, GLchar *infoLog)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdGetShaderInfoLog);
			cmd->shader = shader;
			cmd->bufSize = bufSize;
			cmd->length = length;
			cmd->infoLog = infoLog;
			FINISH_SYNCED(cmd);
		} else
			ptrGetShaderInfoLog(shader, bufSize, length, infoLog);
	}

	void FunctionWrapper::wrGetShaderiv(GLuint shader, GLenum pname, GLint* params)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdGetShaderiv);
			cmd->shader = shader;
			cmd->pname = pname;
			cmd->params = params;
			FINISH_SYNCED(cmd);
		} else
			ptrGetShaderiv(shader, pname, params);
	}

	void FunctionWrapper::wrGetProgramiv(GLuint program, GLenum pname, GLint* params)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdGetProgramiv);
			cmd->program = program;
			cmd->pname = pname;
			cmd->params = params;
			FINISH_SYNCED(cmd);
		} else
			ptrGetProgramiv(program, pname, params);
	}

	void FunctionWrapper::wrEnableVertexAttribArray(GLuint index)
	{
		if (m_threaded_wrapper) {
			GlVertexAttribPointerManager::enableVertexAttributeIndex(index);
			auto* cmd = ALLOC_CMD(CmdEnableVertexAttribArray);
			cmd->index = index;
			FINISH_ASYNC(cmd);
		} else
			ptrEnableVertexAttribArray(index);
	}

	void FunctionWrapper::wrDisableVertexAttribArray(GLuint index)
	{
		if (m_threaded_wrapper) {
			GlVertexAttribPointerManager::disableVertexAttributeIndex(index);
			auto* cmd = ALLOC_CMD(CmdDisableVertexAttribArray);
			cmd->index = index;
			FINISH_ASYNC(cmd);
		} else
			ptrDisableVertexAttribArray(index);
	}

	void FunctionWrapper::wrVertexAttribPointer(GLuint index, GLint size, GLenum type, GLboolean normalized, GLsizei stride, const void *pointer)
	{
		if (m_threaded_wrapper) {
			if (m_fastVertexAttributes) {
				auto* cmd = ALLOC_CMD(CmdVertexAttribPointerBuffered);
				cmd->index = index;
				cmd->size = size;
				cmd->type = type;
				cmd->normalized = normalized;
				cmd->stride = stride;
				cmd->pointer = pointer;
				FINISH_ASYNC(cmd);
			} else {
				GlVertexAttribPointerManager::update(index, size, type, normalized, stride, pointer);
				auto* cmd = ALLOC_CMD(CmdVertexAttribPointerUnbuffered);
				cmd->index = index;
				cmd->size = size;
				cmd->type = type;
				cmd->normalized = normalized;
				cmd->stride = stride;
				cmd->pointer = pointer;
				FINISH_ASYNC(cmd);
			}
		} else
			ptrVertexAttribPointer(index, size, type, normalized, stride, pointer);
	}

	void FunctionWrapper::wrBindAttribLocation(GLuint program, GLuint index, const GLchar *name)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdBindAttribLocation);
			cmd->program = program;
			cmd->index = index;
			cmd->name = name;
			FINISH_SYNCED(cmd);
		} else
			ptrBindAttribLocation(program, index, name);
	}

	void FunctionWrapper::wrVertexAttrib1f(GLuint index, GLfloat x)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdVertexAttrib1f);
			cmd->index = index;
			cmd->x = x;
			FINISH_ASYNC(cmd);
		} else
			ptrVertexAttrib1f(index, x);
	}

	void FunctionWrapper::wrVertexAttrib4f(GLuint index, GLfloat x, GLfloat y, GLfloat z, GLfloat w)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdVertexAttrib4f);
			cmd->index = index;
			cmd->x = x;
			cmd->y = y;
			cmd->z = z;
			cmd->w = w;
			FINISH_ASYNC(cmd);
		} else
			ptrVertexAttrib4f(index, x, y, z, w);
	}

	void FunctionWrapper::wrVertexAttrib4fv(GLuint index, const GLfloat *v)
	{
		if (m_threaded_wrapper) {
			const size_t bytes = 4 * sizeof(GLfloat);
			PreparedPayload payload = preparePayload(v, bytes, &FunctionWrapper::flushPendingBatch);
			auto* cmd = ALLOC_CMD_EXTRA(CmdVertexAttrib4fv, alignCommandSize(payload.inlineBytes));
			cmd->index = index;
			writePayload(cmd, alignCommandSize(sizeof(*cmd)), cmd->v, payload, v);
			FINISH_ASYNC(cmd);
		} else
			ptrVertexAttrib4fv(index, v);
	}

	void FunctionWrapper::wrDepthRangef(GLfloat n, GLfloat f)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdDepthRangef);
			cmd->n = n;
			cmd->f = f;
			FINISH_ASYNC(cmd);
		} else
			ptrDepthRangef(n, f);
	}

	void FunctionWrapper::wrClearDepthf(GLfloat d)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdClearDepthf);
			cmd->d = d;
			FINISH_ASYNC(cmd);
		} else
			ptrClearDepthf(d);
	}

	void FunctionWrapper::wrDrawBuffers(GLsizei n, const GLenum *bufs)
	{
		if (m_threaded_wrapper) {
			const size_t bytes = (n > 0) ? static_cast<size_t>(n) * sizeof(GLenum) : 0;
			PreparedPayload payload = preparePayload(bufs, bytes, &FunctionWrapper::flushPendingBatch);
			auto* cmd = ALLOC_CMD_EXTRA(CmdDrawBuffers, alignCommandSize(payload.inlineBytes));
			cmd->n = n;
			writePayload(cmd, alignCommandSize(sizeof(*cmd)), cmd->bufs, payload, bufs);
			FINISH_ASYNC(cmd);
		} else
			ptrDrawBuffers(n, bufs);
	}

	void FunctionWrapper::wrGenFramebuffers(GLsizei n, GLuint* framebuffers)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_PRIORITY_CMD(CmdGenFramebuffers);
			cmd->n = n;
			cmd->framebuffers = framebuffers;
			submitPriorityCommandAndWait();
		} else
			ptrGenFramebuffers(n, framebuffers);
	}

	void FunctionWrapper::wrBindFramebuffer(GLenum target, GLuint framebuffer)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdBindFramebuffer);
			cmd->target = target;
			cmd->framebuffer = framebuffer;
			FINISH_ASYNC(cmd);
		} else
			ptrBindFramebuffer(target, framebuffer);
	}

	void FunctionWrapper::wrDeleteFramebuffers(GLsizei n, const GLuint *framebuffers)
	{
		if (m_threaded_wrapper) {
			const size_t bytes = (n > 0) ? static_cast<size_t>(n) * sizeof(GLuint) : 0;
			PreparedPayload payload = preparePayload(framebuffers, bytes, &FunctionWrapper::flushPendingBatch);
			auto* cmd = ALLOC_CMD_EXTRA(CmdDeleteFramebuffers, alignCommandSize(payload.inlineBytes));
			cmd->n = n;
			writePayload(cmd, alignCommandSize(sizeof(*cmd)), cmd->framebuffers, payload, framebuffers);
			FINISH_ASYNC(cmd);
		} else
			ptrDeleteFramebuffers(n, framebuffers);
	}

	void FunctionWrapper::wrFramebufferTexture2D(GLenum target, GLenum attachment, GLenum textarget, GLuint texture, GLint level)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdFramebufferTexture2D);
			cmd->target = target;
			cmd->attachment = attachment;
			cmd->textarget = textarget;
			cmd->texture = texture;
			cmd->level = level;
			FINISH_ASYNC(cmd);
		} else
			ptrFramebufferTexture2D(target, attachment, textarget, texture, level);
	}

	void FunctionWrapper::wrTexImage2DMultisample(GLenum target, GLsizei samples, GLenum internalformat, GLsizei width, GLsizei height, GLboolean fixedsamplelocations)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdTexImage2DMultisample);
			cmd->target = target;
			cmd->samples = samples;
			cmd->internalformat = internalformat;
			cmd->width = width;
			cmd->height = height;
			cmd->fixedsamplelocations = fixedsamplelocations;
			FINISH_ASYNC(cmd);
		} else
			ptrTexImage2DMultisample(target, samples, internalformat, width, height, fixedsamplelocations);
	}

	void FunctionWrapper::wrTexStorage2DMultisample(GLenum target, GLsizei samples, GLenum internalformat, GLsizei width, GLsizei height, GLboolean fixedsamplelocations)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdTexStorage2DMultisample);
			cmd->target = target;
			cmd->samples = samples;
			cmd->internalformat = internalformat;
			cmd->width = width;
			cmd->height = height;
			cmd->fixedsamplelocations = fixedsamplelocations;
			FINISH_ASYNC(cmd);
		} else
			ptrTexStorage2DMultisample(target, samples, internalformat, width, height, fixedsamplelocations);
	}

	void FunctionWrapper::wrGenRenderbuffers(GLsizei n, GLuint* renderbuffers)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_PRIORITY_CMD(CmdGenRenderbuffers);
			cmd->n = n;
			cmd->renderbuffers = renderbuffers;
			submitPriorityCommandAndWait();
		} else
			ptrGenRenderbuffers(n, renderbuffers);
	}

	void FunctionWrapper::wrBindRenderbuffer(GLenum target, GLuint renderbuffer)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdBindRenderbuffer);
			cmd->target = target;
			cmd->renderbuffer = renderbuffer;
			FINISH_ASYNC(cmd);
		} else
			ptrBindRenderbuffer(target, renderbuffer);
	}

	void FunctionWrapper::wrRenderbufferStorage(GLenum target, GLenum internalformat, GLsizei width, GLsizei height)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdRenderbufferStorage);
			cmd->target = target;
			cmd->internalformat = internalformat;
			cmd->width = width;
			cmd->height = height;
			FINISH_ASYNC(cmd);
		} else
			ptrRenderbufferStorage(target, internalformat, width, height);
	}

	void FunctionWrapper::wrDeleteRenderbuffers(GLsizei n, const GLuint *renderbuffers)
	{
		if (m_threaded_wrapper) {
			const size_t bytes = (n > 0) ? static_cast<size_t>(n) * sizeof(GLuint) : 0;
			PreparedPayload payload = preparePayload(renderbuffers, bytes, &FunctionWrapper::flushPendingBatch);
			auto* cmd = ALLOC_CMD_EXTRA(CmdDeleteRenderbuffers, alignCommandSize(payload.inlineBytes));
			cmd->n = n;
			writePayload(cmd, alignCommandSize(sizeof(*cmd)), cmd->renderbuffers, payload, renderbuffers);
			FINISH_ASYNC(cmd);
		} else
			ptrDeleteRenderbuffers(n, renderbuffers);
	}

	void FunctionWrapper::wrFramebufferRenderbuffer(GLenum target, GLenum attachment, GLenum renderbuffertarget, GLuint renderbuffer)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdFramebufferRenderbuffer);
			cmd->target = target;
			cmd->attachment = attachment;
			cmd->renderbuffertarget = renderbuffertarget;
			cmd->renderbuffer = renderbuffer;
			FINISH_ASYNC(cmd);
		} else
			ptrFramebufferRenderbuffer(target, attachment, renderbuffertarget, renderbuffer);
	}

	GLenum FunctionWrapper::wrCheckFramebufferStatus(GLenum target)
	{
		GLenum returnValue = GL_FRAMEBUFFER_COMPLETE;
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdCheckFramebufferStatus);
			cmd->target = target;
			cmd->returnValue = &returnValue;
			FINISH_SYNCED(cmd);
		} else
			returnValue = ptrCheckFramebufferStatus(target);
		return returnValue;
	}

	void FunctionWrapper::wrBlitFramebuffer(GLint srcX0, GLint srcY0, GLint srcX1, GLint srcY1, GLint dstX0, GLint dstY0, GLint dstX1, GLint dstY1, GLbitfield mask, GLenum filter)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdBlitFramebuffer);
			cmd->srcX0 = srcX0;
			cmd->srcY0 = srcY0;
			cmd->srcX1 = srcX1;
			cmd->srcY1 = srcY1;
			cmd->dstX0 = dstX0;
			cmd->dstY0 = dstY0;
			cmd->dstX1 = dstX1;
			cmd->dstY1 = dstY1;
			cmd->mask = mask;
			cmd->filter = filter;
			FINISH_ASYNC(cmd);
		} else
			ptrBlitFramebuffer(srcX0, srcY0, srcX1, srcY1, dstX0, dstY0, dstX1, dstY1, mask, filter);
	}

	void FunctionWrapper::wrGenVertexArrays(GLsizei n, GLuint* arrays)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_PRIORITY_CMD(CmdGenVertexArrays);
			cmd->n = n;
			cmd->arrays = arrays;
			submitPriorityCommandAndWait();
		} else
			ptrGenVertexArrays(n, arrays);
	}

	void FunctionWrapper::wrBindVertexArray(GLuint array)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdBindVertexArray);
			cmd->array = array;
			FINISH_ASYNC(cmd);
		} else
			ptrBindVertexArray(array);
	}

	void FunctionWrapper::wrDeleteVertexArrays(GLsizei n, const GLuint *arrays)
	{
		if (m_threaded_wrapper) {
			const size_t bytes = (n > 0) ? static_cast<size_t>(n) * sizeof(GLuint) : 0;
			PreparedPayload payload = preparePayload(arrays, bytes, &FunctionWrapper::flushPendingBatch);
			auto* cmd = ALLOC_CMD_EXTRA(CmdDeleteVertexArrays, alignCommandSize(payload.inlineBytes));
			cmd->n = n;
			writePayload(cmd, alignCommandSize(sizeof(*cmd)), cmd->arrays, payload, arrays);
			FINISH_ASYNC(cmd);
		} else
			ptrDeleteVertexArrays(n, arrays);
	}

	void FunctionWrapper::wrGenBuffers(GLsizei n, GLuint* buffers)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_PRIORITY_CMD(CmdGenBuffers);
			cmd->n = n;
			cmd->buffers = buffers;
			submitPriorityCommandAndWait();
		} else
			ptrGenBuffers(n, buffers);
	}

	void FunctionWrapper::wrBindBuffer(GLenum target, GLuint buffer)
	{
		if (m_threaded_wrapper) {
			GlBindBufferCommand::setBoundBuffer(target, buffer);
			auto* cmd = ALLOC_CMD(CmdBindBuffer);
			cmd->target = target;
			cmd->buffer = buffer;
			FINISH_ASYNC(cmd);
		} else
			ptrBindBuffer(target, buffer);
	}

	void FunctionWrapper::wrBufferData(GLenum target, GLsizeiptr size, const void *data, GLenum usage)
	{
		if (m_threaded_wrapper) {
			if (target == GL_ARRAY_BUFFER || target == GL_ELEMENT_ARRAY_BUFFER)
				m_fastVertexAttributes = true;

			const size_t bytes = (data != nullptr && size > 0) ? static_cast<size_t>(size) : 0;
			PreparedPayload payload = preparePayload(data, bytes, &FunctionWrapper::flushPendingBatch);
			auto* cmd = ALLOC_CMD_EXTRA(CmdBufferData, alignCommandSize(payload.inlineBytes));
			cmd->target = target;
			cmd->size = size;
			cmd->usage = usage;
			writePayload(cmd, alignCommandSize(sizeof(*cmd)), cmd->data, payload, data);
			FINISH_ASYNC(cmd);
		} else
			ptrBufferData(target, size, data, usage);
	}

	void FunctionWrapper::wrMapBuffer(GLenum target, GLenum access)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdMapBuffer);
			cmd->target = target;
			cmd->access = access;
			FINISH_ASYNC(cmd);
		} else
			ptrMapBuffer(target, access);
	}

	void* FunctionWrapper::wrMapBufferRange(GLenum target, GLintptr offset, GLsizeiptr length, GLbitfield access)
	{
		void* returnValue = nullptr;

		if (m_threaded_wrapper) {
			GLuint boundPixelBuffer = GlReadPixelsAsyncCommand::getBoundBuffer();
			if (target == GL_PIXEL_PACK_BUFFER && access == GL_MAP_READ_BIT &&
				GlBindBufferCommand::getBoundBuffer(GL_PIXEL_PACK_BUFFER) != boundPixelBuffer) {
				GLuint buffer = GlBindBufferCommand::getBoundBuffer(target);
				returnValue = GlMapBufferRangeReadAsyncCommand::acquireSnapshot(buffer, length);
				auto* cmd = ALLOC_CMD(CmdMapBufferRangeReadAsync);
				cmd->target = target;
				cmd->offset = offset;
				cmd->length = length;
				cmd->access = access;
				FINISH_ASYNC(cmd);
			} else if (access == GlMapBufferRangeWriteAsyncCommand::WRITE_ACCESS_ASYNC) {
				GlMapBufferRangeWriteAsyncCommand::setTemp(target, offset, length, access);
				returnValue = GlMapBufferRangeWriteAsyncCommand::getData(target, length)->data();
			} else {
				auto* cmd = ALLOC_CMD(CmdMapBufferRange);
				cmd->target = target;
				cmd->offset = offset;
				cmd->length = length;
				cmd->access = access;
				cmd->returnValue = &returnValue;
				FINISH_SYNCED(cmd);
			}
		} else {
			returnValue = ptrMapBufferRange(target, offset, length, access);
		}

		return returnValue;
	}

	GLboolean FunctionWrapper::wrUnmapBuffer(GLenum target)
	{
		GLboolean returnValue = GL_TRUE;

		if (m_threaded_wrapper) {
			GLbitfield accessTemp = GlMapBufferRangeWriteAsyncCommand::getTempAccess();
			GLenum targetTemp = GlMapBufferRangeWriteAsyncCommand::getTempTarget();

			if (accessTemp == GlMapBufferRangeWriteAsyncCommand::WRITE_ACCESS_ASYNC &&
				target == targetTemp) {
				GLintptr offsetTemp = GlMapBufferRangeWriteAsyncCommand::getTempOffset();
				GLsizeiptr lengthTemp = GlMapBufferRangeWriteAsyncCommand::getTempLength();
				auto dataToCopy = GlMapBufferRangeWriteAsyncCommand::getData(targetTemp, lengthTemp);
				const size_t bytes = (lengthTemp > 0) ? static_cast<size_t>(lengthTemp) : 0;

				PreparedPayload payload = preparePayload(dataToCopy->data(), bytes, &FunctionWrapper::flushPendingBatch);
				auto* cmd = ALLOC_CMD_EXTRA(CmdMapBufferRangeWriteAsync, alignCommandSize(payload.inlineBytes));
				cmd->target = targetTemp;
				cmd->offset = offsetTemp;
				cmd->length = lengthTemp;
				cmd->access = accessTemp;
				writePayload(cmd, alignCommandSize(sizeof(*cmd)), cmd->data, payload, dataToCopy->data());
				FINISH_ASYNC(cmd);
				GlMapBufferRangeWriteAsyncCommand::setTemp(0, 0, 0, 0);
				return returnValue;
			}

			if (target == GL_PIXEL_PACK_BUFFER && GlMapBufferRangeReadAsyncCommand::isMapped()) {
				GlMapBufferRangeReadAsyncCommand::releaseSnapshot();
				return returnValue;
			}

			auto* cmd = ALLOC_CMD(CmdUnmapBufferAsync);
			cmd->target = target;
			FINISH_ASYNC(cmd);
		} else
			returnValue = ptrUnmapBuffer(target);

		return returnValue;
	}

	void FunctionWrapper::wrDeleteBuffers(GLsizei n, const GLuint *buffers)
	{
		if (m_threaded_wrapper) {
			const size_t bytes = (n > 0) ? static_cast<size_t>(n) * sizeof(GLuint) : 0;
			PreparedPayload payload = preparePayload(buffers, bytes, &FunctionWrapper::flushPendingBatch);
			auto* cmd = ALLOC_CMD_EXTRA(CmdDeleteBuffers, alignCommandSize(payload.inlineBytes));
			cmd->n = n;
			writePayload(cmd, alignCommandSize(sizeof(*cmd)), cmd->buffers, payload, buffers);
			FINISH_ASYNC(cmd);
		} else
			ptrDeleteBuffers(n, buffers);
	}

	void FunctionWrapper::wrBindImageTexture(GLuint unit, GLuint texture, GLint level, GLboolean layered, GLint layer, GLenum access, GLenum format)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdBindImageTexture);
			cmd->unit = unit;
			cmd->texture = texture;
			cmd->level = level;
			cmd->layered = layered;
			cmd->layer = layer;
			cmd->access = access;
			cmd->format = format;
			FINISH_ASYNC(cmd);
		} else
			ptrBindImageTexture(unit, texture, level, layered, layer, access, format);
	}

	void FunctionWrapper::wrMemoryBarrier(GLbitfield barriers)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdMemoryBarrier);
			cmd->barriers = barriers;
			FINISH_ASYNC(cmd);
		} else
			ptrMemoryBarrier(barriers);
	}

	void FunctionWrapper::wrTextureBarrier()
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdTextureBarrier);
			FINISH_ASYNC(cmd);
		} else
			ptrTextureBarrier();
	}

	void FunctionWrapper::wrTextureBarrierNV()
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdTextureBarrierNV);
			FINISH_ASYNC(cmd);
		} else
			ptrTextureBarrierNV();
	}

	const GLubyte* FunctionWrapper::wrGetStringi(GLenum name, GLuint index)
	{
		const GLubyte* returnValue = nullptr;
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_PRIORITY_CMD(CmdGetStringi);
			cmd->name = name;
			cmd->index = index;
			cmd->returnValue = &returnValue;
			submitPriorityCommandAndWait();
		} else
			returnValue = ptrGetStringi(name, index);
		return returnValue;
	}

	void FunctionWrapper::wrInvalidateFramebuffer(GLenum target, GLsizei numAttachments, const GLenum *attachments)
	{
		if (m_threaded_wrapper) {
			const size_t bytes = (numAttachments > 0) ? static_cast<size_t>(numAttachments) * sizeof(GLenum) : 0;
			PreparedPayload payload = preparePayload(attachments, bytes, &FunctionWrapper::flushPendingBatch);
			auto* cmd = ALLOC_CMD_EXTRA(CmdInvalidateFramebuffer, alignCommandSize(payload.inlineBytes));
			cmd->target = target;
			cmd->numAttachments = numAttachments;
			writePayload(cmd, alignCommandSize(sizeof(*cmd)), cmd->attachments, payload, attachments);
			FINISH_ASYNC(cmd);
		} else
			ptrInvalidateFramebuffer(target, numAttachments, attachments);
	}

	void FunctionWrapper::wrBufferStorage(GLenum target, GLsizeiptr size, const void *data, GLbitfield flags)
	{
		if (m_threaded_wrapper) {
			if (target == GL_ARRAY_BUFFER || target == GL_ELEMENT_ARRAY_BUFFER)
				m_fastVertexAttributes = true;

			const size_t bytes = (data != nullptr && size > 0) ? static_cast<size_t>(size) : 0;
			PreparedPayload payload = preparePayload(data, bytes, &FunctionWrapper::flushPendingBatch);
			auto* cmd = ALLOC_CMD_EXTRA(CmdBufferStorage, alignCommandSize(payload.inlineBytes));
			cmd->target = target;
			cmd->size = size;
			cmd->flags = flags;
			writePayload(cmd, alignCommandSize(sizeof(*cmd)), cmd->data, payload, data);
			FINISH_ASYNC(cmd);
		} else
			ptrBufferStorage(target, size, data, flags);
	}

	GLsync FunctionWrapper::wrFenceSync(GLenum condition, GLbitfield flags)
	{
		GLsync returnValue = nullptr;
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdFenceSync);
			cmd->condition = condition;
			cmd->flags = flags;
			cmd->returnValue = &returnValue;
			FINISH_SYNCED(cmd);
		} else
			returnValue = ptrFenceSync(condition, flags);
		return returnValue;
	}

	void FunctionWrapper::wrClientWaitSync(GLsync sync, GLbitfield flags, GLuint64 timeout)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdClientWaitSync);
			cmd->sync = sync;
			cmd->flags = flags;
			cmd->timeout = timeout;
			FINISH_SYNCED(cmd);
		} else
			ptrClientWaitSync(sync, flags, timeout);
	}

	void FunctionWrapper::wrDeleteSync(GLsync sync)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdDeleteSync);
			cmd->sync = sync;
			FINISH_SYNCED(cmd);
		} else
			ptrDeleteSync(sync);
	}

	GLuint FunctionWrapper::wrGetUniformBlockIndex(GLuint program, const GLchar *uniformBlockName)
	{
		GLuint returnValue = 0;
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdGetUniformBlockIndex);
			cmd->program = program;
			cmd->uniformBlockName = uniformBlockName;
			cmd->returnValue = &returnValue;
			FINISH_SYNCED(cmd);
		} else
			returnValue = ptrGetUniformBlockIndex(program, uniformBlockName);
		return returnValue;
	}

	void FunctionWrapper::wrUniformBlockBinding(GLuint program, GLuint uniformBlockIndex, GLuint uniformBlockBinding)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdUniformBlockBinding);
			cmd->program = program;
			cmd->uniformBlockIndex = uniformBlockIndex;
			cmd->uniformBlockBinding = uniformBlockBinding;
			FINISH_ASYNC(cmd);
		} else
			ptrUniformBlockBinding(program, uniformBlockIndex, uniformBlockBinding);
	}

	void FunctionWrapper::wrGetActiveUniformBlockiv(GLuint program, GLuint uniformBlockIndex, GLenum pname, GLint* params)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdGetActiveUniformBlockiv);
			cmd->program = program;
			cmd->uniformBlockIndex = uniformBlockIndex;
			cmd->pname = pname;
			cmd->params = params;
			FINISH_SYNCED(cmd);
		} else
			ptrGetActiveUniformBlockiv(program, uniformBlockIndex, pname, params);
	}

	void FunctionWrapper::wrGetUniformIndices(GLuint program, GLsizei uniformCount, const GLchar *const*uniformNames, GLuint* uniformIndices)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdGetUniformIndices);
			cmd->program = program;
			cmd->uniformCount = uniformCount;
			cmd->uniformNames = uniformNames;
			cmd->uniformIndices = uniformIndices;
			FINISH_SYNCED(cmd);
		} else
			ptrGetUniformIndices(program, uniformCount, uniformNames, uniformIndices);
	}

	void FunctionWrapper::wrGetActiveUniformsiv(GLuint program, GLsizei uniformCount, const GLuint *uniformIndices, GLenum pname, GLint* params)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdGetActiveUniformsiv);
			cmd->program = program;
			cmd->uniformCount = uniformCount;
			cmd->uniformIndices = uniformIndices;
			cmd->pname = pname;
			cmd->params = params;
			FINISH_SYNCED(cmd);
		} else
			ptrGetActiveUniformsiv(program, uniformCount, uniformIndices, pname, params);
	}

	void FunctionWrapper::wrBindBufferBase(GLenum target, GLuint index, GLuint buffer)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdBindBufferBase);
			cmd->target = target;
			cmd->index = index;
			cmd->buffer = buffer;
			FINISH_ASYNC(cmd);
		} else
			ptrBindBufferBase(target, index, buffer);
	}

	void FunctionWrapper::wrBindBufferRange(GLenum target, GLuint index, GLuint buffer, GLintptr offset, GLsizeiptr size)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdBindBufferRange);
			cmd->target = target;
			cmd->index = index;
			cmd->buffer = buffer;
			cmd->offset = offset;
			cmd->size = size;
			FINISH_ASYNC(cmd);
		} else
			ptrBindBufferRange(target, index, buffer, offset, size);
	}

	void FunctionWrapper::wrBufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, const void *data)
	{
		if (m_threaded_wrapper) {
			const size_t bytes = (data != nullptr && size > 0) ? static_cast<size_t>(size) : 0;
			PreparedPayload payload = preparePayload(data, bytes, &FunctionWrapper::flushPendingBatch);
			auto* cmd = ALLOC_CMD_EXTRA(CmdBufferSubData, alignCommandSize(payload.inlineBytes));
			cmd->target = target;
			cmd->offset = offset;
			cmd->size = size;
			writePayload(cmd, alignCommandSize(sizeof(*cmd)), cmd->data, payload, data);
			FINISH_ASYNC(cmd);
		} else
			ptrBufferSubData(target, offset, size, data);
	}

	void FunctionWrapper::wrGetProgramBinary(GLuint program, GLsizei bufSize, GLsizei* length, GLenum* binaryFormat, void *binary)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdGetProgramBinary);
			cmd->program = program;
			cmd->bufSize = bufSize;
			cmd->length = length;
			cmd->binaryFormat = binaryFormat;
			cmd->binary = binary;
			FINISH_SYNCED(cmd);
		} else
			ptrGetProgramBinary(program, bufSize, length, binaryFormat, binary);
	}

	void FunctionWrapper::wrProgramBinary(GLuint program, GLenum binaryFormat, const void *binary, GLsizei length)
	{
		if (m_threaded_wrapper) {
			const size_t bytes = (binary != nullptr && length > 0) ? static_cast<size_t>(length) : 0;
			PreparedPayload payload = preparePayload(binary, bytes, &FunctionWrapper::flushPendingBatch);
			auto* cmd = ALLOC_CMD_EXTRA(CmdProgramBinary, alignCommandSize(payload.inlineBytes));
			cmd->program = program;
			cmd->binaryFormat = binaryFormat;
			cmd->length = length;
			writePayload(cmd, alignCommandSize(sizeof(*cmd)), cmd->binary, payload, binary);
			FINISH_ASYNC(cmd);
		} else
			ptrProgramBinary(program, binaryFormat, binary, length);
	}

	void FunctionWrapper::wrProgramParameteri(GLuint program, GLenum pname, GLint value)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdProgramParameteri);
			cmd->program = program;
			cmd->pname = pname;
			cmd->value = value;
			FINISH_ASYNC(cmd);
		} else
			ptrProgramParameteri(program, pname, value);
	}

	void FunctionWrapper::wrTexStorage2D(GLenum target, GLsizei levels, GLenum internalformat, GLsizei width, GLsizei height)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdTexStorage2D);
			cmd->target = target;
			cmd->levels = levels;
			cmd->internalformat = internalformat;
			cmd->width = width;
			cmd->height = height;
			FINISH_ASYNC(cmd);
		} else
			ptrTexStorage2D(target, levels, internalformat, width, height);
	}

	void FunctionWrapper::wrTextureStorage2D(GLuint texture, GLsizei levels, GLenum internalformat, GLsizei width, GLsizei height)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdTextureStorage2D);
			cmd->texture = texture;
			cmd->levels = levels;
			cmd->internalformat = internalformat;
			cmd->width = width;
			cmd->height = height;
			FINISH_ASYNC(cmd);
		} else
			ptrTextureStorage2D(texture, levels, internalformat, width, height);
	}

	void FunctionWrapper::wrTextureSubImage2D(GLuint texture, GLint level, GLint xoffset, GLint yoffset, GLsizei width, GLsizei height, GLenum format, GLenum type, const void *pixels)
	{
		if (m_threaded_wrapper) {
			int totalBytes = getTextureBytes(format, type, width, height);
			if (totalBytes < 0) {
				LOG(LOG_ERROR, "INVALID TEXTURE: format=%d type=%d total=%d", format, type, totalBytes);
			}
			const size_t bytes = (totalBytes > 0 && pixels != nullptr) ? static_cast<size_t>(totalBytes) : 0;
			PreparedPayload payload = preparePayload(pixels, bytes, &FunctionWrapper::flushPendingBatch);
			auto* cmd = ALLOC_CMD_EXTRA(CmdTextureSubImage2D, alignCommandSize(payload.inlineBytes));
			cmd->texture = texture;
			cmd->level = level;
			cmd->xoffset = xoffset;
			cmd->yoffset = yoffset;
			cmd->width = width;
			cmd->height = height;
			cmd->format = format;
			cmd->type = type;
			writePayload(cmd, alignCommandSize(sizeof(*cmd)), cmd->pixels, payload, pixels);
			FINISH_ASYNC(cmd);
		} else
			ptrTextureSubImage2D(texture, level, xoffset, yoffset, width, height, format, type, pixels);
	}

	void FunctionWrapper::wrTextureStorage2DMultisample(GLuint texture, GLenum target, GLsizei samples, GLenum internalformat, GLsizei width, GLsizei height, GLboolean fixedsamplelocations)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdTextureStorage2DMultisample);
			cmd->texture = texture;
			cmd->target = target;
			cmd->samples = samples;
			cmd->internalformat = internalformat;
			cmd->width = width;
			cmd->height = height;
			cmd->fixedsamplelocations = fixedsamplelocations;
			FINISH_ASYNC(cmd);
		} else
			ptrTextureStorage2DMultisample(texture, target, samples, internalformat, width, height, fixedsamplelocations);
	}

	void FunctionWrapper::wrTextureParameteri(GLuint texture, GLenum pname, GLint param)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdTextureParameteri);
			cmd->texture = texture;
			cmd->pname = pname;
			cmd->param = param;
			FINISH_ASYNC(cmd);
		} else
			ptrTextureParameteri(texture, pname, param);
	}

	void FunctionWrapper::wrTextureParameterf(GLuint texture, GLenum pname, GLfloat param)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdTextureParameterf);
			cmd->texture = texture;
			cmd->pname = pname;
			cmd->param = param;
			FINISH_ASYNC(cmd);
		} else
			ptrTextureParameterf(texture, pname, param);
	}

	void FunctionWrapper::wrCreateTextures(GLenum target, GLsizei n, GLuint* textures)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_PRIORITY_CMD(CmdCreateTextures);
			cmd->target = target;
			cmd->n = n;
			cmd->textures = textures;
			submitPriorityCommandAndWait();
		} else
			ptrCreateTextures(target, n, textures);
	}

	void FunctionWrapper::wrCreateBuffers(GLsizei n, GLuint* buffers)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_PRIORITY_CMD(CmdCreateBuffers);
			cmd->n = n;
			cmd->buffers = buffers;
			submitPriorityCommandAndWait();
		} else
			ptrCreateBuffers(n, buffers);
	}

	void FunctionWrapper::wrCreateFramebuffers(GLsizei n, GLuint* framebuffers)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_PRIORITY_CMD(CmdCreateFramebuffers);
			cmd->n = n;
			cmd->framebuffers = framebuffers;
			submitPriorityCommandAndWait();
		} else
			ptrCreateFramebuffers(n, framebuffers);
	}

	void FunctionWrapper::wrNamedFramebufferTexture(GLuint framebuffer, GLenum attachment, GLuint texture, GLint level)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdNamedFramebufferTexture);
			cmd->framebuffer = framebuffer;
			cmd->attachment = attachment;
			cmd->texture = texture;
			cmd->level = level;
			FINISH_ASYNC(cmd);
		} else
			ptrNamedFramebufferTexture(framebuffer, attachment, texture, level);
	}

	void FunctionWrapper::wrDrawRangeElementsBaseVertex(GLenum mode, GLuint start, GLuint end, GLsizei count, GLenum type, const u16* indices, GLint basevertex)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdDrawRangeElementsBaseVertex);
			cmd->mode = mode;
			cmd->start = start;
			cmd->end = end;
			cmd->count = count;
			cmd->type = type;
			cmd->indices = indices;
			cmd->basevertex = basevertex;
			FINISH_ASYNC(cmd);
		} else
			ptrDrawRangeElementsBaseVertex(mode, start, end, count, type, indices, basevertex);
	}

	void FunctionWrapper::wrFlushMappedBufferRange(GLenum target, GLintptr offset, GLsizeiptr length)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdFlushMappedBufferRange);
			cmd->target = target;
			cmd->offset = offset;
			cmd->length = length;
			FINISH_ASYNC(cmd);
		} else
			ptrFlushMappedBufferRange(target, offset, length);
	}

	void FunctionWrapper::wrFinish()
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdFinish);
			FINISH_SYNCED(cmd);
		} else
			ptrFinish();
	}

	void FunctionWrapper::wrFlush()
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdFlush);
			FINISH_SYNCED(cmd);
		} else
			ptrFlush();
	}

	void FunctionWrapper::wrCopyTexImage2D(GLenum target, GLint level, GLenum internalformat, GLint x, GLint y, GLsizei width, GLsizei height, GLint border)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdCopyTexImage2D);
			cmd->target = target;
			cmd->level = level;
			cmd->internalformat = internalformat;
			cmd->x = x;
			cmd->y = y;
			cmd->width = width;
			cmd->height = height;
			cmd->border = border;
			FINISH_ASYNC(cmd);
		} else
			ptrCopyTexImage2D(target, level, internalformat, x, y, width, height, border);
	}

	void FunctionWrapper::wrDebugMessageCallback(GLDEBUGPROC callback, const void *userParam)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdDebugMessageCallback);
			cmd->callback = callback;
			cmd->userParam = userParam;
			FINISH_SYNCED(cmd);
		} else
			ptrDebugMessageCallback(callback, userParam);
	}

	void FunctionWrapper::wrDebugMessageControl(GLenum source, GLenum type, GLenum severity, GLsizei count, const GLuint *ids, GLboolean enabled)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdDebugMessageControl);
			cmd->source = source;
			cmd->type = type;
			cmd->severity = severity;
			cmd->count = count;
			cmd->ids = ids;
			cmd->enabled = enabled;
			FINISH_SYNCED(cmd);
		} else
			ptrDebugMessageControl(source, type, severity, count, ids, enabled);
	}

	void FunctionWrapper::wrEGLImageTargetTexture2DOES(GLenum target, void* image)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdEGLImageTargetTexture2DOES);
			cmd->target = target;
			cmd->image = image;
			FINISH_ASYNC(cmd);
		} else
			ptrEGLImageTargetTexture2DOES(target, image);
	}

	void FunctionWrapper::wrEGLImageTargetRenderbufferStorageOES(GLenum target, void* image)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdEGLImageTargetRenderbufferStorageOES);
			cmd->target = target;
			cmd->image = image;
			FINISH_ASYNC(cmd);
		} else
			ptrEGLImageTargetRenderbufferStorageOES(target, image);
	}

#if defined(OS_ANDROID)
	EGLClientBuffer FunctionWrapper::ewrGetNativeClientBufferANDROID(const AHardwareBuffer *buffer)
	{
		EGLClientBuffer returnValue = nullptr;
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdEglGetNativeClientBufferANDROID);
			cmd->buffer = buffer;
			cmd->returnValue = &returnValue;
			FINISH_SYNCED(cmd);
		} else
			returnValue = ptrGetNativeClientBufferANDROID(buffer);
		return returnValue;
	}

#ifdef EGL
	void FunctionWrapper::ewrCreateNativeFenceFDAsync(std::shared_ptr<NativeFenceState> _state)
	{
		if (m_threaded_wrapper) {
			EglNativeFenceQueue::push(std::move(_state));
			auto* cmd = ALLOC_CMD(CmdEglCreateNativeFenceFD);
			FINISH_ASYNC_FLUSH(cmd);
		} else
			createNativeFenceOnCurrentThread(_state);
	}
#endif
#endif

#ifdef MUPENPLUSAPI
	m64p_error FunctionWrapper::CoreVideo_Init()
	{
		m64p_error returnValue = M64ERR_SUCCESS;
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdCoreVideoInit);
			cmd->returnValue = &returnValue;
			FINISH_SYNCED(cmd);
		} else
			returnValue = ::CoreVideo_Init();
		return returnValue;
	}

	void FunctionWrapper::CoreVideo_Quit()
	{
		if (m_threaded_wrapper && m_commandExecutionThread.joinable()) {
			auto* quitCmd = ALLOC_CMD(CmdCoreVideoQuit);
			FINISH_SYNCED(quitCmd);
			auto* shutdownCmd = ALLOC_CMD(CmdShutdown);
			FINISH_ASYNC_FLUSH(shutdownCmd);
		} else
			::CoreVideo_Quit();

		m_shutdown = true;

#ifndef GL_DEBUG
		if (m_commandExecutionThread.joinable()) {
			{
				std::lock_guard<std::mutex> lock(m_condvarMutex);
				m_condition.notify_all();
			}
			m_commandExecutionThread.join();
		}
		m_threaded_wrapper = false;
		m_currentBatch = nullptr;
		m_batchPool.reset();
		m_hasPriorityCommand.store(false, std::memory_order_relaxed);
#endif
		m_fastVertexAttributes = false;
		m_swapBuffersQueued = 0;
		resetWrappedGlState();
	}

	m64p_error FunctionWrapper::CoreVideo_SetVideoMode(int screenWidth, int screenHeight, int bitsPerPixel, m64p_video_mode mode, m64p_video_flags flags)
	{
		m64p_error returnValue = M64ERR_SUCCESS;
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdCoreVideoSetVideoMode);
			cmd->screenWidth = screenWidth;
			cmd->screenHeight = screenHeight;
			cmd->bitsPerPixel = bitsPerPixel;
			cmd->mode = mode;
			cmd->flags = flags;
			cmd->returnValue = &returnValue;
			FINISH_SYNCED(cmd);
		} else {
			returnValue = ::CoreVideo_SetVideoMode(screenWidth, screenHeight, bitsPerPixel, mode, flags);
			initGLFunctions();
		}
		return returnValue;
	}

	m64p_error FunctionWrapper::CoreVideo_SetVideoModeWithRate(int screenWidth, int screenHeight, int refreshRate, int bitsPerPixel, m64p_video_mode mode, m64p_video_flags flags)
	{
		m64p_error returnValue = M64ERR_SUCCESS;
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdCoreVideoSetVideoModeWithRate);
			cmd->screenWidth = screenWidth;
			cmd->screenHeight = screenHeight;
			cmd->refreshRate = refreshRate;
			cmd->bitsPerPixel = bitsPerPixel;
			cmd->mode = mode;
			cmd->flags = flags;
			cmd->returnValue = &returnValue;
			FINISH_SYNCED(cmd);
		} else {
			returnValue = ::CoreVideo_SetVideoModeWithRate(screenWidth, screenHeight, refreshRate, bitsPerPixel, mode, flags);
			initGLFunctions();
		}
		return returnValue;
	}

	void FunctionWrapper::CoreVideo_GL_SetAttribute(m64p_GLattr attribute, int value)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdCoreVideoGLSetAttribute);
			cmd->attribute = attribute;
			cmd->value = value;
			FINISH_SYNCED(cmd);
		} else
			::CoreVideo_GL_SetAttribute(attribute, value);
	}

	void FunctionWrapper::CoreVideo_GL_GetAttribute(m64p_GLattr attribute, int *value)
	{
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdCoreVideoGLGetAttribute);
			cmd->attribute = attribute;
			cmd->value = value;
			FINISH_SYNCED(cmd);
		} else
			::CoreVideo_GL_GetAttribute(attribute, value);
	}

	void FunctionWrapper::CoreVideo_GL_SwapBuffers()
	{
		++m_swapBuffersQueued;

		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdCoreVideoGLSwapBuffers);
			FINISH_ASYNC_FLUSH(cmd);
		} else {
			::CoreVideo_GL_SwapBuffers();
			ReduceSwapBuffersQueued();
		}
	}
#else
	bool FunctionWrapper::windowsStart()
	{
		bool returnValue = false;
		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdWindowsStart);
			cmd->returnValue = &returnValue;
			FINISH_SYNCED(cmd);
		} else
			returnValue = WindowsWGL::start();
		return returnValue;
	}

	void FunctionWrapper::windowsStop()
	{
		if (m_threaded_wrapper && m_commandExecutionThread.joinable()) {
			auto* stopCmd = ALLOC_CMD(CmdWindowsStop);
			FINISH_SYNCED(stopCmd);
			auto* shutdownCmd = ALLOC_CMD(CmdShutdown);
			FINISH_ASYNC_FLUSH(shutdownCmd);
		} else
			WindowsWGL::stop();

		m_shutdown = true;

#ifndef GL_DEBUG
		if (m_commandExecutionThread.joinable()) {
			{
				std::lock_guard<std::mutex> lock(m_condvarMutex);
				m_condition.notify_all();
			}
			m_commandExecutionThread.join();
		}
		m_threaded_wrapper = false;
		m_currentBatch = nullptr;
		m_batchPool.reset();
		m_hasPriorityCommand.store(false, std::memory_order_relaxed);
#endif
		m_fastVertexAttributes = false;
		m_swapBuffersQueued = 0;
		resetWrappedGlState();
	}

	void FunctionWrapper::windowsSwapBuffers()
	{
		++m_swapBuffersQueued;

		if (m_threaded_wrapper) {
			auto* cmd = ALLOC_CMD(CmdWindowsSwapBuffers);
			FINISH_ASYNC_FLUSH(cmd);
		} else {
			WindowsWGL::swapBuffers();
			ReduceSwapBuffersQueued();
		}
	}
#endif

	void FunctionWrapper::ReduceSwapBuffersQueued()
	{
		--m_swapBuffersQueued;

		if (m_swapBuffersQueued <= MAX_SWAP) {
			std::lock_guard<std::mutex> lock(m_condvarMutex);
			m_condition.notify_all();
		}
	}

	void FunctionWrapper::WaitForSwapBuffersQueued()
	{
		std::unique_lock<std::mutex> lock(m_condvarMutex);

		if (!m_shutdown && m_swapBuffersQueued > MAX_SWAP) {
			m_condition.wait(lock, [] {
				return FunctionWrapper::m_shutdown ||
					   FunctionWrapper::m_swapBuffersQueued <= MAX_SWAP;
			});
		}
	}

	int FunctionWrapper::getTextureBytes(GLenum format, GLenum type, int width, int height)
	{
		int components = 0;
		int bytesPerPixel = 0;

		switch (format)
		{
		case GL_RED:
		case GL_RED_INTEGER:
		case GL_STENCIL_INDEX:
		case GL_DEPTH_COMPONENT:
		case GL_LUMINANCE:
			components = 1;
			break;
		case GL_RG:
		case GL_RG_INTEGER:
		case GL_DEPTH_STENCIL:
			components = 2;
			break;
		case GL_RGB:
		case GL_BGR:
		case GL_RGB_INTEGER:
		case GL_BGR_INTEGER:
			components = 3;
			break;
		case GL_RGBA:
		case GL_BGRA:
		case GL_RGBA_INTEGER:
		case GL_BGRA_INTEGER:
			components = 4;
			break;
		default:
			components = -1;
		}

		switch (type)
		{
		case GL_UNSIGNED_BYTE:
		case GL_BYTE:
			bytesPerPixel = components * 1;
			break;
		case GL_UNSIGNED_SHORT:
		case GL_SHORT:
		case GL_HALF_FLOAT:
			bytesPerPixel = components * 2;
			break;
		case GL_UNSIGNED_INT:
		case GL_INT:
		case GL_FLOAT:
			bytesPerPixel = components * 4;
			break;
		case GL_UNSIGNED_BYTE_3_3_2:
		case GL_UNSIGNED_BYTE_2_3_3_REV:
			bytesPerPixel = 1;
			break;
		case GL_UNSIGNED_SHORT_5_6_5:
		case GL_UNSIGNED_SHORT_5_6_5_REV:
		case GL_UNSIGNED_SHORT_4_4_4_4:
		case GL_UNSIGNED_SHORT_4_4_4_4_REV:
		case GL_UNSIGNED_SHORT_5_5_5_1:
		case GL_UNSIGNED_SHORT_1_5_5_5_REV:
			bytesPerPixel = 2;
			break;
		case GL_UNSIGNED_INT_8_8_8_8:
		case GL_UNSIGNED_INT_8_8_8_8_REV:
		case GL_UNSIGNED_INT_10_10_10_2:
		case GL_UNSIGNED_INT_2_10_10_10_REV:
			bytesPerPixel = 4;
			break;
		default:
			bytesPerPixel = -1;
		}

		int textureSize = bytesPerPixel * width * height;

		if (textureSize < 0)
		{
			std::stringstream log;
			log << "Invalid texture params: component=" << std::dec << components
				<< " bytesPerPixel=" << bytesPerPixel
				<< " format=0x" << std::hex << format
				<< " type=0x" << type
				<< " width=" << std::dec << width
				<< " height=" << height
				<< " size=" << bytesPerPixel * width * height;
			LOG(LOG_ERROR, log.str().c_str());
		}

		return textureSize;
	}
}
