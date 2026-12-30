#include "opengl_ObjectPool.h"

namespace opengl {

	CommandBatchPool::CommandBatchPool() :
		m_readyQueue(NUM_BATCHES + 8),
		m_freeQueue(NUM_BATCHES + 8)
	{
		reset();
	}

	void CommandBatchPool::reset()
	{
		CommandBatch* discard = nullptr;
		while (m_readyQueue.try_dequeue(discard)) {}
		while (m_freeQueue.try_dequeue(discard)) {}

		for (auto& batch : m_batches) {
			batch.reset();
			m_freeQueue.enqueue(&batch);
		}
	}

	CommandBatch* CommandBatchPool::acquireFreeBatch()
	{
		CommandBatch* batch = nullptr;
		m_freeQueue.wait_dequeue(batch);
		batch->reset();
		return batch;
	}

	void CommandBatchPool::submitBatch(CommandBatch* _batch)
	{
		m_readyQueue.enqueue(_batch);
	}

	void CommandBatchPool::wakeConsumer()
	{
		m_readyQueue.enqueue(nullptr);
	}

	bool CommandBatchPool::waitReadyBatch(CommandBatch*& _batch, std::chrono::milliseconds _timeout)
	{
		return m_readyQueue.wait_dequeue_timed(_batch, _timeout);
	}

	void CommandBatchPool::releaseBatch(CommandBatch* _batch)
	{
		m_freeQueue.enqueue(_batch);
	}

}
