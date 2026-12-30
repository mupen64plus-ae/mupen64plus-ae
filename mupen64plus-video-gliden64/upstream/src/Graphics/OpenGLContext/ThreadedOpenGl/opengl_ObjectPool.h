#pragma once

#include <array>
#include <chrono>
#include "opengl_Command.h"
#include "readerwriterqueue.h"

namespace opengl {

	// Fixed-size pool of flat 64 KB command batches recycled between the single
	// producer (emulation thread) and single consumer (GL render thread).
	class CommandBatchPool
	{
	public:
		static constexpr size_t NUM_BATCHES = 32;

		CommandBatchPool();

		// Must only be called when the consumer thread is stopped/joined.
		void reset();

		// Producer API
		CommandBatch* acquireFreeBatch();
		void submitBatch(CommandBatch* _batch);
		void wakeConsumer();

		// Consumer API
		bool waitReadyBatch(CommandBatch*& _batch, std::chrono::milliseconds _timeout);
		void releaseBatch(CommandBatch* _batch);

	private:
		std::array<CommandBatch, NUM_BATCHES> m_batches;
		moodycamel::BlockingReaderWriterQueue<CommandBatch*> m_readyQueue;
		moodycamel::BlockingReaderWriterQueue<CommandBatch*> m_freeQueue;
	};

}
