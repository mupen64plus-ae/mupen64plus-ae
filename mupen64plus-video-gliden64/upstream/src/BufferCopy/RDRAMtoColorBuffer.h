#ifndef RDRAMtoColorBuffer_H
#define RDRAMtoColorBuffer_H

#include <vector>
#include <memory>
#include <Graphics/ObjectHandle.h>
#include <FrameBuffer.h>

struct CachedTexture;
struct FrameBuffer;

class RDRAMtoColorBuffer
{
public:
	void init();
	void destroy();

	void addAddress(u32 _address, u32 _size);
	void onBufferRemoved(const FrameBuffer * _pBuffer);

	void copyFromRDRAM(u32 _address, bool _bCFB);
	void copyFromRDRAM(FrameBuffer * _pBuffer);

	static RDRAMtoColorBuffer & get();

private:
	RDRAMtoColorBuffer();
	RDRAMtoColorBuffer(const RDRAMtoColorBuffer &) = delete;

	struct PendingWrites {
		FrameBuffer * pBuffer = nullptr;
		std::vector<u32> vecAddress;
	};

	void _copyFromRDRAM(FrameBuffer * _pBuffer, const std::vector<u32> * _pVecAddress, u32 _height, bool _fullAlpha);
	void reset();

	class Cleaner
	{
	public:
		Cleaner() : m_pCurrentBuffer(frameBufferList().getCurrent()) {}
		~Cleaner()
		{
			frameBufferList().setCurrent(m_pCurrentBuffer);
		}
	private:
		FrameBuffer * m_pCurrentBuffer;
	};

	CachedTexture * m_pTexture;
	std::vector<PendingWrites> m_pendingWrites;
	std::vector<u8> m_floatTempBuf;
	u8* m_pbuf;
};

#endif // RDRAMtoColorBuffer_H
