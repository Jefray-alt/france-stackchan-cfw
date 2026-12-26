#include "RobotAudio.h"

#include <M5Unified.h>
#include <esp_heap_caps.h>

#include <algorithm>
#include <cstring>

namespace
{
  constexpr uint8_t kSpeakerVolume = 204; // 80% on M5Unified's 0–255 scale.
  constexpr uint8_t kSpeakerChannelVolume = 255;
  constexpr uint8_t kPlaybackChannel = 0;
  constexpr float kFullAnimationAmplitude = 8192.0f;
  constexpr uint32_t kWakeMicStallMs = 1000;
}

RobotAudio::~RobotAudio()
{
  releaseHardware();
  heap_caps_free(samples);
  heap_caps_free(ring);
  heap_caps_free(playbackRing);
}

bool RobotAudio::startRecording()
{
  return startCapture(false);
}

bool RobotAudio::startStreaming()
{
  return startCapture(true);
}

bool RobotAudio::startWakeMonitoring()
{
  if (playbackProducerBorrowed || !startCapture(true, kWakeStreamFrames))
  {
    return false;
  }
  currentStatus = Status::MONITORING;
  return true;
}

bool RobotAudio::pollWakeWord(bool (*detect)(void*, const int16_t*, size_t), void* context)
{
  wakeWordMatched = false;
  if (currentStatus != Status::MONITORING || !streamCaptureHealthy())
  {
    return false;
  }
  const uint32_t completedAt = lastCompletedFrameAt();
  if (static_cast<uint32_t>(millis() - completedAt) >= kWakeMicStallMs)
  {
    return fail(Error::MICROPHONE_STALLED);
  }

  // Bound inference work per update so the renderer and touch stay responsive.
  constexpr unsigned kFramesPerPoll = 2;
  const uint32_t available = completedFrames.load(std::memory_order_acquire);
  for (unsigned i = 0; i < kFramesPerPoll && processedFrames != available; ++i)
  {
    const auto* frame = streamFrameAt(processedFrames);
    wakeWordMatched = detect(context, frame, kFrameSamples);
    ++processedFrames;
    classifiedFrames.store(processedFrames, std::memory_order_release);
    releasedFrames.store(processedFrames, std::memory_order_release);
    if (wakeWordMatched)
    {
      break;
    }
  }
  return wakeWordMatched;
}

bool RobotAudio::stageWakeCapture()
{
  if (currentStatus != Status::MONITORING || !wakeWordMatched || !streamCaptureHealthy())
  {
    return false;
  }
  wakeWordMatched = false;
  wakeCaptureStaged = true;
  currentStatus = Status::RECORDING;
  return true;
}

bool RobotAudio::promoteWakeCapture()
{
  if (currentStatus != Status::RECORDING || !wakeCaptureStaged
      || !hasEmptyReplyReservation() || !streamCaptureHealthy())
  {
    return false;
  }
  wakeCaptureStaged = false;
  return true;
}

bool RobotAudio::hasEmptyReplyReservation() const
{
  return playbackPrepared && playbackProducerBorrowed
      && playbackPhase.load(std::memory_order_acquire) == PlaybackPhase::ACCEPTING
      && playbackWrittenBytes.load(std::memory_order_acquire) == 0
      && !queuedSpeakerStarted;
}

bool RobotAudio::startCapture(bool stream, size_t streamFrames)
{
  // A request may reserve reply storage before its ready handshake/capture.
  // Only its initial, still-empty streaming capture may enter that reservation.
  const bool preparedCapture = stream && hasEmptyReplyReservation();
  const bool replyBusy = playbackPrepared && currentStatus != Status::COMPLETE
      && currentStatus != Status::FAILED
      && playbackPhase.load(std::memory_order_acquire) != PlaybackPhase::CANCELLED;
  if (clipBorrowed || streamBorrowed || ((playbackProducerBorrowed || replyBusy) && !preparedCapture)
      || currentStatus == Status::RECORDING || currentStatus == Status::PLAYING
      || currentStatus == Status::MONITORING)
  {
    return false;
  }

  if (!preparedCapture)
  {
    stop();
  }

  streaming = stream;
  if (stream && allocatedStreamFrames < streamFrames)
  {
    auto* expanded = static_cast<int16_t*>(heap_caps_malloc(
        streamFrames * kFrameSamples * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!expanded)
    {
      return fail(Error::BUFFER_ALLOCATION);
    }
    heap_caps_free(ring);
    ring = expanded;
    allocatedStreamFrames = streamFrames;
  }
  if (!stream && !samples)
  {
    samples = static_cast<int16_t*>(heap_caps_malloc(
        kMaxSampleCount * sizeof(int16_t), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!samples)
    {
      return fail(Error::BUFFER_ALLOCATION);
    }
  }
  streamCapacityFrames = streamFrames;
  int16_t* buffer = stream ? ring : samples;

  if (!M5.Mic.begin())
  {
    return fail(Error::MICROPHONE_START);
  }

  completedFrames.store(0, std::memory_order_relaxed);
  classifiedFrames.store(0, std::memory_order_relaxed);
  releasedFrames.store(0, std::memory_order_relaxed);
  highWaterFrames.store(2, std::memory_order_relaxed);
  queueExhausted.store(false, std::memory_order_relaxed);
  processedFrames = 0;
  nextQueuedFrame = 2;
  streamPhase.store(StreamStatus::CAPTURING, std::memory_order_release);
  completedSamples.store(0, std::memory_order_relaxed);
  processedSamples = activitySamples = silentSamples = 0;
  refillFailed.store(false, std::memory_order_relaxed);
  nextQueuedSample = 2 * kFrameSamples;
  captureStarting.store(true, std::memory_order_release);
  captureStopping.store(false, std::memory_order_release);
  completedFrameAt.store(millis(), std::memory_order_relaxed);
  M5.Mic.setBufferReleaseCallback(this, bufferReleased);
  // Maintain two requests: the next one is already queued when a frame ends.
  // If startup is preempted for a whole frame, fail rather than accept a gap.
  const bool admitted = M5.Mic.record(buffer, kFrameSamples, kSampleRate, false)
      && M5.Mic.record(buffer + kFrameSamples, kFrameSamples, kSampleRate, false);
  captureStarting.store(false, std::memory_order_release);
  if (!admitted || refillFailed.load(std::memory_order_acquire))
  {
    return fail(Error::RECORD_REQUEST);
  }

  currentStatus = Status::RECORDING;
  return true;
}

int16_t* RobotAudio::streamFrameAt(uint32_t frame) const
{
  return ring + (frame & (streamCapacityFrames - 1)) * kFrameSamples;
}

void RobotAudio::bufferReleased(void* context, void* data, size_t count)
{
  auto& audio = *static_cast<RobotAudio*>(context);
  if (audio.captureStopping.load(std::memory_order_acquire))
  {
    return;
  }

  if (audio.streaming)
  {
    const uint32_t completed = audio.completedFrames.load(std::memory_order_relaxed);
    if (data != audio.streamFrameAt(completed)
        || count != kFrameSamples || audio.captureStarting.load(std::memory_order_acquire))
    {
      audio.refillFailed.store(true, std::memory_order_release);
      return;
    }
    audio.completedFrameAt.store(millis(), std::memory_order_relaxed);
    audio.completedFrames.store(completed + 1, std::memory_order_release);
    const uint32_t occupied = audio.nextQueuedFrame
        - audio.releasedFrames.load(std::memory_order_acquire);
    if (occupied >= audio.streamCapacityFrames)
    {
      audio.queueExhausted.store(true, std::memory_order_release);
      return;
    }
    if (!M5.Mic.record(audio.streamFrameAt(audio.nextQueuedFrame),
            kFrameSamples, kSampleRate, false))
    {
      if (!audio.captureStopping.load(std::memory_order_acquire))
      {
        audio.refillFailed.store(true, std::memory_order_release);
      }
      return;
    }
    ++audio.nextQueuedFrame;
    if (occupied + 1 > audio.highWaterFrames.load(std::memory_order_relaxed))
    {
      audio.highWaterFrames.store(occupied + 1, std::memory_order_relaxed);
    }
    return;
  }

  const size_t completed = audio.completedSamples.load(std::memory_order_relaxed);
  if (data != audio.samples + completed || count != kFrameSamples
      || completed + count > kMaxSampleCount
      || audio.captureStarting.load(std::memory_order_acquire))
  {
    audio.refillFailed.store(true, std::memory_order_release);
    return;
  }
  audio.completedSamples.store(completed + count, std::memory_order_release);

  // No energy calculation, allocation, end(), or controller work here.
  if (audio.nextQueuedSample < kMaxSampleCount)
  {
    if (!M5.Mic.record(audio.samples + audio.nextQueuedSample,
            kFrameSamples, kSampleRate, false))
    {
      if (!audio.captureStopping.load(std::memory_order_acquire))
      {
        audio.refillFailed.store(true, std::memory_order_release);
      }
      return;
    }
    audio.nextQueuedSample += kFrameSamples;
  }
}

void RobotAudio::processRecording()
{
  if (!M5.Mic.isRunning())
  {
    fail(Error::MICROPHONE_STOPPED);
    return;
  }
  if (refillFailed.load(std::memory_order_acquire))
  {
    fail(Error::RECORD_REQUEST);
    return;
  }

  // isRecording() can drop before the buffer-release callback. Only consume
  // its published watermark; never infer completion from queue emptiness.
  const size_t available = completedSamples.load(std::memory_order_acquire);
  while (processedSamples < available)
  {
    uint32_t energy = 0;
    for (size_t i = processedSamples; i < processedSamples + kFrameSamples; ++i)
    {
      const int32_t value = samples[i];
      energy += value < 0 ? -value : value;
    }
    processedSamples += kFrameSamples;
    if (energy >= kActivityThreshold * kFrameSamples)
    {
      activitySamples += kFrameSamples;
      silentSamples = 0;
    }
    else
    {
      silentSamples += kFrameSamples;
    }

    const bool initialSilence = activitySamples == 0
        && processedSamples >= kInitialSilenceSamples;
    const bool hangover = activitySamples != 0 && silentSamples >= kHangoverSamples;
    if (initialSilence || hangover || processedSamples == kMaxSampleCount)
    {
      // Drop any queued/finished tail after this frame. end() joins the task
      // before either the transport or speaker may borrow the retained range.
      captureStopping.store(true, std::memory_order_release);
      M5.Mic.end();
      M5.Mic.setBufferReleaseCallback(nullptr, nullptr);
      if (refillFailed.load(std::memory_order_acquire))
      {
        fail(Error::RECORD_REQUEST);
        return;
      }
      sampleCount = processedSamples;
      currentStatus = activitySamples >= kMinimumActivitySamples
          ? Status::RECORDED : Status::NO_SPEECH;
      return;
    }
  }
}

bool RobotAudio::startPlayback()
{
  if (clipBorrowed || streamBorrowed || playbackPrepared || streaming || currentStatus != Status::RECORDED)
  {
    return false;
  }

  if (!beginSpeaker())
  {
    return false;
  }

  if (!M5.Speaker.playRaw(
          samples, sampleCount, kSampleRate, false, 1, kPlaybackChannel, false))
  {
    return fail(Error::PLAY_REQUEST);
  }

  drainingPlayback = false;
  currentStatus = Status::PLAYING;
  return true;
}

bool RobotAudio::beginSpeaker()
{
  // The capture task must release all buffers before the speaker takes I2S.
  M5.Mic.end();
  const auto config = M5.Speaker.config();
  if (config.sample_rate == 0)
  {
    return fail(Error::SPEAKER_START);
  }

  // Release callbacks precede audible completion. Allow the configured DMA
  // capacity plus one mixer block to drain, conservatively in both I2S modes.
  const uint64_t tailSamples =
      (static_cast<uint64_t>(config.dma_buf_count) + 1) * config.dma_buf_len * 2;
  drainDurationMs = (tailSamples * 1000 + config.sample_rate - 1) / config.sample_rate;
  M5.Speaker.setVolume(kSpeakerVolume);
  M5.Speaker.setAllChannelVolume(kSpeakerChannelVolume);
  M5.Speaker.setChannelVolume(kPlaybackChannel, kSpeakerChannelVolume);
  if (!M5.Speaker.begin())
  {
    return fail(Error::SPEAKER_START);
  }
  return true;
}

void RobotAudio::update(uint32_t now)
{
  if (playbackPrepared && currentStatus != Status::FAILED && playbackCancelled())
  {
    stop(); // The worker only publishes cancellation; hardware joins here.
    return;
  }
  if (currentStatus == Status::RECORDING)
  {
    if (wakeCaptureStaged)
    {
      streamCaptureHealthy();
    }
    else if (streaming)
    {
      processStreaming();
    }
    else
    {
      processRecording();
    }
  }
  else if (playbackPrepared && currentStatus != Status::FAILED && currentStatus != Status::COMPLETE
      && playbackPhase.load(std::memory_order_acquire) != PlaybackPhase::CANCELLED)
  {
    processQueuedPlayback(now);
  }
  else if (currentStatus == Status::PLAYING)
  {
    if (!M5.Speaker.isRunning())
    {
      fail(Error::SPEAKER_STOPPED);
    }
    else if (M5.Speaker.isPlaying(kPlaybackChannel) == 0)
    {
      if (!drainingPlayback)
      {
        drainingPlayback = true;
        drainStartedAt = now;
      }
      else if (static_cast<uint32_t>(now - drainStartedAt) >= drainDurationMs)
      {
        // end() joins the playback task before a future recording can write.
        M5.Speaker.end();
        currentStatus = Status::COMPLETE;
      }
    }
  }
}

void RobotAudio::stop()
{
  if (clipBorrowed)
  {
    return;
  }

  releaseHardware();
  playbackPrepared = false;
  if (streamBorrowed || playbackProducerBorrowed)
  {
    currentStatus = Status::IDLE;
    return; // A worker still owns ring storage; admission stays busy.
  }
  currentStatus = Status::IDLE;
  currentError = Error::NONE;
  drainingPlayback = false;
  sampleCount = 0;
}

void RobotAudio::releaseHardware()
{
  // Do not use Speaker.stop(): it only queues a marker and does not join.
  // Keep samples alive and unchanged until both end() calls return.
  playbackPhase.store(PlaybackPhase::CANCELLED, std::memory_order_release);
  streamPhase.store(StreamStatus::CANCELLED, std::memory_order_release);
  wakeWordMatched = false;
  wakeCaptureStaged = false;
  captureStopping.store(true, std::memory_order_release);
  M5.Mic.end();
  M5.Mic.setBufferReleaseCallback(nullptr, nullptr);
  M5.Speaker.end();
  M5.Speaker.setBufferReleaseCallback(nullptr, nullptr);
  queuedSpeakerStarted = false;
  for (auto& slot : playbackSlots)
  {
    slot.inUse.store(false, std::memory_order_relaxed);
  }
}

bool RobotAudio::fail(Error error)
{
  releaseHardware();
  sampleCount = 0;
  currentError = error;
  currentStatus = Status::FAILED;
  drainingPlayback = false;
  return false;
}

bool RobotAudio::borrowCompletedClip(Clip& clip)
{
  if (clipBorrowed || streaming || currentStatus != Status::RECORDED)
  {
    return false;
  }

  clipBorrowed = true;
  clip.samples = samples;
  clip.sampleCount = sampleCount;
  return true;
}

void RobotAudio::releaseCompletedClip()
{
  clipBorrowed = false;
}

uint32_t RobotAudio::completedFrameCount() const
{
  return streaming ? completedFrames.load(std::memory_order_acquire)
      : completedSamples.load(std::memory_order_acquire) / kFrameSamples;
}

bool RobotAudio::borrowStream()
{
  if (!streaming || streamBorrowed || wakeCaptureStaged || currentStatus != Status::RECORDING)
  {
    return false;
  }
  streamBorrowed = true;
  return true;
}

void RobotAudio::releaseStream()
{
  streamBorrowed = false;
}

const int16_t* RobotAudio::streamFrame() const
{
  const uint32_t released = releasedFrames.load(std::memory_order_relaxed);
  if (released == classifiedFrames.load(std::memory_order_acquire))
  {
    return nullptr;
  }
  return streamFrameAt(released);
}

void RobotAudio::releaseStreamFrame()
{
  releasedFrames.fetch_add(1, std::memory_order_release);
}

bool RobotAudio::streamDrained() const
{
  return releasedFrames.load(std::memory_order_relaxed)
      == classifiedFrames.load(std::memory_order_acquire);
}

bool RobotAudio::streamCaptureHealthy()
{
  if (!M5.Mic.isRunning())
  {
    return fail(Error::MICROPHONE_STOPPED);
  }
  if (queueExhausted.load(std::memory_order_acquire))
  {
    return fail(Error::QUEUE_EXHAUSTED);
  }
  if (refillFailed.load(std::memory_order_acquire))
  {
    return fail(Error::RECORD_REQUEST);
  }
  return true;
}

void RobotAudio::processStreaming()
{
  if (!streamCaptureHealthy())
  {
    return;
  }

  const uint32_t available = completedFrames.load(std::memory_order_acquire);
  while (processedFrames != available)
  {
    const int16_t* frame = streamFrameAt(processedFrames);
    uint32_t energy = 0;
    for (size_t i = 0; i < kFrameSamples; ++i)
    {
      const int32_t value = frame[i];
      energy += value < 0 ? -value : value;
    }
    ++processedFrames;
    // Only the initial quiet window needs the cumulative sample count.
    if (processedSamples < kInitialSilenceSamples)
    {
      processedSamples += kFrameSamples;
    }
    if (energy >= kStreamingActivityThreshold * kFrameSamples)
    {
      if (activitySamples < kMinimumActivitySamples)
      {
        activitySamples += kFrameSamples;
      }
      silentSamples = 0;
    }
    else
    {
      silentSamples += kFrameSamples;
    }
    // The classifier has finished reading before the worker can see this slot.
    classifiedFrames.store(processedFrames, std::memory_order_release);
    const bool initialSilence = activitySamples == 0 && processedSamples >= kInitialSilenceSamples;
    const bool hangover = activitySamples != 0 && silentSamples >= kHangoverSamples;
    if (initialSilence || hangover)
    {
      captureStopping.store(true, std::memory_order_release);
      M5.Mic.end(); // Join before publishing a valid, immutable final boundary.
      M5.Mic.setBufferReleaseCallback(nullptr, nullptr);
      if (queueExhausted.load(std::memory_order_acquire)
          || refillFailed.load(std::memory_order_acquire))
      {
        fail(queueExhausted.load() ? Error::QUEUE_EXHAUSTED : Error::RECORD_REQUEST);
        return;
      }
      const bool valid = activitySamples >= kMinimumActivitySamples;
      currentStatus = valid ? Status::RECORDED : Status::NO_SPEECH;
      streamPhase.store(valid ? StreamStatus::FINISHED : StreamStatus::CANCELLED,
          std::memory_order_release);
      return;
    }
  }
}

bool RobotAudio::prepareQueuedPlayback()
{
  if (clipBorrowed || streamBorrowed || playbackProducerBorrowed
      || (currentStatus == Status::RECORDING && !wakeCaptureStaged)
      || currentStatus == Status::PLAYING || currentStatus == Status::MONITORING
      || (playbackPrepared && currentStatus != Status::COMPLETE && currentStatus != Status::FAILED
          && playbackPhase.load(std::memory_order_acquire) != PlaybackPhase::CANCELLED))
  {
    return false;
  }
  if (!playbackRing)
  {
    playbackRing = static_cast<int16_t*>(heap_caps_malloc(
        kPlaybackBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (!playbackRing)
    {
      return fail(Error::BUFFER_ALLOCATION);
    }
  }

  playbackWrittenBytes.store(0, std::memory_order_relaxed);
  playbackReleasedBytes.store(0, std::memory_order_relaxed);
  playbackQueuedBytes = 0;
  nextPlaybackSlot = nextReleasedSlot = 0;
  speakerReleaseCount.store(0, std::memory_order_relaxed);
  observedSpeakerReleases = 0;
  for (auto& slot : playbackSlots)
  {
    slot.inUse.store(false, std::memory_order_relaxed);
    slot.released.store(false, std::memory_order_relaxed);
  }
  queuedSpeakerStarted = false;
  drainingPlayback = false;
  playbackBuffering = true;
  playbackPrepared = true;
  playbackProducerBorrowed = true;
  if (currentStatus == Status::COMPLETE || currentStatus == Status::FAILED)
  {
    currentStatus = Status::IDLE;
  }
  currentError = Error::NONE;
  playbackPhase.store(PlaybackPhase::ACCEPTING, std::memory_order_release);
  return true;
}

size_t RobotAudio::playbackWritableBytes() const
{
  if (playbackPhase.load(std::memory_order_acquire) != PlaybackPhase::ACCEPTING)
  {
    return 0;
  }
  const uint32_t written = playbackWrittenBytes.load(std::memory_order_relaxed);
  const uint32_t released = playbackReleasedBytes.load(std::memory_order_acquire);
  return kPlaybackBytes - static_cast<uint32_t>(written - released);
}

size_t RobotAudio::writePlaybackPcm(const uint8_t* data, size_t bytes)
{
  const size_t accepted = std::min(bytes, playbackWritableBytes()) & ~size_t(1);
  if (!data || accepted == 0)
  {
    return 0;
  }
  const uint32_t written = playbackWrittenBytes.load(std::memory_order_relaxed);
  const size_t offset = written & (kPlaybackBytes - 1);
  const size_t first = std::min(accepted, kPlaybackBytes - offset);
  auto* destination = reinterpret_cast<uint8_t*>(playbackRing);
  std::memcpy(destination + offset, data, first);
  std::memcpy(destination, data + first, accepted - first);
  // Cancellation may overlap the copy, but cannot reinitialize/free the ring
  // until this worker acknowledges cleanup. Do not publish that cancelled PCM.
  if (playbackCancelled())
  {
    return 0;
  }
  playbackWrittenBytes.store(written + accepted, std::memory_order_release);
  return accepted;
}

bool RobotAudio::finishQueuedPlayback()
{
  auto expected = PlaybackPhase::ACCEPTING;
  return playbackPhase.compare_exchange_strong(expected, PlaybackPhase::FINISHED,
      std::memory_order_release, std::memory_order_relaxed);
}

void RobotAudio::cancelQueuedPlayback()
{
  playbackPhase.store(PlaybackPhase::CANCELLED, std::memory_order_release);
}

bool RobotAudio::playbackCancelled() const
{
  return playbackPhase.load(std::memory_order_acquire) == PlaybackPhase::CANCELLED;
}

void RobotAudio::releasePlaybackProducer()
{
  playbackProducerBorrowed = false;
}

float RobotAudio::queuedPlaybackAmplitude() const
{
  if (currentStatus != Status::PLAYING || !playbackPrepared || nextReleasedSlot == nextPlaybackSlot)
  {
    return 0;
  }
  return playbackSlots[nextReleasedSlot % 2].amplitude;
}

void RobotAudio::playbackBufferReleased(void* context, const void* data, uint8_t channel)
{
  if (channel != kPlaybackChannel)
  {
    return;
  }
  auto& audio = *static_cast<RobotAudio*>(context);
  for (auto& slot : audio.playbackSlots)
  {
    if (slot.inUse.load(std::memory_order_acquire) && slot.data.load(std::memory_order_relaxed) == data)
    {
      audio.speakerReleaseCount.fetch_add(1, std::memory_order_release);
      // Last access to this slot: main may retire it immediately after acquire.
      slot.released.store(true, std::memory_order_release);
      return;
    }
  }
}

void RobotAudio::processQueuedPlayback(uint32_t now)
{
  // Each slot remains immutable until its own callback, even when isPlaying()
  // has dropped. Out-of-order callbacks cannot release preceding ring bytes.
  for (unsigned i = 0; i < 2 && nextReleasedSlot != nextPlaybackSlot; ++i)
  {
    auto& slot = playbackSlots[nextReleasedSlot % 2];
    if (!slot.released.load(std::memory_order_acquire))
    {
      break;
    }
    const uint32_t released = playbackReleasedBytes.load(std::memory_order_relaxed);
    playbackReleasedBytes.store(released + slot.bytes, std::memory_order_release);
    slot.inUse.store(false, std::memory_order_relaxed);
    ++nextReleasedSlot;
  }

  if (queuedSpeakerStarted && !M5.Speaker.isRunning())
  {
    fail(Error::SPEAKER_STOPPED);
    return;
  }
  const uint32_t releases = speakerReleaseCount.load(std::memory_order_acquire);
  if (releases != observedSpeakerReleases)
  {
    observedSpeakerReleases = releases;
    // Use the main clock when observing callback progress: a callback may have
    // run at a newer millis() than the update(now) snapshot, even at rollover.
    speakerProgressAt = now;
  }
  if (nextReleasedSlot != nextPlaybackSlot
      && static_cast<uint32_t>(now - speakerProgressAt) >= kPlaybackStallMs)
  {
    fail(Error::SPEAKER_STALLED);
    return;
  }

  const bool finished = playbackPhase.load(std::memory_order_acquire) == PlaybackPhase::FINISHED;
  const uint32_t written = playbackWrittenBytes.load(std::memory_order_acquire);
  uint32_t available = written - playbackQueuedBytes;
  if (finished && available == 0 && nextReleasedSlot == nextPlaybackSlot)
  {
    if (!queuedSpeakerStarted)
    {
      fail(Error::PLAY_REQUEST); // An empty reply is not successful playback.
    }
    else if (!drainingPlayback)
    {
      drainingPlayback = true;
      drainStartedAt = now;
    }
    else if (static_cast<uint32_t>(now - drainStartedAt) >= drainDurationMs)
    {
      M5.Speaker.end(); // Join before clearing callback or granting future reuse.
      M5.Speaker.setBufferReleaseCallback(nullptr, nullptr);
      queuedSpeakerStarted = false;
      currentStatus = Status::COMPLETE;
    }
    return;
  }

  if (nextReleasedSlot == nextPlaybackSlot && !finished && available < kPlaybackPrebufferBytes)
  {
    playbackBuffering = true;
  }
  if (playbackBuffering)
  {
    if (available < kPlaybackPrebufferBytes && !finished)
    {
      return;
    }
    playbackBuffering = false;
  }
  if (!queuedSpeakerStarted)
  {
    if (!beginSpeaker())
    {
      return;
    }
    M5.Speaker.setBufferReleaseCallback(this, playbackBufferReleased);
    queuedSpeakerStarted = true;
  }

  // The main task is the only speaker producer. Checking both driver slots and
  // our callback-owned slots prevents playRaw() from waiting for queue room.
  // At most two fixed blocks per update keeps face/touch work cooperative.
  for (unsigned i = 0; i < 2 && available != 0; ++i)
  {
    if (nextPlaybackSlot - nextReleasedSlot == 2 || M5.Speaker.isPlaying(kPlaybackChannel) >= 2)
    {
      break;
    }
    const size_t offset = playbackQueuedBytes & (kPlaybackBytes - 1);
    const size_t bytes = std::min<size_t>(available,
        std::min(kPlaybackBlockSamples * sizeof(int16_t), kPlaybackBytes - offset));
    if (bytes < kPlaybackBlockSamples * sizeof(int16_t) && !finished)
    {
      break;
    }
    auto& slot = playbackSlots[nextPlaybackSlot % 2];
    const size_t count = bytes / sizeof(int16_t);
    const int16_t* block = playbackRing + offset / sizeof(int16_t);
    // The producer cannot reuse these samples until the speaker releases the slot.
    uint32_t energy = 0;
    for (size_t sample = 0; sample < count; ++sample)
    {
      const int32_t value = block[sample];
      energy += value < 0 ? -value : value;
    }
    slot.amplitude = std::min(1.0f, energy / (count * kFullAnimationAmplitude));
    slot.data.store(block, std::memory_order_relaxed);
    slot.bytes = bytes;
    slot.released.store(false, std::memory_order_relaxed);
    slot.inUse.store(true, std::memory_order_release);
    if (nextPlaybackSlot == nextReleasedSlot)
    {
      speakerProgressAt = now;
    }
    ++nextPlaybackSlot;
    playbackQueuedBytes += bytes;
    available -= bytes;
    if (!M5.Speaker.playRaw(block, count, kPlaybackSampleRate, false, 1, kPlaybackChannel, false))
    {
      fail(Error::PLAY_REQUEST);
      return;
    }
    drainingPlayback = false;
    currentStatus = Status::PLAYING;
  }
}
