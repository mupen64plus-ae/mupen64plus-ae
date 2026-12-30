#include "RingBufferPool.h"
#include <memory>
#include <algorithm>
#include <sstream>
#include <Log.h>

namespace opengl {


PoolBufferPointer::PoolBufferPointer() :
	m_offset(0),
	m_size(0),
	m_realSize(0),
	m_isValid(false)
{

}

PoolBufferPointer::PoolBufferPointer(size_t _offset, size_t _size, size_t _realSize, bool _isValid) :
	m_offset(_offset),
	m_size(_size),
	m_realSize(_realSize),
	m_isValid(_isValid)
{
}

PoolBufferPointer::PoolBufferPointer(const PoolBufferPointer& other) :
	m_offset(other.m_offset),
	m_size(other.m_size),
	m_realSize(other.m_realSize),
	m_isValid(other.m_isValid)
{
}

PoolBufferPointer& PoolBufferPointer::operator=(const PoolBufferPointer& other)
{
	m_offset = other.m_offset;
	m_size = other.m_size;
	m_realSize = other.m_realSize;
	m_isValid = other.m_isValid;
	return *this;
}

bool PoolBufferPointer::isValid() const
{
	return m_isValid;
}

size_t PoolBufferPointer::getSize() const
{
	return m_size;
}

RingBufferPool::RingBufferPool(size_t _poolSize) :
	m_inUseStartOffset(0),
	m_inUseEndOffset(0),
	m_liveBuffers(0),
	m_waiting(false),
	m_poolBuffer(std::min(m_startBufferPoolSize, _poolSize), 0),
	m_maxBufferPoolSize(_poolSize)
{

}

bool RingBufferPool::canAllocate(size_t _realBufferSize, size_t& _startOffset) const
{
	const size_t capacity = m_poolBuffer.size();
	if (_realBufferSize > capacity) {
		return false;
	}

	if (m_liveBuffers == 0) {
		_startOffset = 0;
		return true;
	}

	if (m_inUseStartOffset < m_inUseEndOffset) {
		if (m_inUseEndOffset + _realBufferSize <= capacity) {
			_startOffset = m_inUseEndOffset;
			return true;
		}
		if (_realBufferSize <= m_inUseStartOffset) {
			_startOffset = 0;
			return true;
		}
		return false;
	}

	// Wrapped (or full when m_inUseEndOffset == m_inUseStartOffset):
	// free space is strictly [m_inUseEndOffset, m_inUseStartOffset).
	if (m_inUseEndOffset + _realBufferSize <= m_inUseStartOffset) {
		_startOffset = m_inUseEndOffset;
		return true;
	}

	return false;
}

PoolBufferPointer RingBufferPool::createPoolBuffer(const char* _buffer, size_t _bufferSize, void (*_onBeforeWait)())
{
	if (_buffer == nullptr || _bufferSize == 0) {
		return PoolBufferPointer();
	}

	const size_t byteAlignment = 8;
	if (_bufferSize > m_maxBufferPoolSize) {
		std::stringstream errorString;
		errorString << " Attempted to create buffer of invalid size, size=" << _bufferSize << ", max_size=" << m_maxBufferPoolSize;
		LOG(LOG_ERROR, errorString.str().c_str());
		throw std::runtime_error(errorString.str().c_str());
	}

	size_t realBufferSize = _bufferSize;
	const size_t remainder = _bufferSize % byteAlignment;
	if (remainder != 0) {
		const size_t padding = byteAlignment - remainder;
		if (padding > m_maxBufferPoolSize - _bufferSize) {
			std::stringstream errorString;
			errorString << " Attempted to create buffer of invalid size, size=" << (_bufferSize + padding) << ", max_size=" << m_maxBufferPoolSize;
			LOG(LOG_ERROR, errorString.str().c_str());
			throw std::runtime_error(errorString.str().c_str());
		}
		realBufferSize = _bufferSize + padding;
	}

	size_t startOffset = 0;
	char* destPtr = nullptr;

	{
		std::unique_lock<std::mutex> lock(m_mutex);

		if (realBufferSize > m_poolBuffer.size()) {
			// Wait until the pool is completely empty before resizing so no
			// consumer holds a pointer into the old backing storage.
			if (m_liveBuffers != 0) {
				if (_onBeforeWait != nullptr) {
					lock.unlock();
					_onBeforeWait();
					lock.lock();
				}
				if (m_liveBuffers != 0) {
					m_waiting = true;
					m_condition.wait(lock, [this] { return m_liveBuffers == 0; });
					m_waiting = false;
				}
			}

			std::stringstream logString;
			logString << " Increasing buffer size from " << m_poolBuffer.size() << " to " << realBufferSize;
			LOG(LOG_VERBOSE, logString.str().c_str());
			m_poolBuffer.resize(realBufferSize);
			m_inUseStartOffset = 0;
			m_inUseEndOffset = 0;
		}

		if (!canAllocate(realBufferSize, startOffset)) {
			if (_onBeforeWait != nullptr) {
				lock.unlock();
				_onBeforeWait();
				lock.lock();
			}
			if (!canAllocate(realBufferSize, startOffset)) {
				m_waiting = true;
				m_condition.wait(lock, [this, realBufferSize, &startOffset] {
					return canAllocate(realBufferSize, startOffset);
				});
				m_waiting = false;
			}
		}

		if (m_liveBuffers == 0) {
			m_inUseStartOffset = 0;
		}
		m_inUseEndOffset = startOffset + realBufferSize;
		++m_liveBuffers;
		destPtr = m_poolBuffer.data() + startOffset;
	}

	std::copy_n(_buffer, _bufferSize, destPtr);

	return PoolBufferPointer(startOffset, _bufferSize, realBufferSize, true);
}

const char* RingBufferPool::getBufferFromPool(PoolBufferPointer _poolBufferPointer)
{
	if (!_poolBufferPointer.isValid()) {
		return nullptr;
	}
	return m_poolBuffer.data() + _poolBufferPointer.m_offset;
}

void RingBufferPool::removeBufferFromPool(PoolBufferPointer _poolBufferPointer)
{
	if (_poolBufferPointer.isValid()) {
		std::unique_lock<std::mutex> lock(m_mutex);
		--m_liveBuffers;
		if (m_liveBuffers == 0) {
			m_inUseStartOffset = 0;
			m_inUseEndOffset = 0;
		} else {
			m_inUseStartOffset = _poolBufferPointer.m_offset + _poolBufferPointer.m_realSize;
		}
		if (m_waiting) {
			m_condition.notify_one();
		}
	}
}

}
