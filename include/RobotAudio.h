#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

class RobotTranscription;
class TranscriptionUpload;

// One long-lived instance exclusively owns M5.Mic and M5.Speaker.
class RobotAudio
{
public:
  enum class Status
  {
    IDLE,
    RECORDING,
    RECORDED,
    NO_SPEECH,
    PLAYING,
    COMPLETE,
    FAILED,
    MONITORING
  };

  enum class Error
  {
    NONE,
    BUFFER_ALLOCATION,
    MICROPHONE_START,
    RECORD_REQUEST,
    QUEUE_EXHAUSTED,
    MICROPHONE_STOPPED,
    SPEAKER_START,
    PLAY_REQUEST,
    SPEAKER_STOPPED,
    SPEAKER_STALLED,
    MICROPHONE_STALLED
  };

  static constexpr uint32_t kSampleRate = 16000;
  static constexpr size_t kMaxSampleCount = 160000;
  static constexpr size_t kFrameSamples = 320;            // 20 ms at 16 kHz.
  static constexpr size_t kInitialSilenceSamples = 48000; // 3 seconds.
  static constexpr size_t kHangoverSamples = 48000;       // 3000 ms.
  static constexpr size_t kMinimumActivitySamples = 1920; // 120 ms.
  // Mean absolute PCM amplitude for standalone record/replay.
  static constexpr uint32_t kActivityThreshold = 100;
  // Streaming room-noise frames measured 128-253 units on the CoreS3.
  static constexpr uint32_t kStreamingActivityThreshold = 300;

  struct Clip
  {
    const int16_t *samples = nullptr;
    size_t sampleCount = 0;
  };

  static constexpr size_t kStreamFrames = 64;
  static constexpr size_t kStreamBytes = kStreamFrames * kFrameSamples * sizeof(int16_t);
  static constexpr size_t kWakeStreamFrames = 512;
  static_assert((kStreamFrames & (kStreamFrames - 1)) == 0
      && (kWakeStreamFrames & (kWakeStreamFrames - 1)) == 0,
      "Power-of-two frame counts preserve slot offsets across uint32_t rollover");
  enum class StreamStatus
  {
    CAPTURING,
    FINISHED,
    CANCELLED
  };

  // Tap streaming uses 40 KiB. Wake capture reserves up to 320 KiB in PSRAM
  // so it can hold command audio through the gateway preparation deadline.
  bool startStreaming();
  bool startWakeMonitoring();
  // Main task only. The detector sees complete frames before they are released.
  bool pollWakeWord(bool (*detect)(void*, const int16_t*, size_t), void* context);
  // Stage on the same update as a match. Promote after audio.ready and attach
  // through the existing session. The mic and its slot counters keep running.
  bool stageWakeCapture();
  bool promoteWakeCapture();
  uint32_t completedFrameCount() const;
  uint32_t lastCompletedFrameAt() const { return completedFrameAt.load(std::memory_order_relaxed); }
  size_t streamHighWaterFrames() const { return highWaterFrames.load(); }

  static constexpr uint32_t kPlaybackSampleRate = 24000;
  static constexpr size_t kPlaybackBytes = 65536;
  static constexpr size_t kPlaybackBlockSamples = 1024;
  static constexpr size_t kPlaybackPrebufferBytes = 9600; // 200 ms at 24 kHz.
  static constexpr uint32_t kPlaybackStallMs = 5000;

  // Main-task admission, before publishing the request to its one worker.
  // Active capture/playback is rejected before allocation or state mutation.
  // Reserves the reusable playback ring until releasePlaybackProducer().
  // An empty prepared reply permits the same request's startStreaming(); the
  // microphone must finish before update() starts the reply speaker.
  bool prepareQueuedPlayback();
  // Worker-only, single producer: complete signed16 little-endian mono samples.
  // Check capacity BEFORE reading PCM from the socket; writes accept an even
  // prefix only, without blocking. The transport retains any odd sample byte.
  // No producer call may overlap prepare or follow the cleanup acknowledgment.
  size_t playbackWritableBytes() const;
  size_t writePlaybackPcm(const uint8_t* data, size_t bytes);
  bool finishQueuedPlayback();
  // Worker-safe cancellation publication only; the next main update/stop joins
  // hardware. Retains the producer reservation until cleanup acknowledgment.
  void cancelQueuedPlayback();
  bool playbackCancelled() const;
  // Main-task only, AFTER worker/socket cleanup publication guarantees its last
  // access. stop()/fail() join the speaker but cannot grant reuse before this.
  // The RobotAudio instance must outlive its worker, including on destruction.
  void releasePlaybackProducer();
  // Main-task estimate from the oldest queued reply PCM block, in [0, 1].
  float queuedPlaybackAmplitude() const;

  RobotAudio() = default;
  ~RobotAudio();
  RobotAudio(const RobotAudio &) = delete;
  RobotAudio &operator=(const RobotAudio &) = delete;
  RobotAudio(RobotAudio &&) = delete;
  RobotAudio &operator=(RobotAudio &&) = delete;

  // A busy request is rejected without changing the current operation.
  bool startRecording();
  // Only a fully recorded, unused clip can be played.
  bool startPlayback();
  void update(uint32_t now);
  // Cancels either operation, invalidates the clip, and returns to IDLE.
  // A borrowed clip stays intact. A borrowed stream stops its driver immediately
  // but keeps its ring reserved until the transport acknowledges socket cleanup.
  // Prepared playback cancels immediately but retains producer storage until
  // releasePlaybackProducer() acknowledges the worker.
  // M5Unified end() synchronously releases driver ownership and may wait.
  void stop();
  Status status() const { return currentStatus; }
  Error error() const { return currentError; }

private:
  friend class RobotAudioTestAccess;
  friend class RobotTranscription;
  friend class TranscriptionUpload;

  bool borrowStream();
  void releaseStream();
  const int16_t* streamFrame() const;
  void releaseStreamFrame();
  StreamStatus streamStatus() const { return streamPhase.load(std::memory_order_acquire); }
  bool streamDrained() const;
  bool startCapture(bool stream, size_t streamFrames = kStreamFrames);
  int16_t* streamFrameAt(uint32_t frame) const;
  bool hasEmptyReplyReservation() const;
  bool streamCaptureHealthy();
  void processStreaming();

  enum class PlaybackPhase { CANCELLED, ACCEPTING, FINISHED };
  struct PlaybackSlot
  {
    std::atomic<const int16_t*> data{nullptr};
    size_t bytes = 0;
    float amplitude = 0; // Main task only.
    std::atomic<bool> inUse{false};
    std::atomic<bool> released{false};
  };
  static_assert((kPlaybackBytes & (kPlaybackBytes - 1)) == 0,
      "Power-of-two ring preserves offsets across uint32_t counter rollover");
  int16_t* playbackRing = nullptr;
  bool playbackPrepared = false; // Main task only.
  bool playbackProducerBorrowed = false; // Main task only.
  bool queuedSpeakerStarted = false;
  bool playbackBuffering = true;
  std::atomic<PlaybackPhase> playbackPhase{PlaybackPhase::CANCELLED};
  std::atomic<uint32_t> playbackWrittenBytes{0}; // Worker -> main.
  std::atomic<uint32_t> playbackReleasedBytes{0}; // Main -> worker.
  uint32_t playbackQueuedBytes = 0; // Main task only.
  uint32_t nextPlaybackSlot = 0;
  uint32_t nextReleasedSlot = 0;
  PlaybackSlot playbackSlots[2];
  std::atomic<uint32_t> speakerReleaseCount{0};
  uint32_t observedSpeakerReleases = 0;
  uint32_t speakerProgressAt = 0; // Main clock; callbacks may run after update(now).

  static void playbackBufferReleased(void* context, const void* data, uint8_t channel);
  bool beginSpeaker();
  void processQueuedPlayback(uint32_t now);

  int16_t* ring = nullptr;
  size_t allocatedStreamFrames = 0; // Main task only; grows once on wake startup.
  size_t streamCapacityFrames = kStreamFrames; // Fixed while driver or worker owns the ring.
  bool streaming = false;
  bool wakeWordMatched = false; // Main task only; valid until the next poll.
  bool wakeCaptureStaged = false; // Main task only; hold frames before audio.ready.
  bool streamBorrowed = false; // Main-task admission/cleanup only.
  std::atomic<StreamStatus> streamPhase{StreamStatus::CANCELLED};
  std::atomic<uint32_t> completedFrameAt{0};
  std::atomic<uint32_t> completedFrames{0}; // Driver -> main.
  std::atomic<uint32_t> classifiedFrames{0}; // Main -> worker.
  std::atomic<uint32_t> releasedFrames{0}; // Worker -> driver.
  std::atomic<size_t> highWaterFrames{0};
  std::atomic<bool> queueExhausted{false};
  uint32_t nextQueuedFrame = 0; // Driver only after admission.
  uint32_t processedFrames = 0; // Main only.

  // Main-task only. Only the transport may release after worker acknowledgment.
  bool borrowCompletedClip(Clip &clip);
  void releaseCompletedClip();

  static_assert(kMaxSampleCount * sizeof(int16_t) == 320000,
                "The reusable PSRAM clip holds ten seconds of 16-bit mono PCM");
  static_assert(kMaxSampleCount % kFrameSamples == 0, "The cap ends on a frame");

  int16_t *samples = nullptr;
  size_t sampleCount = 0;
  size_t processedSamples = 0;
  size_t activitySamples = 0;
  size_t silentSamples = 0;
  // Capture-task producer, main-task consumer. Samples below this release
  // watermark are immutable until end() joins the capture task.
  std::atomic<size_t> completedSamples{0};
  std::atomic<bool> captureStopping{true};
  std::atomic<bool> captureStarting{false};
  std::atomic<bool> refillFailed{false};
  size_t nextQueuedSample = 0; // Capture-task only after initial admission.
  Status currentStatus = Status::IDLE;
  Error currentError = Error::NONE;
  bool clipBorrowed = false;
  bool drainingPlayback = false;
  uint32_t drainStartedAt = 0;
  uint32_t drainDurationMs = 0;

  static void bufferReleased(void *context, void *data, size_t count);
  void processRecording();
  void releaseHardware();
  bool fail(Error error);
};
