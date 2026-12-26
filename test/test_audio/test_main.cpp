#include <unity.h>
#include <M5Unified.h>
#include <esp_heap_caps.h>
#include "RobotAudio.h"

// Exercise the same private borrow/release boundary as the real transport.
class RobotAudioTestAccess
{
public:
  static bool borrow(RobotAudio& audio, RobotAudio::Clip& clip)
  {
    return audio.borrowCompletedClip(clip);
  }
  static void release(RobotAudio& audio) { audio.releaseCompletedClip(); }
  static bool borrowStream(RobotAudio& audio) { return audio.borrowStream(); }
  static void releaseStream(RobotAudio& audio) { audio.releaseStream(); }
  static const int16_t* streamFrame(const RobotAudio& audio) { return audio.streamFrame(); }
  static void releaseFrame(RobotAudio& audio) { audio.releaseStreamFrame(); }
  static void drainStream(RobotAudio& audio)
  {
    while (audio.streamFrame()) audio.releaseStreamFrame();
  }
};

void setUp()
{
  M5 = FakeM5{};
  fakeMillis() = 0;
  fakeHeap() = FakeHeap{};
}
void tearDown() {}

void frames(RobotAudio& audio, unsigned count, int16_t amplitude)
{
  for (unsigned i = 0; i < count; i++)
  {
    TEST_ASSERT_FALSE(M5.Mic.queued.empty());
    TEST_ASSERT_EQUAL_UINT(320, M5.Mic.queued.front().count);
    M5.Mic.release(amplitude);
    audio.update(i * 20); // Capture windows must depend on samples, not now.
  }
}

void assertStatus(RobotAudio& audio, RobotAudio::Status expected)
{
  TEST_ASSERT_EQUAL_INT(static_cast<int>(expected), static_cast<int>(audio.status()));
}

void test_capture_queues_continuously_and_keeps_speech_after_two_seconds()
{
  RobotAudio audio;
  TEST_ASSERT_TRUE(audio.startRecording());
  TEST_ASSERT_EQUAL_UINT(2, M5.Mic.queued.size());
  frames(audio, 150, 1000); // Three seconds of speech, all retained.
  assertStatus(audio, RobotAudio::Status::RECORDING);
  frames(audio, 149, 0); // 2.98 seconds of silence keeps capture open.
  assertStatus(audio, RobotAudio::Status::RECORDING);
  frames(audio, 1, 0); // The 3.00-second boundary ends capture.
  assertStatus(audio, RobotAudio::Status::RECORDED);
  TEST_ASSERT_FALSE(M5.Mic.running);
  RobotAudio::Clip clip;
  TEST_ASSERT_TRUE(RobotAudioTestAccess::borrow(audio, clip));
  TEST_ASSERT_EQUAL_UINT(96000, clip.sampleCount);
  TEST_ASSERT_EQUAL_INT16(1000, clip.samples[47999]);
  TEST_ASSERT_EQUAL_INT16(0, clip.samples[48000]);
  TEST_ASSERT_EQUAL_INT16(0, clip.samples[96000 - 1]);
  RobotAudioTestAccess::release(audio);
}

void test_short_pause_resets_hangover_and_minimum_activity_is_cumulative()
{
  RobotAudio audio;
  TEST_ASSERT_TRUE(audio.startRecording());
  frames(audio, 3, 1000);
  frames(audio, 100, 0); // A 2-second pause; the next activity resets the pause.
  frames(audio, 3, -1000); // Six active frames = 120 ms.
  frames(audio, 149, 0);
  assertStatus(audio, RobotAudio::Status::RECORDING);
  frames(audio, 1, 0);
  assertStatus(audio, RobotAudio::Status::RECORDED);
  RobotAudio::Clip clip;
  TEST_ASSERT_TRUE(RobotAudioTestAccess::borrow(audio, clip));
  TEST_ASSERT_EQUAL_UINT(256 * 320, clip.sampleCount);
  RobotAudioTestAccess::release(audio);
  TEST_ASSERT_TRUE(audio.startPlayback());
  TEST_ASSERT_EQUAL_UINT(256 * 320, M5.Speaker.playedSamples);
}

void test_continuous_activity_hits_exact_cap_and_borrow_blocks_reuse()
{
  RobotAudio audio;
  TEST_ASSERT_TRUE(audio.startRecording());
  frames(audio, 499, 1000);
  assertStatus(audio, RobotAudio::Status::RECORDING);
  frames(audio, 1, 1000);
  assertStatus(audio, RobotAudio::Status::RECORDED);
  TEST_ASSERT_TRUE(M5.Mic.queued.empty());
  RobotAudio::Clip clip;
  TEST_ASSERT_TRUE(RobotAudioTestAccess::borrow(audio, clip));
  TEST_ASSERT_EQUAL_UINT(160000, clip.sampleCount);
  TEST_ASSERT_FALSE(audio.startRecording());
  TEST_ASSERT_FALSE(audio.startPlayback());
  audio.stop();
  assertStatus(audio, RobotAudio::Status::RECORDED);
  RobotAudio::Clip other;
  TEST_ASSERT_FALSE(RobotAudioTestAccess::borrow(audio, other));
  TEST_ASSERT_EQUAL_INT16(1000, clip.samples[159999]);
  RobotAudioTestAccess::release(audio);
  TEST_ASSERT_TRUE(audio.startRecording());
  TEST_ASSERT_EQUAL_UINT(1, fakeHeap().allocations);
  TEST_ASSERT_EQUAL_UINT(320000, fakeHeap().bytes);
  TEST_ASSERT_EQUAL_UINT(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, fakeHeap().capabilities);

  frames(audio, 149, 0); // Late onset leaves little room before the ten-second cap.
  frames(audio, 202, 100);
  frames(audio, 148, 0); // 9.98 seconds total, 2.96 seconds quiet.
  assertStatus(audio, RobotAudio::Status::RECORDING);
  frames(audio, 1, 0); // The ten-second cap wins at 2.98 seconds quiet.
  assertStatus(audio, RobotAudio::Status::RECORDED);
  TEST_ASSERT_TRUE(RobotAudioTestAccess::borrow(audio, clip));
  TEST_ASSERT_EQUAL_UINT(160000, clip.sampleCount);
  TEST_ASSERT_EQUAL_INT16(100, clip.samples[149 * 320]);
  TEST_ASSERT_EQUAL_INT16(0, clip.samples[159999]);
  RobotAudioTestAccess::release(audio);
}

void test_refill_failure_is_capture_error_and_retry_works()
{
  RobotAudio audio;
  TEST_ASSERT_TRUE(audio.startRecording());
  M5.Mic.failRecord = true;
  M5.Mic.release(1000);
  audio.update(20);
  assertStatus(audio, RobotAudio::Status::FAILED);
  TEST_ASSERT_FALSE(M5.Mic.running);
  RobotAudio::Clip clip;
  TEST_ASSERT_FALSE(RobotAudioTestAccess::borrow(audio, clip));
  M5.Mic.failRecord = false;
  TEST_ASSERT_TRUE(audio.startRecording());
  frames(audio, 500, 1000);
  assertStatus(audio, RobotAudio::Status::RECORDED);
}

void test_initial_silence_boundary_late_onset_and_quiet_noise()
{
  RobotAudio audio;
  TEST_ASSERT_TRUE(audio.startRecording());
  frames(audio, 149, 99); // Below the initial energy threshold.
  assertStatus(audio, RobotAudio::Status::RECORDING);
  frames(audio, 1, 99);
  assertStatus(audio, RobotAudio::Status::NO_SPEECH);
  RobotAudio::Clip clip;
  TEST_ASSERT_FALSE(RobotAudioTestAccess::borrow(audio, clip));
  TEST_ASSERT_FALSE(audio.startPlayback());

  TEST_ASSERT_TRUE(audio.startRecording());
  frames(audio, 149, 0);
  frames(audio, 6, 100); // Onset on the last allowed frame, exactly 120 ms.
  frames(audio, 149, 0);
  assertStatus(audio, RobotAudio::Status::RECORDING);
  frames(audio, 1, 0);
  assertStatus(audio, RobotAudio::Status::RECORDED);
  TEST_ASSERT_TRUE(RobotAudioTestAccess::borrow(audio, clip));
  TEST_ASSERT_EQUAL_UINT(305 * 320, clip.sampleCount);
  TEST_ASSERT_EQUAL_INT16(0, clip.samples[0]);
  TEST_ASSERT_EQUAL_INT16(100, clip.samples[149 * 320]);
  RobotAudioTestAccess::release(audio);

  TEST_ASSERT_TRUE(audio.startRecording());
  frames(audio, 5, -32768); // A 100 ms burst is insufficient activity.
  frames(audio, 149, 0);
  assertStatus(audio, RobotAudio::Status::RECORDING);
  frames(audio, 1, 0);
  assertStatus(audio, RobotAudio::Status::NO_SPEECH);
  TEST_ASSERT_FALSE(RobotAudioTestAccess::borrow(audio, clip));
  TEST_ASSERT_TRUE(audio.startRecording());
}

void test_slow_updates_discard_tail_and_join_before_clip_is_visible()
{
  RobotAudio audio;
  TEST_ASSERT_TRUE(audio.startRecording());
  for (unsigned frame = 0; frame < 6; ++frame) M5.Mic.release(1000);
  for (unsigned frame = 0; frame < 150; ++frame) M5.Mic.release(0);
  for (unsigned frame = 0; frame < 4; ++frame) M5.Mic.release(2000);
  bool joined = false;
  M5.Mic.onEnd = [&]() {
    RobotAudio::Clip unavailable;
    TEST_ASSERT_FALSE(RobotAudioTestAccess::borrow(audio, unavailable));
    joined = true;
  };
  audio.update(9000);
  M5.Mic.onEnd = {};
  TEST_ASSERT_TRUE(joined);
  assertStatus(audio, RobotAudio::Status::RECORDED);
  RobotAudio::Clip clip;
  TEST_ASSERT_TRUE(RobotAudioTestAccess::borrow(audio, clip));
  TEST_ASSERT_EQUAL_UINT(156 * 320, clip.sampleCount);
  TEST_ASSERT_EQUAL_INT16(0, clip.samples[clip.sampleCount - 1]);
  RobotAudioTestAccess::release(audio);
}

void test_empty_driver_queue_waits_for_delayed_final_release_callback()
{
  RobotAudio audio;
  TEST_ASSERT_TRUE(audio.startRecording());
  frames(audio, 499, 1000);
  const auto last = M5.Mic.release(1000, false);
  TEST_ASSERT_TRUE(M5.Mic.queued.empty());
  audio.update(10000);
  assertStatus(audio, RobotAudio::Status::RECORDING);
  RobotAudio::Clip clip;
  TEST_ASSERT_FALSE(RobotAudioTestAccess::borrow(audio, clip));
  M5.Mic.callback(M5.Mic.context, last.data, last.count);
  audio.update(10001);
  assertStatus(audio, RobotAudio::Status::RECORDED);
  TEST_ASSERT_TRUE(RobotAudioTestAccess::borrow(audio, clip));
  TEST_ASSERT_EQUAL_UINT(160000, clip.sampleCount);
  RobotAudioTestAccess::release(audio);
}

void test_allocation_and_driver_failures_release_ownership_for_retry()
{
  RobotAudio audio;
  fakeHeap().fail = true;
  TEST_ASSERT_FALSE(audio.startRecording());
  assertStatus(audio, RobotAudio::Status::FAILED);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(RobotAudio::Error::BUFFER_ALLOCATION),
      static_cast<int>(audio.error()));
  TEST_ASSERT_FALSE(M5.Mic.running);
  fakeHeap().fail = false;
  M5.Mic.failBegin = true;
  TEST_ASSERT_FALSE(audio.startRecording());
  TEST_ASSERT_EQUAL_INT(static_cast<int>(RobotAudio::Error::MICROPHONE_START),
      static_cast<int>(audio.error()));
  M5.Mic.failBegin = false;
  M5.Mic.failRecord = true;
  TEST_ASSERT_FALSE(audio.startRecording());
  TEST_ASSERT_FALSE(M5.Mic.running);
  M5.Mic.failRecord = false;
  TEST_ASSERT_TRUE(audio.startRecording());
  M5.Mic.running = false;
  audio.update(100);
  assertStatus(audio, RobotAudio::Status::FAILED);
  TEST_ASSERT_TRUE(audio.startRecording());
  audio.stop();
  assertStatus(audio, RobotAudio::Status::IDLE);
  TEST_ASSERT_TRUE(M5.Mic.queued.empty());
  TEST_ASSERT_NULL(M5.Mic.callback);
  TEST_ASSERT_TRUE(audio.startRecording());
  frames(audio, 6, 1000);
  frames(audio, 149, 0);
  assertStatus(audio, RobotAudio::Status::RECORDING);
  frames(audio, 1, 0);
  assertStatus(audio, RobotAudio::Status::RECORDED);
  TEST_ASSERT_EQUAL_UINT(2, fakeHeap().allocations); // Failed allocation + one reusable buffer.
}

// A worker writes only complete little-endian samples. The transport owns any
// odd byte until the following socket read supplies its partner.
size_t writePcm(RobotAudio& audio, const std::vector<int16_t>& pcm)
{
  return audio.writePlaybackPcm(reinterpret_cast<const uint8_t*>(pcm.data()),
      pcm.size() * sizeof(int16_t));
}

void tick(RobotAudio& audio, uint32_t now)
{
  fakeMillis() = now;
  audio.update(now);
}

void test_reply_prebuffer_short_reply_and_volume_each_turn()
{
  RobotAudio audio;
  M5.Speaker.settings.magnification = 4; // CoreS3 configuration from M5.begin().
  TEST_ASSERT_TRUE(audio.prepareQueuedPlayback());
  TEST_ASSERT_EQUAL_UINT(65536, audio.playbackWritableBytes());
  TEST_ASSERT_EQUAL_UINT(65536, fakeHeap().bytes);
  TEST_ASSERT_EQUAL_UINT(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, fakeHeap().capabilities);
  TEST_ASSERT_EQUAL_UINT(9598, writePcm(audio, std::vector<int16_t>(4799, -123)));
  tick(audio, 10);
  TEST_ASSERT_TRUE(M5.Speaker.queued.empty());
  TEST_ASSERT_EQUAL_UINT(2, writePcm(audio, std::vector<int16_t>(1, 321)));
  tick(audio, 11);
  assertStatus(audio, RobotAudio::Status::PLAYING);
  TEST_ASSERT_EQUAL_UINT(2, M5.Speaker.queued.size());
  TEST_ASSERT_EQUAL_UINT(16000, M5.Speaker.config().sample_rate);
  TEST_ASSERT_EQUAL_UINT(4, M5.Speaker.config().magnification);
  for (const auto& request : M5.Speaker.queued)
  {
    TEST_ASSERT_EQUAL_UINT(24000, request.rate);
    TEST_ASSERT_FALSE(request.stereo);
    TEST_ASSERT_EQUAL_UINT(1, request.repeat);
    TEST_ASSERT_EQUAL_UINT(0, request.channel);
    TEST_ASSERT_EQUAL_UINT(204, request.masterVolume);
    TEST_ASSERT_EQUAL_UINT(255, request.channelVolume);
  }
  audio.stop();
  TEST_ASSERT_TRUE(audio.playbackCancelled());
  TEST_ASSERT_FALSE(audio.prepareQueuedPlayback());
  audio.releasePlaybackProducer();

  M5.Speaker.masterVolume = M5.Speaker.channelVolume = 1;
  TEST_ASSERT_TRUE(audio.prepareQueuedPlayback());
  TEST_ASSERT_EQUAL_UINT(14, writePcm(audio, std::vector<int16_t>(7, -321)));
  tick(audio, 100);
  TEST_ASSERT_TRUE(M5.Speaker.queued.empty());
  TEST_ASSERT_TRUE(audio.finishQueuedPlayback());
  tick(audio, 101);
  TEST_ASSERT_EQUAL_UINT(1, M5.Speaker.queued.size());
  TEST_ASSERT_EQUAL_UINT(4, M5.Speaker.config().magnification);
  TEST_ASSERT_EQUAL_UINT(7, M5.Speaker.queued.front().count);
  TEST_ASSERT_EQUAL_UINT(204, M5.Speaker.queued.front().masterVolume);
  TEST_ASSERT_EQUAL_UINT(255, M5.Speaker.queued.front().channelVolume);
  TEST_ASSERT_EQUAL_UINT(1, fakeHeap().allocations);
  audio.releasePlaybackProducer();
}

void test_reply_backpressure_waits_for_pointer_release_and_final_dma_tail()
{
  RobotAudio audio;
  TEST_ASSERT_TRUE(audio.prepareQueuedPlayback());
  std::vector<int16_t> input(32768);
  for (size_t i = 0; i < input.size(); ++i) input[i] = i - 16000;
  TEST_ASSERT_EQUAL_UINT(65536, writePcm(audio, input));
  TEST_ASSERT_EQUAL_UINT(0, audio.playbackWritableBytes());
  tick(audio, 0);
  const auto first = M5.Speaker.release(false);
  const auto second = M5.Speaker.release(false);
  TEST_ASSERT_EQUAL_UINT(0, audio.playbackWritableBytes());
  tick(audio, 1); // Queue emptiness cannot release borrowed ring storage.
  TEST_ASSERT_TRUE(M5.Speaker.queued.empty());
  M5.Speaker.callback(M5.Speaker.context, second.data, second.channel);
  tick(audio, 2); // Out-of-order callback cannot release the first block.
  TEST_ASSERT_EQUAL_UINT(0, audio.playbackWritableBytes());
  M5.Speaker.callback(M5.Speaker.context, first.data, first.channel);
  tick(audio, 3);
  TEST_ASSERT_EQUAL_UINT((first.count + second.count) * 2, audio.playbackWritableBytes());
  TEST_ASSERT_TRUE(audio.finishQueuedPlayback());
  uint32_t now = 4;
  while (!M5.Speaker.queued.empty())
  {
    M5.Speaker.release();
    tick(audio, now++);
  }
  TEST_ASSERT_EQUAL_UINT(input.size(), M5.Speaker.consumed.size());
  TEST_ASSERT_EQUAL_INT16_ARRAY(input.data(), M5.Speaker.consumed.data(), input.size());
  assertStatus(audio, RobotAudio::Status::PLAYING);
  TEST_ASSERT_TRUE(M5.Speaker.running);
  // Preserve the 16 kHz mixer: the conservative 2304-sample DMA tail is 144 ms.
  tick(audio, now + 142);
  assertStatus(audio, RobotAudio::Status::PLAYING);
  tick(audio, now + 143);
  assertStatus(audio, RobotAudio::Status::COMPLETE);
  TEST_ASSERT_FALSE(M5.Speaker.running);
  TEST_ASSERT_NULL(M5.Speaker.callback);
  TEST_ASSERT_FALSE(audio.startRecording()); // Worker acknowledgment is required.
  audio.releasePlaybackProducer();
  TEST_ASSERT_TRUE(audio.startRecording());
}

void test_reply_underrun_rebuffers_and_finished_tail_resumes_in_order()
{
  RobotAudio audio;
  TEST_ASSERT_TRUE(audio.prepareQueuedPlayback());
  TEST_ASSERT_EQUAL_UINT(9600, writePcm(audio, std::vector<int16_t>(4800, 11)));
  tick(audio, 0);
  for (unsigned i = 0; i < 4; ++i)
  {
    M5.Speaker.release();
    tick(audio, i + 1);
  }
  TEST_ASSERT_TRUE(M5.Speaker.queued.empty());
  TEST_ASSERT_EQUAL_UINT(1000, writePcm(audio, std::vector<int16_t>(500, 22)));
  tick(audio, 100);
  TEST_ASSERT_TRUE(M5.Speaker.queued.empty());
  TEST_ASSERT_EQUAL_UINT(7190, writePcm(audio, std::vector<int16_t>(3595, 33)));
  tick(audio, 101); // 4799 samples still falls short of a new 200 ms buffer.
  TEST_ASSERT_TRUE(M5.Speaker.queued.empty());
  TEST_ASSERT_EQUAL_UINT(2, writePcm(audio, std::vector<int16_t>(1, 33)));
  tick(audio, 102);
  TEST_ASSERT_EQUAL_UINT(2, M5.Speaker.queued.size()); // Resume before finish.
  for (unsigned i = 0; i < 4; ++i)
  {
    M5.Speaker.release();
    tick(audio, 103 + i);
  }
  TEST_ASSERT_TRUE(M5.Speaker.queued.empty());
  TEST_ASSERT_TRUE(audio.finishQueuedPlayback());
  tick(audio, 107); // Finished tail need not reach the rebuffer threshold.
  TEST_ASSERT_EQUAL_UINT(1, M5.Speaker.queued.size());
  M5.Speaker.release();
  tick(audio, 108);
  TEST_ASSERT_EQUAL_UINT(8896, M5.Speaker.consumed.size());
  for (size_t i = 0; i < M5.Speaker.consumed.size(); ++i)
    TEST_ASSERT_EQUAL_INT16(i < 4800 ? 11 : (i < 5300 ? 22 : 33), M5.Speaker.consumed[i]);
  tick(audio, 251);
  assertStatus(audio, RobotAudio::Status::PLAYING);
  tick(audio, 252);
  assertStatus(audio, RobotAudio::Status::COMPLETE);
  audio.releasePlaybackProducer();
}

void test_reply_amplitude_follows_the_oldest_speaker_block_and_clears_at_drain()
{
  RobotAudio audio;
  TEST_ASSERT_EQUAL_FLOAT(0, audio.queuedPlaybackAmplitude());
  TEST_ASSERT_TRUE(audio.prepareQueuedPlayback());
  TEST_ASSERT_EQUAL_UINT(2048, writePcm(audio, std::vector<int16_t>(1024, -2048)));
  TEST_ASSERT_EQUAL_UINT(2048, writePcm(audio, std::vector<int16_t>(1024, INT16_MIN)));
  TEST_ASSERT_TRUE(audio.finishQueuedPlayback());
  TEST_ASSERT_EQUAL_FLOAT(0, audio.queuedPlaybackAmplitude());

  tick(audio, 0);
  TEST_ASSERT_EQUAL_FLOAT(0.25f, audio.queuedPlaybackAmplitude());
  M5.Speaker.release();
  tick(audio, 43);
  TEST_ASSERT_EQUAL_FLOAT(1, audio.queuedPlaybackAmplitude());
  M5.Speaker.release();
  tick(audio, 86);
  assertStatus(audio, RobotAudio::Status::PLAYING);
  TEST_ASSERT_EQUAL_FLOAT(0, audio.queuedPlaybackAmplitude());
  audio.stop();
  audio.releasePlaybackProducer();
}

void test_reply_long_producer_wrap_preserves_order_with_fixed_storage()
{
  RobotAudio audio;
  TEST_ASSERT_TRUE(audio.prepareQueuedPlayback());
  constexpr size_t total = 24000 * 70;
  size_t produced = 0;
  uint32_t now = UINT32_MAX - 100;
  while (produced != total || M5.Speaker.consumed.size() != total)
  {
    const size_t count = std::min<size_t>(1 + produced % 4096,
        std::min<size_t>(total - produced, audio.playbackWritableBytes() / 2));
    std::vector<int16_t> pcm(count);
    for (size_t i = 0; i < count; ++i) pcm[i] = (produced + i) % 30001 - 15000;
    TEST_ASSERT_EQUAL_UINT(count * 2, writePcm(audio, pcm));
    produced += count;
    if (produced == total) audio.finishQueuedPlayback();
    tick(audio, now++);
    if (!M5.Speaker.queued.empty()) M5.Speaker.release();
    TEST_ASSERT_NOT_EQUAL(static_cast<int>(RobotAudio::Status::FAILED), static_cast<int>(audio.status()));
  }
  for (size_t i = 0; i < total; ++i)
    TEST_ASSERT_EQUAL_INT16(static_cast<int16_t>(i % 30001 - 15000), M5.Speaker.consumed[i]);
  TEST_ASSERT_EQUAL_UINT(1, fakeHeap().allocations);
  TEST_ASSERT_EQUAL_UINT(65536, fakeHeap().bytes);
  tick(audio, now++);
  tick(audio, now + 144);
  assertStatus(audio, RobotAudio::Status::COMPLETE);
  audio.releasePlaybackProducer();
}

void test_reply_watchdog_cancel_join_and_late_producer_acknowledgment()
{
  RobotAudio audio;
  TEST_ASSERT_TRUE(audio.prepareQueuedPlayback());
  TEST_ASSERT_EQUAL_UINT(9600, writePcm(audio, std::vector<int16_t>(4800, 44)));
  const uint32_t started = UINT32_MAX - 100;
  tick(audio, started);
  tick(audio, started + 4999);
  assertStatus(audio, RobotAudio::Status::PLAYING);
  bool joined = false;
  M5.Speaker.onEnd = [&]() {
    TEST_ASSERT_EQUAL_INT16(44, M5.Speaker.queued.front().data[0]);
    TEST_ASSERT_FALSE(audio.prepareQueuedPlayback());
    joined = true;
  };
  tick(audio, started + 5000);
  M5.Speaker.onEnd = {};
  TEST_ASSERT_TRUE(joined);
  assertStatus(audio, RobotAudio::Status::FAILED);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(RobotAudio::Error::SPEAKER_STALLED), static_cast<int>(audio.error()));
  TEST_ASSERT_TRUE(audio.playbackCancelled());
  tick(audio, started + 5001);
  assertStatus(audio, RobotAudio::Status::FAILED);
  TEST_ASSERT_EQUAL_UINT(0, audio.playbackWritableBytes());
  TEST_ASSERT_EQUAL_UINT(0, writePcm(audio, std::vector<int16_t>(1, 55)));
  TEST_ASSERT_FALSE(audio.finishQueuedPlayback());
  TEST_ASSERT_FALSE(audio.startStreaming());
  audio.stop();
  TEST_ASSERT_FALSE(audio.startRecording());
  audio.releasePlaybackProducer();
  TEST_ASSERT_TRUE(audio.prepareQueuedPlayback());
  TEST_ASSERT_EQUAL_UINT(65536, audio.playbackWritableBytes());
  TEST_ASSERT_EQUAL_UINT(1, fakeHeap().allocations);
  audio.stop();
  audio.releasePlaybackProducer();
}

void test_reply_reservation_survives_capture_and_both_workers_block_reuse()
{
  RobotAudio audio;
  TEST_ASSERT_TRUE(audio.prepareQueuedPlayback()); // Before worker publication.
  TEST_ASSERT_FALSE(audio.startRecording());
  TEST_ASSERT_TRUE(audio.startStreaming());
  TEST_ASSERT_TRUE(RobotAudioTestAccess::borrowStream(audio));
  TEST_ASSERT_EQUAL_UINT(2, fakeHeap().allocations); // Separate reusable rings.
  for (unsigned i = 0; i < 156; ++i)
  {
    frames(audio, 1, i < 6 ? 1000 : 0);
    RobotAudioTestAccess::drainStream(audio); // The worker uploads each classified frame.
  }
  assertStatus(audio, RobotAudio::Status::RECORDED);
  TEST_ASSERT_FALSE(M5.Mic.running);
  TEST_ASSERT_EQUAL_UINT(14, writePcm(audio, std::vector<int16_t>(7, 77)));
  TEST_ASSERT_TRUE(audio.finishQueuedPlayback());
  tick(audio, 0);
  assertStatus(audio, RobotAudio::Status::PLAYING);
  TEST_ASSERT_TRUE(M5.Speaker.running);
  TEST_ASSERT_FALSE(M5.Mic.running);
  M5.Speaker.release();
  tick(audio, 1);
  tick(audio, 145);
  assertStatus(audio, RobotAudio::Status::COMPLETE);
  TEST_ASSERT_FALSE(audio.startStreaming());
  audio.releasePlaybackProducer();
  TEST_ASSERT_FALSE(audio.startStreaming()); // The capture reader still owns its ring.
  RobotAudioTestAccess::releaseStream(audio);
  TEST_ASSERT_TRUE(audio.startStreaming());
  TEST_ASSERT_EQUAL_UINT(2, fakeHeap().allocations);
}

void test_reply_final_callback_and_cleanup_ack_do_not_skip_dma_drain()
{
  RobotAudio audio;
  TEST_ASSERT_TRUE(audio.prepareQueuedPlayback());
  TEST_ASSERT_EQUAL_UINT(2, writePcm(audio, std::vector<int16_t>(1, 88)));
  TEST_ASSERT_TRUE(audio.finishQueuedPlayback());
  audio.releasePlaybackProducer(); // Network has ended, speaker has not started.
  TEST_ASSERT_FALSE(audio.startStreaming());
  tick(audio, UINT32_MAX - 100);
  const auto request = M5.Speaker.release(false);
  tick(audio, UINT32_MAX - 1);
  tick(audio, 900);
  assertStatus(audio, RobotAudio::Status::PLAYING);
  TEST_ASSERT_TRUE(M5.Speaker.running);
  fakeMillis() = 901;
  M5.Speaker.callback(M5.Speaker.context, request.data, request.channel);
  tick(audio, 901);
  tick(audio, 1044);
  assertStatus(audio, RobotAudio::Status::PLAYING);
  tick(audio, 1045);
  assertStatus(audio, RobotAudio::Status::COMPLETE);
  TEST_ASSERT_TRUE(audio.prepareQueuedPlayback());
  audio.stop();
  audio.releasePlaybackProducer();
}

void test_reply_driver_failures_empty_reply_and_producer_sample_contract()
{
  RobotAudio audio;
  fakeHeap().fail = true;
  TEST_ASSERT_FALSE(audio.prepareQueuedPlayback());
  TEST_ASSERT_EQUAL_INT(static_cast<int>(RobotAudio::Error::BUFFER_ALLOCATION), static_cast<int>(audio.error()));
  fakeHeap().fail = false;
  TEST_ASSERT_TRUE(audio.prepareQueuedPlayback());
  TEST_ASSERT_TRUE(audio.finishQueuedPlayback());
  tick(audio, 0);
  assertStatus(audio, RobotAudio::Status::FAILED);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(RobotAudio::Error::PLAY_REQUEST), static_cast<int>(audio.error()));
  TEST_ASSERT_FALSE(audio.prepareQueuedPlayback());
  audio.releasePlaybackProducer();
  TEST_ASSERT_TRUE(audio.prepareQueuedPlayback());
  M5.Speaker.failBegin = true;
  TEST_ASSERT_EQUAL_UINT(9600, writePcm(audio, std::vector<int16_t>(4800, 1)));
  tick(audio, 1);
  assertStatus(audio, RobotAudio::Status::FAILED);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(RobotAudio::Error::SPEAKER_START), static_cast<int>(audio.error()));
  TEST_ASSERT_NULL(M5.Speaker.callback);
  audio.releasePlaybackProducer();
  M5.Speaker.failBegin = false;
  TEST_ASSERT_TRUE(audio.prepareQueuedPlayback());
  const uint8_t split[] = {0x34, 0x12, 0x78};
  TEST_ASSERT_EQUAL_UINT(0, audio.writePlaybackPcm(nullptr, 2));
  TEST_ASSERT_EQUAL_UINT(0, audio.writePlaybackPcm(split, 1));
  TEST_ASSERT_EQUAL_UINT(2, audio.writePlaybackPcm(split, 3));
  TEST_ASSERT_EQUAL_UINT(65534, audio.playbackWritableBytes());
  TEST_ASSERT_TRUE(audio.finishQueuedPlayback());
  M5.Speaker.failPlay = true;
  tick(audio, 2);
  assertStatus(audio, RobotAudio::Status::FAILED);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(RobotAudio::Error::PLAY_REQUEST), static_cast<int>(audio.error()));
  TEST_ASSERT_FALSE(M5.Speaker.running);
  TEST_ASSERT_NULL(M5.Speaker.callback);
  audio.releasePlaybackProducer();
  M5.Speaker.failPlay = false;
  TEST_ASSERT_TRUE(audio.prepareQueuedPlayback());
  TEST_ASSERT_EQUAL_UINT(9600, writePcm(audio, std::vector<int16_t>(4800, 1)));
  tick(audio, 3);
  M5.Speaker.running = false;
  tick(audio, 4);
  assertStatus(audio, RobotAudio::Status::FAILED);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(RobotAudio::Error::SPEAKER_STOPPED), static_cast<int>(audio.error()));
  TEST_ASSERT_NULL(M5.Speaker.callback);
  audio.releasePlaybackProducer();
  TEST_ASSERT_TRUE(audio.prepareQueuedPlayback());
  TEST_ASSERT_EQUAL_UINT(2, fakeHeap().allocations); // Failed attempt + reused ring.
  audio.stop();
  audio.releasePlaybackProducer();
}

void test_reply_watchdog_uses_callback_progress_across_clock_rollover()
{
  RobotAudio audio;
  TEST_ASSERT_TRUE(audio.prepareQueuedPlayback());
  TEST_ASSERT_EQUAL_UINT(9600, writePcm(audio, std::vector<int16_t>(4800, 44)));
  const uint32_t started = UINT32_MAX - 100;
  tick(audio, started);
  fakeMillis() = started + 4999;
  M5.Speaker.release();
  tick(audio, started + 5000); // A callback just before expiry restores progress.
  assertStatus(audio, RobotAudio::Status::PLAYING);
  tick(audio, started + 9999);
  assertStatus(audio, RobotAudio::Status::PLAYING);
  tick(audio, started + 10000);
  assertStatus(audio, RobotAudio::Status::FAILED);
  audio.releasePlaybackProducer();
}

void test_reply_newer_callback_tick_cannot_underflow_watchdog_and_worker_can_cancel()
{
  RobotAudio audio;
  TEST_ASSERT_TRUE(audio.prepareQueuedPlayback());
  TEST_ASSERT_EQUAL_UINT(9600, writePcm(audio, std::vector<int16_t>(4800, 44)));
  tick(audio, UINT32_MAX - 1);
  fakeMillis() = 0; // Speaker callback preempts a main update with an older now.
  M5.Speaker.release();
  audio.update(UINT32_MAX);
  assertStatus(audio, RobotAudio::Status::PLAYING);
  TEST_ASSERT_TRUE(M5.Speaker.running);
  const unsigned endCalls = M5.Speaker.endCalls;
  audio.cancelQueuedPlayback(); // No task join or driver work on the worker.
  TEST_ASSERT_EQUAL_UINT(endCalls, M5.Speaker.endCalls);
  TEST_ASSERT_TRUE(audio.playbackCancelled());
  TEST_ASSERT_EQUAL_UINT(0, audio.playbackWritableBytes());
  tick(audio, 1);
  assertStatus(audio, RobotAudio::Status::IDLE);
  TEST_ASSERT_FALSE(M5.Speaker.running);
  TEST_ASSERT_NULL(M5.Speaker.callback);
  TEST_ASSERT_FALSE(audio.prepareQueuedPlayback());
  audio.releasePlaybackProducer();
  TEST_ASSERT_TRUE(audio.prepareQueuedPlayback());
  audio.stop();
  audio.releasePlaybackProducer();
}

void captureRejectsPlaybackPreparation(bool stream)
{
  RobotAudio audio;
  TEST_ASSERT_TRUE(stream ? audio.startStreaming() : audio.startRecording());
  const size_t allocations = fakeHeap().allocations;
  const unsigned micEndCalls = M5.Mic.endCalls;
  const unsigned speakerEndCalls = M5.Speaker.endCalls;
  const auto first = M5.Mic.queued.front();
  const auto callback = M5.Mic.callback;
  const auto context = M5.Mic.context;
  for (bool allocationFailure : {false, true})
  {
    fakeHeap().fail = allocationFailure;
    TEST_ASSERT_FALSE(audio.prepareQueuedPlayback());
    TEST_ASSERT_EQUAL_UINT(allocations, fakeHeap().allocations);
    TEST_ASSERT_EQUAL_UINT(micEndCalls, M5.Mic.endCalls);
    TEST_ASSERT_EQUAL_UINT(speakerEndCalls, M5.Speaker.endCalls);
    assertStatus(audio, RobotAudio::Status::RECORDING);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(RobotAudio::Error::NONE), static_cast<int>(audio.error()));
    TEST_ASSERT_TRUE(M5.Mic.running);
    TEST_ASSERT_EQUAL_UINT(2, M5.Mic.queued.size());
    TEST_ASSERT_EQUAL_PTR(first.data, M5.Mic.queued.front().data);
    TEST_ASSERT_TRUE(callback == M5.Mic.callback);
    TEST_ASSERT_EQUAL_PTR(context, M5.Mic.context);
    TEST_ASSERT_EQUAL_UINT(0, audio.playbackWritableBytes());
    TEST_ASSERT_TRUE(audio.playbackCancelled());
  }
  frames(audio, 1, 1000); // Capture completion/refill still works after rejection.
  assertStatus(audio, RobotAudio::Status::RECORDING);
  TEST_ASSERT_EQUAL_UINT(1, audio.completedFrameCount());
  TEST_ASSERT_EQUAL_UINT(2, M5.Mic.queued.size());
  audio.stop();
  fakeHeap().fail = false;
  TEST_ASSERT_TRUE(audio.prepareQueuedPlayback()); // Rejection reserved no producer.
  audio.stop();
  audio.releasePlaybackProducer();
}

void test_reply_prepare_rejects_active_standalone_capture_without_mutation()
{
  captureRejectsPlaybackPreparation(false);
}

void test_reply_prepare_rejects_active_unborrowed_streaming_capture_without_mutation()
{
  captureRejectsPlaybackPreparation(true);
}

bool matchesFrame(void* context, const int16_t* samples, size_t count)
{
  TEST_ASSERT_EQUAL_UINT(RobotAudio::kFrameSamples, count);
  return samples[0] == *static_cast<int16_t*>(context);
}

void test_wake_capture_preserves_post_match_frames_across_ring_wrap()
{
  RobotAudio audio;
  unsigned starts = 0;
  M5.Mic.onBegin = [&starts] { ++starts; };
  TEST_ASSERT_TRUE(audio.startWakeMonitoring());
  int16_t match = 1063;
  constexpr size_t lastFrame = RobotAudio::kWakeStreamFrames * 2 - 1;
  for (size_t frame = 0; frame <= lastFrame; ++frame)
  {
    M5.Mic.release(frame == lastFrame ? match : 0);
    TEST_ASSERT_EQUAL(frame == lastFrame, audio.pollWakeWord(matchesFrame, &match));
  }
  TEST_ASSERT_TRUE(audio.stageWakeCapture());
  TEST_ASSERT_TRUE(audio.prepareQueuedPlayback());
  TEST_ASSERT_FALSE(RobotAudioTestAccess::borrowStream(audio));
  for (int16_t voice = 2000; voice < 2499; ++voice)
  {
    frames(audio, 1, voice);
  }
  TEST_ASSERT_NULL(RobotAudioTestAccess::streamFrame(audio));
  TEST_ASSERT_TRUE(audio.promoteWakeCapture());
  TEST_ASSERT_TRUE(RobotAudioTestAccess::borrowStream(audio));
  audio.update(9999);
  for (int16_t voice = 2000; voice < 2499; ++voice)
  {
    const auto* frame = RobotAudioTestAccess::streamFrame(audio);
    TEST_ASSERT_NOT_NULL(frame);
    TEST_ASSERT_EQUAL_INT16(voice, frame[0]);
    TEST_ASSERT_EQUAL_INT16(voice, frame[RobotAudio::kFrameSamples - 1]);
    RobotAudioTestAccess::releaseFrame(audio);
  }
  TEST_ASSERT_NULL(RobotAudioTestAccess::streamFrame(audio));
  TEST_ASSERT_EQUAL_UINT(1, starts);
  audio.stop();
  RobotAudioTestAccess::releaseStream(audio);
  audio.releasePlaybackProducer();

  TEST_ASSERT_TRUE(audio.startStreaming());
  frames(audio, RobotAudio::kStreamFrames - 1, 2500);
  TEST_ASSERT_TRUE(audio.error() == RobotAudio::Error::QUEUE_EXHAUSTED);
}

void test_wake_capture_cancels_without_reusing_borrowed_slots()
{
  RobotAudio audio;
  TEST_ASSERT_TRUE(audio.prepareQueuedPlayback());
  TEST_ASSERT_FALSE(audio.startWakeMonitoring());
  audio.stop();
  audio.releasePlaybackProducer();

  int16_t match = 1000;
  for (bool attach : {false, true})
  {
    TEST_ASSERT_TRUE(audio.startWakeMonitoring());
    M5.Mic.release(match);
    TEST_ASSERT_TRUE(audio.pollWakeWord(matchesFrame, &match));
    TEST_ASSERT_TRUE(audio.stageWakeCapture());
    TEST_ASSERT_TRUE(audio.prepareQueuedPlayback());
    if (!attach)
    {
      frames(audio, RobotAudio::kWakeStreamFrames - 1, 2500);
      assertStatus(audio, RobotAudio::Status::FAILED);
      TEST_ASSERT_TRUE(audio.error() == RobotAudio::Error::QUEUE_EXHAUSTED);
      TEST_ASSERT_NULL(RobotAudioTestAccess::streamFrame(audio));
      audio.stop();
      TEST_ASSERT_FALSE(audio.startWakeMonitoring());
      audio.releasePlaybackProducer();
      continue;
    }

    TEST_ASSERT_TRUE(audio.promoteWakeCapture());
    TEST_ASSERT_TRUE(RobotAudioTestAccess::borrowStream(audio));
    frames(audio, 1, 2500);
    const auto* borrowed = RobotAudioTestAccess::streamFrame(audio);
    TEST_ASSERT_NOT_NULL(borrowed);
    audio.stop();
    TEST_ASSERT_FALSE(M5.Mic.running);
    TEST_ASSERT_FALSE(audio.startWakeMonitoring());
    TEST_ASSERT_EQUAL_INT16(2500, borrowed[0]);
    TEST_ASSERT_EQUAL_INT16(2500, borrowed[RobotAudio::kFrameSamples - 1]);
    RobotAudioTestAccess::releaseStream(audio);
    TEST_ASSERT_FALSE(audio.startWakeMonitoring());
    audio.releasePlaybackProducer();
  }
  TEST_ASSERT_TRUE(audio.startWakeMonitoring());
}

int main()
{
  UNITY_BEGIN();
  RUN_TEST(test_capture_queues_continuously_and_keeps_speech_after_two_seconds);
  RUN_TEST(test_short_pause_resets_hangover_and_minimum_activity_is_cumulative);
  RUN_TEST(test_continuous_activity_hits_exact_cap_and_borrow_blocks_reuse);
  RUN_TEST(test_refill_failure_is_capture_error_and_retry_works);
  RUN_TEST(test_initial_silence_boundary_late_onset_and_quiet_noise);
  RUN_TEST(test_slow_updates_discard_tail_and_join_before_clip_is_visible);
  RUN_TEST(test_empty_driver_queue_waits_for_delayed_final_release_callback);
  RUN_TEST(test_allocation_and_driver_failures_release_ownership_for_retry);
  RUN_TEST(test_reply_prebuffer_short_reply_and_volume_each_turn);
  RUN_TEST(test_reply_backpressure_waits_for_pointer_release_and_final_dma_tail);
  RUN_TEST(test_reply_underrun_rebuffers_and_finished_tail_resumes_in_order);
  RUN_TEST(test_reply_amplitude_follows_the_oldest_speaker_block_and_clears_at_drain);
  RUN_TEST(test_reply_long_producer_wrap_preserves_order_with_fixed_storage);
  RUN_TEST(test_reply_watchdog_cancel_join_and_late_producer_acknowledgment);
  RUN_TEST(test_reply_reservation_survives_capture_and_both_workers_block_reuse);
  RUN_TEST(test_reply_final_callback_and_cleanup_ack_do_not_skip_dma_drain);
  RUN_TEST(test_reply_driver_failures_empty_reply_and_producer_sample_contract);
  RUN_TEST(test_reply_watchdog_uses_callback_progress_across_clock_rollover);
  RUN_TEST(test_reply_newer_callback_tick_cannot_underflow_watchdog_and_worker_can_cancel);
  RUN_TEST(test_reply_prepare_rejects_active_standalone_capture_without_mutation);
  RUN_TEST(test_reply_prepare_rejects_active_unborrowed_streaming_capture_without_mutation);
  RUN_TEST(test_wake_capture_preserves_post_match_frames_across_ring_wrap);
  RUN_TEST(test_wake_capture_cancels_without_reusing_borrowed_slots);
  return UNITY_END();
}
