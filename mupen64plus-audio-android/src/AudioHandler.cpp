#include "AudioHandler.h"
#include <thread>

void AudioHandler::DebugMessage(int level, const char *message, ...) {
	char msgbuf[1024];
	va_list args;

	if (mDebugCallback == nullptr || mDebugContext == nullptr)
		return;

	va_start(args, message);
	vsprintf(msgbuf, message, args);

	(*mDebugCallback)(mDebugContext, level, msgbuf);

	va_end(args);
}

AudioHandler &AudioHandler::get() {
	static AudioHandler audio;
	return audio;
}

AudioHandler::AudioHandler() :
		mOutStream(nullptr),
		mSoundBufferPool(1024 * 1024 * 50),
		mPlaybackPaused(false),
		mFeedTimes{},
		mGameTimes{},
		mSamplesWaiting(0)
{
	reset();

	mSoundTouch.setSampleRate(mInputFreq);
	mSoundTouch.setChannels(numberOfChannels);
}

void AudioHandler::closeAudio() {
	std::lock_guard<std::mutex> lock(mStreamMutex);
	closeAudioLocked();
}

void AudioHandler::closeAudioLocked() {
	mStreamOpenSuccess = false;
	mSoundBufferPool.abortWait();
	if (mOutStream != nullptr) {
		mOutStream->stop();
		mOutStream->close();
		mOutStream.reset();
	}
	// Stream callbacks are guaranteed to have stopped before resetting or freeing mWorkingBuffer
	mPlaybackPaused = false;
	mResetPending = false;
	mSpeedFactor = 100;
	reset();
	/* Delete working buffer */
	if (mWorkingBuffer != nullptr) {
		delete[] mWorkingBuffer;
		mWorkingBuffer = nullptr;
	}
}

void AudioHandler::createWorkingBuffer() {
	auto workingBufferBytes = (unsigned int) (workingBufferSize * hwSamplesBytes);

	DebugMessage(M64MSG_VERBOSE, "Allocating memory for working audio buffer: %i bytes.",
				 workingBufferBytes);

	mWorkingBuffer = new unsigned char[workingBufferBytes];

	std::memset(mWorkingBuffer, 0, workingBufferBytes);

	mWorkingBufferValidBytes = 0;
}

void AudioHandler::initializeAudio(int _freq) {

	/* Sometimes a bad frequency is requested so ignore it */
	if (_freq < 4000)
		return;

	std::lock_guard<std::mutex> lock(mStreamMutex);

	/* This is important for the sync */
	mInputFreq = _freq;

	if (mSamplingRateSelection == 0) {
		if ((_freq / 1000) <= 11) {
			mOutputFreq = 11025;
		} else if ((_freq / 1000) <= 22) {
			mOutputFreq = 22050;
		} else if ((_freq / 1000) <= 32) {
			mOutputFreq = 32000;
		} else {
			mOutputFreq = 44100;
		}
	} else {
		mOutputFreq = mSamplingRateSelection;
	}

	/* Close everything because InitializeAudio can be called more than once */
	closeAudioLocked();

	oboe::DefaultStreamValues::SampleRate = (int32_t) mOutputFreq;
	oboe::DefaultStreamValues::FramesPerBurst = (int32_t) mHardwareBufferSize;

	oboe::AudioStreamBuilder builder;
	// The builder set methods can be chained for convenience.
	builder.setSharingMode(oboe::SharingMode::Exclusive);
	builder.setPerformanceMode(oboe::PerformanceMode::LowLatency);
	builder.setChannelCount(numberOfChannels);
	builder.setSampleRate(mOutputFreq);
	//builder.setSampleRateConversionQuality(oboe::SampleRateConversionQuality::Fastest);

	if (mForceSles != 0) {
		builder.setAudioApi(oboe::AudioApi::OpenSLES);
	}

#ifdef FP_ENABLED
	builder.setFormat(oboe::AudioFormat::Float);
#else
	builder.setFormat(oboe::AudioFormat::I16);
#endif

	builder.setCallback(this);
	bool openSuccess = (builder.openStream(mOutStream) == oboe::Result::OK) && (mOutStream != nullptr);
	mStreamOpenSuccess = openSuccess;
	if (openSuccess) {

		if (mOutStream->getAudioApi() == oboe::AudioApi::AAudio) {
			mOutputFreq = mOutStream->getSampleRate();
			mHardwareBufferSize = mOutStream->getFramesPerBurst();
		}
		DebugMessage(M64MSG_INFO, "Requesting frequency: %iHz and buffer size %d", mOutputFreq,
					 mOutStream->getFramesPerBurst());
	}

	/* Create working buffer */
	createWorkingBuffer();

	mSoundTouch.setSampleRate(mInputFreq);
	mSoundTouch.setChannels(numberOfChannels);
	mSoundTouch.setSetting(SETTING_USE_QUICKSEEK, 1);
	mSoundTouch.setSetting(SETTING_USE_AA_FILTER, 1);
	double speedFactor = static_cast<double>(mSpeedFactor.load()) / 100.0;
	mSoundTouch.setTempo(speedFactor);
	mSoundTouch.setRate((double) mInputFreq / (double) mOutputFreq);

	reset();
	mResetPending = false;
	mSoundBufferPool.resetAbort();

	if (openSuccess && !mPlaybackPaused.load()) {
		mOutStream->requestStart();
	}
}

void AudioHandler::pushData(const int16_t *_data, int _samples,
							std::chrono::duration<double> timeSinceStart) {
    if (mPlaybackPaused.load()) {
    	return;
    }

	bool streamReady = false;
	{
		std::lock_guard<std::mutex> lock(mStreamMutex);
		streamReady = (mOutStream != nullptr && mOutStream->getState() == oboe::StreamState::Started);
	}

	if (!streamReady) {

		if (mFailedToStartCount++ == 100) {
			mForceSles = 1;
			initializeAudio(mInputFreq);
			DebugMessage(M64MSG_WARNING, "Reinitializing audio");
			mFailedToStartCount = 0;
		}
		return;
	}

	unsigned int numBytes = _samples * numberOfChannels*sizeof(int16_t);

	PoolBufferPointer data = mSoundBufferPool.createPoolBuffer(
			reinterpret_cast<const char *>(_data), numBytes);

	//Add data to the queue
	QueueData theQueueData;
	theQueueData.data = data;
	theQueueData.samples = _samples;
	theQueueData.timeSinceStart = timeSinceStart.count();

	mAudioConsumerQueue.enqueue(theQueueData);
}

void AudioHandler::waitForBufferToClear()
{
	std::unique_lock<std::mutex> lock(mWaitForBufferToClearMutex);

	mWaitForBufferToClearCv.wait(lock, [this]
	{
		if (mPlaybackPaused.load() || !mStreamOpenSuccess.load()) {
			return true;
		}
		int queueSizeMs = static_cast<int>(static_cast<double>(mSamplesWaiting) / mOutputFreq * 1000);
		return queueSizeMs < mTargetBuffersMs + 50;
	}
	);
}

oboe::DataCallbackResult
AudioHandler::onAudioReady(oboe::AudioStream *oboeStream, void *audioData, int32_t numFrames) {

	if (mResetPending.exchange(false)) {
		reset();
	}

	if (mPlaybackPaused.load() || mWorkingBuffer == nullptr) {
		injectSilence(audioData, numFrames);
		return oboe::DataCallbackResult::Continue;
	}

	mPrimingTimeMs += static_cast<int>(static_cast<double>(numFrames) / mOutputFreq * 1000);

	if (mPrimingTimeMs > mTargetBuffersMs){
		mPrimeComplete = true;
	}

	if (mTimeStretchEnabled) {
		if (!audioProviderStretch(audioData, numFrames)) {
			injectSilence(audioData, numFrames);
		}
	} else {
		if (!mPrimeComplete) {
			injectSilence(audioData, numFrames);
		} else if (!audioProviderNoStretch(audioData, numFrames)) {
			injectSilence(audioData, numFrames);
			mPrimeComplete = false;
			mPrimingTimeMs = 0;
		}
	}
	return oboe::DataCallbackResult::Continue;
}

bool AudioHandler::audioProviderStretch(void *outAudioData, int32_t outNumFrames) {

	//Sound queue ran dry, device is running slow
	int ranDry;

	//adjustment used when a device running too slow
	double slowAdjustment;
	double currAdjustment = 1.0;

	//how quickly to return to original speed
	static const double minSlowValue = 0.1;
	static const double maxSlowValue = 10.0;
	static const float maxRateOffset = 0.5;
	static const float defaultSampleLength = 0.008336;

	int queueLength = static_cast<int>(static_cast<float>(mSoundTouch.numSamples())/static_cast<float>(mOutputFreq)*1000);

	int workingBufferValidBytes = 0;
	QueueData currQueueData;

	while (mAudioConsumerQueue.try_dequeue(currQueueData)) {
		auto shortData = reinterpret_cast<const int16_t *>(mSoundBufferPool.getBufferFromPool(
				currQueueData.data));
		if (shortData != nullptr && mWorkingBuffer != nullptr) {
			workingBufferValidBytes = convertBufferToHwBuffer(shortData, currQueueData.samples, mWorkingBuffer,
															  workingBufferValidBytes);
		}
		mSoundBufferPool.removeBufferFromPool(currQueueData.data);

		//Figure out how much to slow down by
		double timeDiff = currQueueData.timeSinceStart - mPrevTime;

		mPrevTime = currQueueData.timeSinceStart;

		// Ignore really big numbers since that can happen because prevTime initializes to zero or negative
		// if the game was paused
		if (timeDiff > 0 && timeDiff < 1.0) {
			mFeedTimes[mFeedTimeIndex] = timeDiff;
			mAverageFeedTimeMs = getAverageTime(mFeedTimes.data(), mFeedTimesSet ? windowSize : (mFeedTimeIndex + 1));

			mGameTimes[mFeedTimeIndex] = static_cast<float>(currQueueData.samples) / static_cast<float>(mInputFreq);
			mAverageGameTimeMs = getAverageTime(mGameTimes.data(),mFeedTimesSet ? windowSize : (mFeedTimeIndex +  1));


			++mFeedTimeIndex;
			if (mFeedTimeIndex >= windowSize) {
				mFeedTimeIndex = 0;

				if (!mFeedTimesSet) {
					mFeedTimesSet = true;
				}
			}
		}
	}

	double bufferMultiplier = static_cast<double>(mOutputFreq) / mInputFreq;
	double currentGameRate = mAverageGameTimeMs / mAverageFeedTimeMs;
	int queueSizeOffset = static_cast<int>(mAverageGameTimeMs - defaultSampleLength);

	if (queueSizeOffset < 0) {
		queueSizeOffset = 0;
	}

	int minQueueSize = static_cast<int>(mTargetBuffersMs * bufferMultiplier) + queueSizeOffset;
	ranDry = queueLength < minQueueSize;

	const int bufferLimit = static_cast<int>(static_cast<double>(maxBufferSizeMs - 20) * bufferMultiplier) + queueSizeOffset;

	int maxQueueSize = static_cast<int> ((mTargetBuffersMs + 60.0 + queueSizeOffset) * bufferMultiplier);

	if (maxQueueSize > bufferLimit) {
		maxQueueSize = bufferLimit;
	}

	bool samplesAdded;

	if (!mPrimeComplete || !mFeedTimesSet) {
		double speedFactor = static_cast<double>(mSpeedFactor) / 100.0;
		mSoundTouch.setTempo(speedFactor);
		if (queueLength < minQueueSize) {
			processAudioSoundTouchNoOutput(workingBufferValidBytes);
		} else {
			processAudioSoundTouch(workingBufferValidBytes, outAudioData, outNumFrames);
		}
		samplesAdded = false;

	} else {

		//Game is running too fast speed up audio
		if ((queueLength > maxQueueSize || mDrainQueue) && !ranDry) {
			mDrainQueue = true;
			currAdjustment = currentGameRate +
							 static_cast<float> (queueLength - minQueueSize) /
							 static_cast<float> (maxQueueSize - minQueueSize) *
							 maxRateOffset;
		}
		//Device can't keep up with the game
		else if (ranDry) {
			mDrainQueue = false;
			currAdjustment = currentGameRate +
							 static_cast<float> (queueLength - minQueueSize) /
							 static_cast<float> (maxQueueSize - minQueueSize) *
							 maxRateOffset;
		//Good case
		} else if (queueLength < maxQueueSize) {
			currAdjustment = currentGameRate;
		}

		// Bounds checking
		currAdjustment = std::max(minSlowValue, currAdjustment);
		currAdjustment = std::min(maxSlowValue, currAdjustment);

		//Adjust tempo in x% increments so it's more steady
		slowAdjustment = currAdjustment;
		static const int increments = 4;
		double temp2 = round((slowAdjustment * 100) / increments);
		temp2 *= increments;
		slowAdjustment = temp2 / 100;

		mSoundTouch.setTempo(slowAdjustment);

		samplesAdded = processAudioSoundTouch(workingBufferValidBytes, outAudioData, outNumFrames);
	}

//	if (!samplesAdded)
/*
	{
	 DebugMessage(M64MSG_ERROR, "hw_length=%d, dry=%d, drain=%d, slow_adj=%f, curr_adj=%f, temp=%f, feed_time=%f, game_time=%f, min_size=%d, max_size=%d, pos=%d",
				  queueLength, ranDry, drainQueue, slowAdjustment, currAdjustment, currentGameRate, mAverageFeedTimeMs, mAverageGameTimeMs, minQueueSize, maxQueueSize, mFeedTimeIndex);
	}
 */

	return samplesAdded;
}

bool AudioHandler::audioProviderNoStretch(void *audioData, int32_t numFrames) {

	QueueData currQueueData;

	while (mAudioConsumerQueue.try_dequeue(currQueueData)) {
		auto shortData = reinterpret_cast<const int16_t *>(mSoundBufferPool.getBufferFromPool(
				currQueueData.data));
		if (shortData != nullptr && mWorkingBuffer != nullptr) {
			mWorkingBufferValidBytes = convertBufferToHwBuffer(shortData, currQueueData.samples, mWorkingBuffer,
															   mWorkingBufferValidBytes);
		}
		mSoundBufferPool.removeBufferFromPool(currQueueData.data);
	}

	if (mSamplingType == 0) {
		return processAudioTrivial(mWorkingBufferValidBytes, audioData, numFrames);
	} else {
		int currentSpeedFactor = mSpeedFactor.load();

		if (mLastNoStretchSpeedFactor != currentSpeedFactor) {
			mLastNoStretchSpeedFactor = currentSpeedFactor;
			mSoundTouch.setTempo(static_cast<double>(currentSpeedFactor) / 100.0);
		}

		return processAudioSoundTouch(mWorkingBufferValidBytes, audioData, numFrames);
	}
}

int AudioHandler::convertBufferToHwBuffer(const int16_t *inputBuffer, unsigned int inputSamples,
										  unsigned char *outputBuffer, int outputBufferStart) {

	if (inputBuffer == nullptr || outputBuffer == nullptr || outputBufferStart < 0) {
		return std::max(0, outputBufferStart);
	}

	static const size_t maxWorkingBufferBytes = static_cast<size_t>(workingBufferSize) * hwSamplesBytes;
	const size_t inputBytes = static_cast<size_t>(inputSamples) * hwSamplesBytes;

	if (static_cast<size_t>(outputBufferStart) + inputBytes <= maxWorkingBufferBytes) {

#ifndef FP_ENABLED
		auto outputBufferType = reinterpret_cast<int16_t*>(outputBuffer);
		int outputStart = outputBufferStart / static_cast<int>(sizeof(int16_t));
		float volume = static_cast<float>(mVolume.load()) / 100.0f;
		for (unsigned int sampleIndex = 0; sampleIndex < inputSamples; ++sampleIndex) {
			unsigned int bufferIndex = sampleIndex * numberOfChannels;
			if (mSwapChannels == 0) {
				// Left channel
				outputBufferType[outputStart + bufferIndex] = static_cast<int16_t>(static_cast<float>(inputBuffer[bufferIndex + 1])*volume);
				// Right channel
				outputBufferType[outputStart + bufferIndex + 1] = static_cast<int16_t>(static_cast<float>(inputBuffer[bufferIndex])*volume);
			} else {
				// Left channel
				outputBufferType[outputStart + bufferIndex] = static_cast<int16_t>(static_cast<float>(inputBuffer[bufferIndex])*volume);
				// Right channel
				outputBufferType[outputStart + bufferIndex + 1] = static_cast<int16_t>(static_cast<float>(inputBuffer[bufferIndex + 1])*volume);
			}
		}
#else
		auto outputBufferType = reinterpret_cast<float*>(outputBuffer);
		int outputStart = outputBufferStart/static_cast<int>(sizeof(float));
		float volume = static_cast<float>(mVolume.load())/100.0f;
		for (unsigned int sampleIndex = 0; sampleIndex < inputSamples; ++sampleIndex) {
			unsigned int bufferIndex = sampleIndex*numberOfChannels;
			if (mSwapChannels == 0) {
				// Left channel
				outputBufferType[outputStart + bufferIndex] = static_cast<float>(inputBuffer[bufferIndex + 1])/32767.0*volume;
				// Right channel
				outputBufferType[outputStart + bufferIndex + 1] = static_cast<float>(inputBuffer[bufferIndex])/32767.0*volume;
			} else {
				// Left channel
				outputBufferType[outputStart + bufferIndex] = static_cast<float>(inputBuffer[bufferIndex])/32767.0*volume;
				// Right channel
				outputBufferType[outputStart + bufferIndex + 1] = static_cast<float>(inputBuffer[bufferIndex + 1])/32767.0*volume;
			}
		}
#endif

		outputBufferStart += static_cast<int>(inputBytes);
	} else
		DebugMessage(M64MSG_WARNING, "convertBufferToHwBuffer(): Audio working buffer overflow.");

	return outputBufferStart;
}

bool AudioHandler::processAudioSoundTouch(int& validBytes, void *outAudioData, int32_t outNumFrames) {

	bool bytesWritten = false;

	if (validBytes != 0 ) {
		mSoundTouch.putSamples(reinterpret_cast<soundtouch::SAMPLETYPE *>(mWorkingBuffer), validBytes / hwSamplesBytes);
	}

	if (mSoundTouch.numSamples() >= outNumFrames) {
		mSoundTouch.receiveSamples(
				reinterpret_cast<soundtouch::SAMPLETYPE *>(outAudioData),
				static_cast<unsigned int>(outNumFrames));
		bytesWritten = true;

		mSamplesWaiting = mSoundTouch.numSamples();

		{
			std::unique_lock<std::mutex> lock(mWaitForBufferToClearMutex);
			mWaitForBufferToClearCv.notify_one();
		}
	}

	validBytes = 0;

	return bytesWritten;
}

void AudioHandler::processAudioSoundTouchNoOutput(int& validBytes)
{
	mSoundTouch.putSamples(reinterpret_cast<soundtouch::SAMPLETYPE *>(mWorkingBuffer), validBytes / hwSamplesBytes);
}

int AudioHandler::resample(const unsigned char *input, int bytesPerSample, int oldsamplerate, unsigned char *output,
		 int output_needed, int newsamplerate) {
	int consumedSamples = 0;

	if (newsamplerate >= oldsamplerate) {
		int sldf = oldsamplerate;
		int const2 = 2 * sldf;
		int dldf = newsamplerate;
		int const1 = const2 - 2 * dldf;
		int criteria = const2 - dldf;
		for (int index = 0; index < output_needed / bytesPerSample; ++index) {
			std::copy_n(input + consumedSamples * bytesPerSample, bytesPerSample,
						output + index * bytesPerSample);
			if (criteria >= 0) {
				++consumedSamples;
				criteria += const1;
			} else criteria += const2;
		}
		return consumedSamples * bytesPerSample; //number of bytes consumed
	}

	// newsamplerate < oldsamplerate, this only happens when mSpeedFactor > 1
	int index;
	for (index = 0; index < output_needed / bytesPerSample; ++index) {
		consumedSamples = index * oldsamplerate / newsamplerate;
		std::copy_n(input + consumedSamples * bytesPerSample, bytesPerSample,
					output + index * bytesPerSample);
	}

	return consumedSamples * bytesPerSample; //number of bytes consumed
}


bool AudioHandler::processAudioTrivial(int& validBytes, void *outAudioData, int32_t outNumFrames) {

	bool dataWritten = false;
	int hardwareBufferBytes = outNumFrames * hwSamplesBytes;
	auto hardwareBuffer = reinterpret_cast<unsigned char*>(outAudioData);

	int newsamplerate = mOutputFreq * 100 / mSpeedFactor;

	if (validBytes >= ((hardwareBufferBytes * mInputFreq) / newsamplerate)) {
		int input_used = resample(mWorkingBuffer, hwSamplesBytes, mInputFreq, hardwareBuffer,
								  hardwareBufferBytes, newsamplerate);

		memmove(mWorkingBuffer, &mWorkingBuffer[input_used], validBytes - input_used);
		validBytes -= input_used;
		dataWritten = true;

		mSamplesWaiting = validBytes / hwSamplesBytes;

		{
			std::unique_lock<std::mutex> lock(mWaitForBufferToClearMutex);
			mWaitForBufferToClearCv.notify_one();
		}
	}

	return dataWritten;
}

double AudioHandler::getAverageTime(const double *feedTimes, int numTimes) {
	double sum = 0;
	for (int index = 0; index < numTimes; ++index) {
		sum += feedTimes[index];
	}

	return sum / (float) numTimes;
}

void AudioHandler::setHardwareBufferSize(int _hardwareBufferSize) {
	mHardwareBufferSize = _hardwareBufferSize;
}

void AudioHandler::setTimeStretchEnabled(int _timeStretchEnabled) {
	mTimeStretchEnabled = _timeStretchEnabled;
}

void AudioHandler::setSamplingType(int _samplingType) {
	mSamplingType = _samplingType;
}

void AudioHandler::setTargetPrimingBuffersMs(int _targetPrimingBuffersMs) {
	mTargetBuffersMs = _targetPrimingBuffersMs;
}

void AudioHandler::setSamplingRateSelection(int _samplingRateSelection) {
	mSamplingRateSelection = _samplingRateSelection;
}

void AudioHandler::setVolume(int _volume) {
	DebugMessage(M64MSG_INFO, "Change volume to %d", _volume);
	mVolume = _volume;
}

void AudioHandler::forceSles(int _forceSles) {
	mForceSles = _forceSles;
}

void AudioHandler::setSpeedFactor(int _speedFactor) {
	mSpeedFactor = _speedFactor;
}

void AudioHandler::setLoggingFunction(void *_context,
									  void (*_debugCallback)(void *, int, const char *)) {
	mDebugContext = _context;
	mDebugCallback = _debugCallback;
}

void AudioHandler::setSwapChannels(bool _swapChannels) {
	mSwapChannels = _swapChannels;
}

void AudioHandler::pausePlayback() {
	std::lock_guard<std::mutex> lock(mStreamMutex);
	if (!mPlaybackPaused.load()) {
		mPlaybackPaused = true;
		mResetPending = true;
		mSoundBufferPool.abortWait();

		if (mOutStream != nullptr && mStreamOpenSuccess.load()) {
			mOutStream->requestStop();
		}

		{
			std::unique_lock<std::mutex> cvLock(mWaitForBufferToClearMutex);
			mWaitForBufferToClearCv.notify_all();
		}
	}
}

void AudioHandler::resumePlayback() {
	std::lock_guard<std::mutex> lock(mStreamMutex);
	if (mPlaybackPaused.load()) {
		mPlaybackPaused = false;
		mSoundBufferPool.resetAbort();

		if (mOutStream != nullptr && mStreamOpenSuccess.load()) {
			mOutStream->requestStart();
		}
	}
}

void AudioHandler::injectSilence (void *audioData, int32_t numFrames)
{
	// If there was no data, fill it with zeroes
	char *data = reinterpret_cast<char *>(audioData);
	for (int frameIndex = 0; frameIndex < numFrames; ++frameIndex) {

		int startIndex = frameIndex * hwSamplesBytes;

		for (int byteIndex = 0; byteIndex < hwSamplesBytes; ++byteIndex) {
			data[startIndex + byteIndex] = 0;
		}
	}
}

void AudioHandler::reset()
{
	mPrimeComplete = false;
	mPrimingTimeMs = 0;
	mWorkingBufferValidBytes = 0;
	mFailedToStartCount = 0;
	mDrainQueue = false;
	mPrevTime = 0.0;
	mLastNoStretchSpeedFactor = mSpeedFactor.load();
	mFeedTimes.fill(0.0);
	mGameTimes.fill(0.0);
	mFeedTimeIndex = 0;
	mFeedTimesSet = false;

	mSoundTouch.clear();

	// Clear all pending buffers
	QueueData currQueueData;
	while (mAudioConsumerQueue.try_dequeue(currQueueData)) {
		mSoundBufferPool.removeBufferFromPool(currQueueData.data);
	}

	mSamplesWaiting = 0;

	{
		std::unique_lock<std::mutex> lock(mWaitForBufferToClearMutex);
		mWaitForBufferToClearCv.notify_one();
	}
}