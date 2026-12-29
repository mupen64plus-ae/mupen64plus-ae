// Based on https://github.com/chromium/chromium/blob/master/base/android/android_hardware_buffer_compat.h

#include "GraphicBufferWrapper.h"
#include <Graphics/OpenGLContext/GraphicBuffer/PublicApi/android_hardware_buffer_compat.h>
#include "../GLFunctions.h"

#include <dlfcn.h>
#include <sys/system_properties.h>
#include <sstream>

namespace opengl {


GraphicBufferWrapper::GraphicBufferWrapper() {
	m_private = false;
	m_privateGraphicBuffer = nullptr;
	m_publicGraphicBuffer = nullptr;
	m_stride = 0;

	if (!isSupportAvailable()) {
		return;
	}

	if (getApiLevel() <= 23) {
		m_private = true;
		m_privateGraphicBuffer = new GraphicBuffer();
	}
}

GraphicBufferWrapper::~GraphicBufferWrapper() {
	if (m_private) {
		delete m_privateGraphicBuffer;
	}
}

bool GraphicBufferWrapper::isSupportAvailable() {

	int apiLevel = getApiLevel();
	return apiLevel >= 26 || apiLevel <= 23;
}

bool GraphicBufferWrapper::isPublicSupportAvailable() {

	int apiLevel = getApiLevel();
	return apiLevel >= 26;
}

bool GraphicBufferWrapper::allocate(const AHardwareBuffer_Desc *desc) {

	m_stride = 0;
	if (m_private) {
		if (m_privateGraphicBuffer == nullptr)
			return false;
		if (!m_privateGraphicBuffer->reallocate(desc->width, desc->height, desc->format, desc->usage))
			return false;
		m_stride = m_privateGraphicBuffer->getStride();
		return true;
	} else {
		if (AndroidHardwareBufferCompat::GetInstance().Allocate(desc, &m_publicGraphicBuffer) != 0) {
			m_publicGraphicBuffer = nullptr;
			return false;
		}
		AHardwareBuffer_Desc bufferInfo{};
		AndroidHardwareBufferCompat::GetInstance().Describe(m_publicGraphicBuffer, &bufferInfo);
		m_stride = bufferInfo.stride;
		return true;
	}
}

bool GraphicBufferWrapper::lock(uint64_t usage, void **out_virtual_address) {
	return lock(usage, nullptr, out_virtual_address);
}

bool GraphicBufferWrapper::lock(uint64_t usage, const ARect *rect, void **out_virtual_address) {

	if (out_virtual_address == nullptr)
		return false;

	*out_virtual_address = nullptr;
	if (m_private) {
		if (m_privateGraphicBuffer == nullptr)
			return false;
		if (rect != nullptr) {
			return m_privateGraphicBuffer->lock(static_cast<unsigned int>(usage),
				rect->left, rect->top, rect->right - rect->left, rect->bottom - rect->top,
				out_virtual_address) && *out_virtual_address != nullptr;
		}
		return m_privateGraphicBuffer->lock(static_cast<unsigned int>(usage), out_virtual_address)
			&& *out_virtual_address != nullptr;
	} else {
		if (m_publicGraphicBuffer == nullptr)
			return false;
		return AndroidHardwareBufferCompat::GetInstance().Lock(
			m_publicGraphicBuffer, usage, -1, rect, out_virtual_address) == 0
			&& *out_virtual_address != nullptr;
	}
}

void GraphicBufferWrapper::release() {
	if (!m_private && m_publicGraphicBuffer != nullptr) {
		AndroidHardwareBufferCompat::GetInstance().Release(m_publicGraphicBuffer);
		m_publicGraphicBuffer = nullptr;
	}
	m_stride = 0;
}

void GraphicBufferWrapper::unlock() {

	if (m_private) {
		if (m_privateGraphicBuffer != nullptr)
			m_privateGraphicBuffer->unlock();
	} else if (m_publicGraphicBuffer != nullptr) {
		AndroidHardwareBufferCompat::GetInstance().Unlock(m_publicGraphicBuffer, nullptr);
	}

}

EGLClientBuffer GraphicBufferWrapper::getClientBuffer() {
	EGLClientBuffer clientBuffer = nullptr;
	if (m_private) {
		if (m_privateGraphicBuffer != nullptr)
			clientBuffer = (EGLClientBuffer)m_privateGraphicBuffer->getNativeBuffer();
	} else if (m_publicGraphicBuffer != nullptr) {
		clientBuffer = eglGetNativeClientBufferANDROID(m_publicGraphicBuffer);
	}

	return clientBuffer;
}

unsigned GraphicBufferWrapper::getStride() const {
	return m_stride;
}

int GraphicBufferWrapper::getApiLevel()
{
	static bool apiLevelChecked = false;
	static int apiLevel = 0;

	if (!apiLevelChecked)
	{
		char androidApiLevel[PROP_VALUE_MAX] = {};

		int valid = __system_property_get("ro.build.version.sdk", androidApiLevel);

		if (valid > 0) {
			std::stringstream convert(androidApiLevel);
			convert >> apiLevel;
		}
		apiLevelChecked = true;
	}
	return apiLevel;
}

}
