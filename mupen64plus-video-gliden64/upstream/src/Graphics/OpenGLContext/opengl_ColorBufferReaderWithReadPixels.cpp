#include <Graphics/Context.h>
#include "opengl_ColorBufferReaderWithReadPixels.h"
#include <algorithm>

using namespace graphics;
using namespace opengl;

ColorBufferReaderWithReadPixels::ColorBufferReaderWithReadPixels(CachedTexture *_pTexture)
	: ColorBufferReader(_pTexture)
{

}

const u8 * ColorBufferReaderWithReadPixels::_readPixels(const ReadColorBufferParams& _params, u32& _heightOffset,
	u32& _stride, size_t& _gpuDataSize)
{
	GLenum format = GLenum(_params.colorFormat);
	GLenum type = GLenum(_params.colorType);

	const size_t rowBytes = static_cast<size_t>(_params.width) * _params.colorFormatBytes;
	u32 readHeight = _params.height;
	if (rowBytes != 0) {
		const u32 maxRows = static_cast<u32>(m_pixelData.size() / rowBytes);
		readHeight = std::min(readHeight, maxRows);
	} else {
		readHeight = 0;
	}
	if (readHeight == 0)
		return nullptr;

	// No async pixel buffer copies are supported in this class, this is a last resort fallback
	u8* gpuData = m_pixelData.data();
	glReadPixels(_params.x0, _params.y0, _params.width, readHeight, format, type, gpuData);

	_heightOffset = 0;
	_stride = _params.width;
	_gpuDataSize = static_cast<size_t>(readHeight) * rowBytes;

	return gpuData;
}

void ColorBufferReaderWithReadPixels::cleanUp()
{
}
