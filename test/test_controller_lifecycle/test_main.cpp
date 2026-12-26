#include <unity.h>
#include <M5Unified.h>
#include <esp_heap_caps.h>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
#include "esp_partition.h"

// Compile the production controller against boundary fixtures. The transport and
// renderer use their real declarations; only their hardware/RTOS methods differ.
#include "RobotController.h"

namespace
{
  struct SerialFixture
  {
    std::string output;
    void printf(const char* format, ...)
    {
      char buffer[256];
      va_list args;
      va_start(args, format);
      vsnprintf(buffer, sizeof(buffer), format, args);
      va_end(args);
      output += buffer;
    }
    void println(const char* value = "")
    {
      output += value;
      output += '\n';
    }
    void print(const char* value)
    {
      output += value;
    }
    void write(const uint8_t* bytes, size_t count)
    {
      output.append(reinterpret_cast<const char*>(bytes), count);
    }
  } Serial;

  RobotAudio* replyAudio = nullptr;
  uint32_t sessionId = 0;
  std::function<void()> onPoll;
  bool cleanupReady = false;
  bool cancelRequested = false;
  RobotTranscription::Error earlyError = RobotTranscription::Error::NONE;
  RobotTranscription::Result workerResult;
  bool gatewayReady = false;
  bool failAttachment = false;
  bool attached = false;
  RobotState displayed = RobotState::IDLE;
  float displayedAmplitude = 0;
  unsigned touchReactions = 0;
  std::vector<RobotState> displayedStates;
  std::vector<std::string> events;
  std::vector<int16_t> uploadedFrames;
}

#include "../../src/RobotController.cpp"

RobotTranscription::Error RobotTranscription::begin()
{
  return initializationError = Error::NONE;
}
RobotTranscription::Readiness RobotTranscription::readiness() const
{
  return pending ? Readiness::BUSY : Readiness::READY;
}
RobotTranscription::Error RobotTranscription::startSession(RobotAudio& audio, uint32_t id, uint32_t)
{
  if (!audio.prepareQueuedPlayback())
  {
    return Error::PLAYBACK_UNAVAILABLE;
  }
  requestedAudio = replyAudio = &audio;
  sessionId = id;
  earlyError = Error::NONE;
  cancelRequested = false;
  pending = true;
  return Error::NONE;
}
bool RobotTranscription::captureReady() const
{
  return pending && gatewayReady && !borrowed;
}
RobotTranscription::Error RobotTranscription::attachStream()
{
  events.push_back("attach");
  if (failAttachment)
  {
    return Error::IO_FAILED;
  }
  if (!requestedAudio->borrowStream())
  {
    return Error::INVALID_CLIP;
  }
  borrowed = attached = true;
  return Error::NONE;
}
void RobotTranscription::cancel()
{
  cancelRequested = pending;
}
RobotTranscription::Error RobotTranscription::activeError() const
{
  return pending ? earlyError : Error::NONE;
}
bool RobotTranscription::poll(Result& result)
{
  if (onPoll) onPoll();
  // Model the socket worker consuming classified capture frames. Playback uses
  // the real producer/consumer ring; only actual socket/RTOS work is replaced.
  if (pending && borrowed)
  {
    while (const auto* frame = requestedAudio->streamFrame())
    {
      uploadedFrames.push_back(frame[0]);
      requestedAudio->releaseStreamFrame();
    }
  }
  if (!pending || !cleanupReady)
  {
    return false;
  }
  cleanupReady = false;
  result = workerResult;
  if (borrowed)
  {
    requestedAudio->releaseStream();
  }
  requestedAudio->releasePlaybackProducer();
  borrowed = attached = pending = false;
  requestedAudio = nullptr;
  return true;
}
const char* RobotTranscription::errorMessage(Error)
{
  return "fixture error";
}

void FaceRenderer::begin()
{
}
bool FaceRenderer::update()
{
  return true;
}
void FaceRenderer::setAudioAmplitude(float value)
{
  displayedAmplitude = value;
}
void FaceRenderer::onTouch()
{
  ++touchReactions;
}
void FaceRenderer::setState(RobotState state)
{
  displayed = state;
  displayedStates.push_back(state);
  if (state == RobotState::LISTENING)
  {
    events.push_back("listening");
  }
}

void setUp()
{
  M5 = FakeM5{};
  fakeHeap() = FakeHeap{};
  fakeMillis() = 100;
  gatewayReady = failAttachment = attached = false;
  replyAudio = nullptr;
  sessionId = 0;
  cleanupReady = cancelRequested = false;
  onPoll = {};
  earlyError = RobotTranscription::Error::NONE;
  workerResult = RobotTranscription::Result{};
  Serial.output.clear();
  displayed = RobotState::IDLE;
  displayedAmplitude = 0;
  touchReactions = 0;
  displayedStates.clear();
  events.clear();
  uploadedFrames.clear();
  WakeNetFixture::state() = WakeNetFixture::State{};
}
void tearDown()
{
}

void admitTap(RobotController& controller)
{
  controller.begin();
  const unsigned priorTouches = touchReactions;
  M5.Touch.pressed = true;
  controller.update();
  TEST_ASSERT_EQUAL_UINT(priorTouches + 1, touchReactions);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(RobotState::IDLE), static_cast<int>(displayed));
  TEST_ASSERT_FALSE(M5.Mic.running);
  gatewayReady = true;
}

void test_listening_and_watchdog_follow_successful_mic_start_and_attachment()
{
  RobotController controller;
  admitTap(controller);
  M5.Mic.onBegin = [&]()
  {
    TEST_ASSERT_EQUAL_INT(static_cast<int>(RobotState::IDLE), static_cast<int>(displayed));
    events.push_back("microphone");
    fakeMillis() += 1500; // Startup work must not consume the progress watchdog.
  };
  fakeMillis() = 300;
  controller.update();
  TEST_ASSERT_EQUAL_UINT(1, touchReactions);
  TEST_ASSERT_TRUE(M5.Mic.running);
  TEST_ASSERT_TRUE(attached);
  TEST_ASSERT_EQUAL_UINT(3, events.size());
  TEST_ASSERT_EQUAL_STRING("microphone", events[0].c_str());
  TEST_ASSERT_EQUAL_STRING("attach", events[1].c_str());
  TEST_ASSERT_EQUAL_STRING("listening", events[2].c_str());
  fakeMillis() = 2799;
  controller.update();
  TEST_ASSERT_EQUAL_INT(static_cast<int>(RobotState::LISTENING), static_cast<int>(displayed));
  fakeMillis() = 2800;
  controller.update();
  TEST_ASSERT_EQUAL_INT(static_cast<int>(RobotState::IDLE), static_cast<int>(displayed));
  TEST_ASSERT_FALSE(M5.Mic.running);
}

void test_microphone_and_attachment_failures_never_display_listening()
{
  for (bool microphoneFails : {false, true})
  {
    M5 = FakeM5{};
    displayedStates.clear();
    gatewayReady = false;
    RobotController controller;
    admitTap(controller);
    M5.Mic.failBegin = microphoneFails;
    failAttachment = !microphoneFails;
    controller.update();
    for (const auto state : displayedStates)
    {
      TEST_ASSERT_NOT_EQUAL(static_cast<int>(RobotState::LISTENING), static_cast<int>(state));
    }
    TEST_ASSERT_EQUAL_INT(static_cast<int>(RobotState::IDLE), static_cast<int>(displayed));
    TEST_ASSERT_FALSE(M5.Mic.running);
  }
}

void finishCapture(RobotController& controller)
{
  controller.update();
  TEST_ASSERT_TRUE(M5.Mic.running);
  for (unsigned i = 0; i < 156; ++i)
  {
    fakeMillis() += 20;
    M5.Mic.release(i < 6 ? 1000 : 0);
    controller.update();
  }
  TEST_ASSERT_EQUAL_INT(static_cast<int>(RobotState::THINKING), static_cast<int>(displayed));
  TEST_ASSERT_FALSE(M5.Mic.running);
}

void queueReply(RobotController& controller)
{
  std::vector<uint8_t> pcm(RobotAudio::kPlaybackPrebufferBytes, 0x21);
  TEST_ASSERT_EQUAL_UINT(pcm.size(), replyAudio->writePlaybackPcm(pcm.data(), pcm.size()));
  M5.Touch.pressed = true;
  controller.update();
  TEST_ASSERT_EQUAL_INT(static_cast<int>(RobotState::SPEAKING), static_cast<int>(displayed));
  TEST_ASSERT_EQUAL_FLOAT(1, displayedAmplitude);
  TEST_ASSERT_TRUE(M5.Speaker.running);
}

void acknowledgeReply(bool audio, const char* text, RobotTranscription::Error error = RobotTranscription::Error::NONE)
{
  workerResult = RobotTranscription::Result{};
  workerResult.requestId = sessionId;
  workerResult.audioReply = audio;
  workerResult.error = error;
  workerResult.textLength = std::strlen(text);
  std::memcpy(workerResult.text, text, workerResult.textLength);
  cleanupReady = true;
}

void drainSpeaker(RobotController& controller)
{
  for (unsigned i = 0; i < 100 && M5.Speaker.running; ++i)
  {
    while (!M5.Speaker.queued.empty())
    {
      M5.Speaker.release();
    }
    fakeMillis() += 43;
    M5.Touch.pressed = true; // Busy taps during underrun/tail/drain never capture.
    controller.update();
  }
  TEST_ASSERT_FALSE(M5.Speaker.running);
  TEST_ASSERT_FALSE(M5.Mic.running);
  TEST_ASSERT_EQUAL_FLOAT(0, displayedAmplitude);
}

void completeAudioReply(RobotController& controller, const char* text, bool cleanupFirst)
{
  queueReply(controller);
  TEST_ASSERT_TRUE(replyAudio->finishQueuedPlayback());
  if (cleanupFirst)
  {
    acknowledgeReply(true, text);
    controller.update();
  }
  drainSpeaker(controller);
  if (!cleanupFirst)
  {
    acknowledgeReply(true, text);
    controller.update();
  }
  TEST_ASSERT_EQUAL_INT(static_cast<int>(RobotState::IDLE), static_cast<int>(displayed));
}

void test_consecutive_audio_turns_wait_for_fresh_second_readiness_and_reuse_storage()
{
  for (uint32_t readyDelay : {0u, 9999u})
  {
    setUp();
    RobotController controller;
    admitTap(controller);
    finishCapture(controller);
    completeAudioReply(controller, "first", true);
    const auto firstId = sessionId;
    // Production startSession resets session.ready. Give the boundary fixture
    // a fresh readiness signal too, rather than inheriting the previous turn.
    gatewayReady = false;
    M5.Touch.pressed = true;
    controller.update();
    const auto admittedAt = fakeMillis();
    TEST_ASSERT_NOT_EQUAL(firstId, sessionId);
    TEST_ASSERT_FALSE(M5.Mic.running);
    TEST_ASSERT_FALSE(attached);
    if (readyDelay)
    {
      fakeMillis() = admittedAt + readyDelay - 1;
      M5.Touch.pressed = true; // A busy tap cannot restart the preparation clock.
      controller.update();
      TEST_ASSERT_FALSE(M5.Mic.running);
      TEST_ASSERT_EQUAL_INT(static_cast<int>(RobotState::IDLE), static_cast<int>(displayed));
    }
    fakeMillis() = admittedAt + readyDelay;
    gatewayReady = true;
    controller.update();
    TEST_ASSERT_TRUE(M5.Mic.running);
    TEST_ASSERT_TRUE(attached);
    finishCapture(controller);
    completeAudioReply(controller, "second", false);
    for (const char* text : {"Assistant: first\n", "Assistant: second\n"})
    {
      const auto logged = Serial.output.find(text);
      TEST_ASSERT_NOT_EQUAL(std::string::npos, logged);
      TEST_ASSERT_EQUAL_UINT(std::string::npos, Serial.output.find(text, logged + 1));
    }
    TEST_ASSERT_EQUAL_UINT(std::string::npos, Serial.output.find("timed out"));
    TEST_ASSERT_EQUAL_UINT(2, fakeHeap().allocations); // One capture + one playback ring.
  }
}

void test_second_turn_late_readiness_waits_for_cleanup_then_fresh_tap_recovers()
{
  RobotController controller;
  admitTap(controller);
  finishCapture(controller);
  completeAudioReply(controller, "first", false);
  gatewayReady = false;
  M5.Touch.pressed = true;
  controller.update();
  const auto secondId = sessionId;
  fakeMillis() += 10000;
  gatewayReady = true;
  controller.update();
  TEST_ASSERT_TRUE(cancelRequested);
  TEST_ASSERT_FALSE(M5.Mic.running);
  TEST_ASSERT_NOT_EQUAL(std::string::npos,
      Serial.output.find("Voice session preparation timed out (10 seconds)"));
  M5.Touch.pressed = true;
  controller.update();
  TEST_ASSERT_EQUAL_UINT32(secondId, sessionId);
  TEST_ASSERT_FALSE(M5.Mic.running);
  acknowledgeReply(false, "", RobotTranscription::Error::CANCELLED);
  M5.Touch.pressed = true;
  controller.update(); // The coincident cleanup tap is still busy.
  TEST_ASSERT_EQUAL_UINT32(secondId, sessionId);
  TEST_ASSERT_FALSE(M5.Mic.running);
  gatewayReady = false;
  M5.Touch.pressed = true;
  controller.update();
  TEST_ASSERT_NOT_EQUAL(secondId, sessionId);
  TEST_ASSERT_FALSE(cancelRequested);
  TEST_ASSERT_FALSE(M5.Mic.running);
  gatewayReady = true;
  controller.update();
  finishCapture(controller);
  completeAudioReply(controller, "recovered", true);
  TEST_ASSERT_NOT_EQUAL(std::string::npos, Serial.output.find("Assistant: recovered\n"));
  TEST_ASSERT_EQUAL_UINT(2, fakeHeap().allocations);
}

void test_reply_face_waits_for_both_cleanup_and_dma_drain_then_logs_once()
{
  for (bool cleanupFirst : {false, true})
  {
    setUp();
    RobotController controller;
    admitTap(controller);
    finishCapture(controller);
    queueReply(controller);
    TEST_ASSERT_TRUE(replyAudio->finishQueuedPlayback());
    if (cleanupFirst)
    {
      acknowledgeReply(true, "hello");
      controller.update();
      TEST_ASSERT_EQUAL_INT(static_cast<int>(RobotState::SPEAKING), static_cast<int>(displayed));
      TEST_ASSERT_TRUE(M5.Speaker.running);
    }
    drainSpeaker(controller);
    if (!cleanupFirst)
    {
      TEST_ASSERT_EQUAL_INT(static_cast<int>(RobotState::SPEAKING), static_cast<int>(displayed));
      TEST_ASSERT_EQUAL_UINT(std::string::npos, Serial.output.find("Assistant:"));
      acknowledgeReply(true, "hello");
      M5.Touch.pressed = true;
      controller.update();
    }
    TEST_ASSERT_EQUAL_INT(static_cast<int>(RobotState::IDLE), static_cast<int>(displayed));
    const auto assistant = Serial.output.find("Assistant: hello\n");
    TEST_ASSERT_NOT_EQUAL(std::string::npos, assistant);
    controller.update();
    TEST_ASSERT_EQUAL_UINT(std::string::npos, Serial.output.find("Assistant:", assistant + 1));
    M5.Touch.pressed = true;
    controller.update();
    controller.update();
    TEST_ASSERT_TRUE(M5.Mic.running); // Fresh turn admitted after both owners end.
  }
}

void test_network_or_speaker_failure_stops_once_and_recovery_waits_for_ack()
{
  for (bool speakerFails : {false, true})
  {
    setUp();
    RobotController controller;
    admitTap(controller);
    finishCapture(controller);
    queueReply(controller);
    if (speakerFails)
    {
      M5.Speaker.running = false;
    }
    else
    {
      earlyError = RobotTranscription::Error::IO_FAILED;
    }
    controller.update();
    TEST_ASSERT_EQUAL_INT(static_cast<int>(RobotState::IDLE), static_cast<int>(displayed));
    TEST_ASSERT_FALSE(M5.Speaker.running);
    TEST_ASSERT_TRUE(cancelRequested);
    const auto diagnostic = Serial.output;
    for (unsigned i = 0; i < 3; ++i)
    {
      M5.Touch.pressed = true;
      controller.update();
      TEST_ASSERT_FALSE(M5.Mic.running);
      TEST_ASSERT_EQUAL_STRING(diagnostic.c_str(), Serial.output.c_str());
    }
    acknowledgeReply(true, "stale", RobotTranscription::Error::IO_FAILED);
    M5.Touch.pressed = true;
    controller.update();
    TEST_ASSERT_FALSE(M5.Mic.running);
    TEST_ASSERT_EQUAL_UINT(std::string::npos, Serial.output.find("Assistant:"));
    M5.Touch.pressed = true;
    controller.update();
    controller.update();
    TEST_ASSERT_TRUE(M5.Mic.running);
  }
}

void test_legacy_transcript_is_serial_only_and_optional_reply_text_is_not_required()
{
  RobotController controller;
  admitTap(controller);
  finishCapture(controller);
  acknowledgeReply(false, "legacy");
  controller.update();
  TEST_ASSERT_FALSE(M5.Speaker.running);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(RobotState::IDLE), static_cast<int>(displayed));
  TEST_ASSERT_NOT_EQUAL(std::string::npos, Serial.output.find("Transcript: legacy\n"));
  M5.Touch.pressed = true;
  controller.update();
  finishCapture(controller);
  queueReply(controller);
  TEST_ASSERT_TRUE(replyAudio->finishQueuedPlayback());
  acknowledgeReply(true, "");
  controller.update();
  drainSpeaker(controller);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(RobotState::IDLE), static_cast<int>(displayed));
  TEST_ASSERT_EQUAL_UINT(std::string::npos, Serial.output.find("No speech detected"));
  TEST_ASSERT_EQUAL_UINT(std::string::npos, Serial.output.find("Assistant:"));
}

void test_thinking_deadline_gates_initial_speaker_admission_on_one_clock()
{
  for (uint32_t wait : {29999u, 30000u})
  {
    setUp();
    RobotController controller;
    admitTap(controller);
    finishCapture(controller);
    const auto endedAt = fakeMillis();
    std::vector<uint8_t> pcm(RobotAudio::kPlaybackPrebufferBytes, 0x21);
    TEST_ASSERT_EQUAL_UINT(pcm.size(), replyAudio->writePlaybackPcm(pcm.data(), pcm.size()));
    fakeMillis() = endedAt + wait;
    if (wait == 29999)
    {
      onPoll = []() { fakeMillis() += 5; }; // Publish after audio's snapshot.
    }
    controller.update();
    onPoll = {};
    TEST_ASSERT_EQUAL_INT(static_cast<int>(wait == 30000 ? RobotState::IDLE : RobotState::SPEAKING),
        static_cast<int>(displayed));
    TEST_ASSERT_EQUAL_UINT(wait == 30000 ? 0 : RobotAudio::kPlaybackBlockSamples, M5.Speaker.playedSamples);
    if (wait == 30000)
    {
      TEST_ASSERT_NOT_EQUAL(std::string::npos,
          Serial.output.find("Reply timed out before playback (30 seconds); retry after transport cleanup\n"));
      TEST_ASSERT_TRUE(cancelRequested);
      const auto diagnostic = Serial.output;
      controller.update();
      TEST_ASSERT_EQUAL_STRING(diagnostic.c_str(), Serial.output.c_str());
    }
  }
}

void test_preparation_deadline_reports_its_phase_once_and_rejects_late_readiness()
{
  for (uint32_t start : {100u, 0xfffff000u})
  {
    setUp();
    fakeMillis() = start;
    RobotController controller;
    admitTap(controller);
    gatewayReady = false;
    fakeMillis() = start + 9999;
    controller.update();
    TEST_ASSERT_FALSE(M5.Mic.running);
    TEST_ASSERT_EQUAL_UINT(std::string::npos, Serial.output.find("timed out"));
    gatewayReady = true;
    fakeMillis() = start + 10000;
    controller.update();
    TEST_ASSERT_EQUAL_INT(static_cast<int>(RobotState::IDLE), static_cast<int>(displayed));
    TEST_ASSERT_FALSE(M5.Mic.running);
    TEST_ASSERT_TRUE(cancelRequested);
    TEST_ASSERT_NOT_EQUAL(std::string::npos,
        Serial.output.find("Voice session preparation timed out (10 seconds); retry after transport cleanup\n"));
    const auto diagnostic = Serial.output;
    controller.update();
    TEST_ASSERT_EQUAL_STRING(diagnostic.c_str(), Serial.output.c_str());
  }
}

void test_transport_timeout_keeps_its_worker_diagnostic()
{
  RobotController controller;
  admitTap(controller);
  finishCapture(controller);
  earlyError = RobotTranscription::Error::TIMED_OUT;
  controller.update();
  TEST_ASSERT_EQUAL_INT(static_cast<int>(RobotState::IDLE), static_cast<int>(displayed));
  TEST_ASSERT_TRUE(cancelRequested);
  TEST_ASSERT_NOT_EQUAL(std::string::npos,
      Serial.output.find("Transcription failed: fixture error\n"));
  TEST_ASSERT_EQUAL_UINT(std::string::npos, Serial.output.find("seconds"));
  const auto diagnostic = Serial.output;
  controller.update();
  TEST_ASSERT_EQUAL_STRING(diagnostic.c_str(), Serial.output.c_str());
}

void test_brief_underrun_keeps_speaking_and_busy_taps_do_not_capture()
{
  RobotController controller;
  admitTap(controller);
  finishCapture(controller);
  queueReply(controller);
  while (!M5.Speaker.queued.empty())
  {
    M5.Speaker.release();
  }
  fakeMillis() += 100;
  M5.Touch.pressed = true;
  controller.update();
  TEST_ASSERT_TRUE(M5.Speaker.queued.empty()); // Rebuffer below 200 ms.
  TEST_ASSERT_EQUAL_INT(static_cast<int>(RobotState::SPEAKING), static_cast<int>(displayed));
  TEST_ASSERT_FALSE(M5.Mic.running);
  TEST_ASSERT_TRUE(replyAudio->finishQueuedPlayback());
  acknowledgeReply(true, "tail");
  controller.update(); // Drain the available short tail after response.done.
  TEST_ASSERT_FALSE(M5.Speaker.queued.empty());
  drainSpeaker(controller);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(RobotState::IDLE), static_cast<int>(displayed));
  TEST_ASSERT_NOT_EQUAL(std::string::npos, Serial.output.find("Assistant: tail\n"));
}

void test_reply_allocation_failure_is_one_diagnostic_and_next_tap_can_retry()
{
  RobotController controller;
  controller.begin();
  fakeHeap().fail = true;
  M5.Touch.pressed = true;
  controller.update();
  TEST_ASSERT_EQUAL_INT(static_cast<int>(RobotState::IDLE), static_cast<int>(displayed));
  TEST_ASSERT_FALSE(M5.Mic.running);
  TEST_ASSERT_FALSE(M5.Speaker.running);
  const auto diagnostic = Serial.output;
  controller.update();
  TEST_ASSERT_EQUAL_STRING(diagnostic.c_str(), Serial.output.c_str());
  fakeHeap().fail = false;
  M5.Touch.pressed = true;
  controller.update();
  gatewayReady = true;
  controller.update();
  TEST_ASSERT_TRUE(M5.Mic.running);
}

void beginWithWakeWord(RobotController& controller)
{
  WakeNetFixture::installModel();
  WakeNetFixture::state().chunkSize = 320;
  controller.begin("Hi StackChan");
  controller.update();
  TEST_ASSERT_TRUE(M5.Mic.running);
}

void detectWakeWord(RobotController& controller)
{
  WakeNetFixture::state().match = true;
  M5.Mic.release(1000);
  controller.update();
  TEST_ASSERT_EQUAL_INT(static_cast<int>(RobotState::LISTENING), static_cast<int>(displayed));
}

void test_wake_word_from_sleep_delivers_buffered_command_and_rearms_after_playback()
{
  for (bool cleanupFirst : {false, true})
  {
    setUp();
    RobotController controller;
    unsigned starts = 0;
    M5.Mic.onBegin = [&starts] { ++starts; };
    beginWithWakeWord(controller);
    fakeMillis() += 30000;
    M5.Mic.release(0);
    controller.update();
    TEST_ASSERT_EQUAL_INT(static_cast<int>(RobotState::SLEEPING), static_cast<int>(displayed));
    detectWakeWord(controller);
    const unsigned detections = WakeNetFixture::state().detections;
    TEST_ASSERT_EQUAL_UINT(1, sessionId);
    TEST_ASSERT_FALSE(attached);
    for (int16_t frame = 2000; frame < 2108; ++frame)
    {
      fakeMillis() += 20;
      M5.Mic.release(frame);
      controller.update();
      TEST_ASSERT_TRUE(uploadedFrames.empty());
    }
    fakeMillis() += 10; // 2,170 ms was measured in the real gateway probe.
    gatewayReady = true;
    controller.update();
    TEST_ASSERT_TRUE(attached);
    controller.update();
    TEST_ASSERT_EQUAL_UINT(108, uploadedFrames.size());
    for (size_t frame = 0; frame < uploadedFrames.size(); ++frame)
    {
      TEST_ASSERT_EQUAL_INT16(2000 + frame, uploadedFrames[frame]);
    }
    TEST_ASSERT_EQUAL_UINT(1, starts);
    finishCapture(controller);
    completeAudioReply(controller, "wake reply", cleanupFirst);
    TEST_ASSERT_EQUAL_UINT(detections, WakeNetFixture::state().detections);

    gatewayReady = false;
    controller.update();
    TEST_ASSERT_TRUE(M5.Mic.running);
    TEST_ASSERT_FALSE(M5.Speaker.running);
    detectWakeWord(controller);
    TEST_ASSERT_EQUAL_UINT(2, sessionId);
  }
}

void test_wake_preparation_failure_cancels_and_ignores_late_ready()
{
  for (bool attachmentFails : {false, true})
  {
    setUp();
    RobotController controller;
    beginWithWakeWord(controller);
    detectWakeWord(controller);
    failAttachment = attachmentFails;
    fakeMillis() += attachmentFails ? 2170 : 10000;
    gatewayReady = attachmentFails;
    controller.update();
    TEST_ASSERT_TRUE(cancelRequested);
    TEST_ASSERT_FALSE(attached);
    TEST_ASSERT_FALSE(M5.Mic.running);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(RobotState::IDLE), static_cast<int>(displayed));
    gatewayReady = true;
    controller.update();
    TEST_ASSERT_FALSE(M5.Mic.running);
    TEST_ASSERT_TRUE(uploadedFrames.empty());

    acknowledgeReply(false, "", RobotTranscription::Error::CANCELLED);
    controller.update();
    failAttachment = gatewayReady = false;
    controller.update();
    TEST_ASSERT_TRUE(M5.Mic.running);
    detectWakeWord(controller);
    TEST_ASSERT_EQUAL_UINT(2, sessionId);
  }
}

void test_touch_remains_available_with_wake_word_enabled_or_unavailable()
{
  for (const char* phrase : {"Hi StackChan", "Hey StackChan", ""})
  {
    for (bool installed : {false, true})
    {
      setUp();
      if (installed)
      {
        WakeNetFixture::installModel();
      }
      RobotController controller;
      controller.begin(phrase);
      controller.update();
      const bool enabled = installed && std::strcmp(phrase, "Hi StackChan") == 0;
      TEST_ASSERT_EQUAL(enabled, M5.Mic.running);
      if (enabled)
      {
        WakeNetFixture::state().match = true;
        M5.Mic.release(1000);
      }
      M5.Touch.pressed = true;
      controller.update();
      TEST_ASSERT_EQUAL_UINT(1, sessionId);
      TEST_ASSERT_EQUAL_UINT(0, WakeNetFixture::state().detections);
      TEST_ASSERT_EQUAL_INT(static_cast<int>(RobotState::IDLE), static_cast<int>(displayed));
      TEST_ASSERT_FALSE(M5.Mic.running);
      fakeMillis() += 9999;
      gatewayReady = true;
      controller.update();
      TEST_ASSERT_EQUAL_INT(static_cast<int>(RobotState::LISTENING), static_cast<int>(displayed));
      TEST_ASSERT_TRUE(attached);
      TEST_ASSERT_TRUE(M5.Mic.running);
    }
  }
}

void test_wake_word_rearms_when_cancelled_session_cleans_up_after_sleep()
{
  for (bool acknowledgeAtSleep : {false, true})
  {
    setUp();
    RobotController controller;
    beginWithWakeWord(controller);
    detectWakeWord(controller);
    fakeMillis() += 10000;
    controller.update();
    TEST_ASSERT_TRUE(cancelRequested);
    TEST_ASSERT_EQUAL_INT(static_cast<int>(RobotState::IDLE), static_cast<int>(displayed));
    fakeMillis() += 30000;
    if (acknowledgeAtSleep)
    {
      acknowledgeReply(false, "", RobotTranscription::Error::CANCELLED);
    }
    controller.update();
    TEST_ASSERT_EQUAL_INT(static_cast<int>(RobotState::SLEEPING), static_cast<int>(displayed));
    TEST_ASSERT_FALSE(M5.Mic.running);
    if (!acknowledgeAtSleep)
    {
      acknowledgeReply(false, "", RobotTranscription::Error::CANCELLED);
      controller.update();
      TEST_ASSERT_FALSE(M5.Mic.running);
    }
    controller.update();
    TEST_ASSERT_TRUE(M5.Mic.running);
    detectWakeWord(controller);
    TEST_ASSERT_EQUAL_UINT(2, sessionId);
  }
}

void test_running_wake_microphone_without_frames_retries_across_rollover()
{
  fakeMillis() = UINT32_MAX - 500;
  RobotController controller;
  unsigned starts = 0;
  M5.Mic.onBegin = [&starts] { ++starts; };
  beginWithWakeWord(controller);
  fakeMillis() += 999;
  controller.update();
  TEST_ASSERT_TRUE(M5.Mic.running);
  ++fakeMillis();
  controller.update();
  TEST_ASSERT_FALSE(M5.Mic.running);
  TEST_ASSERT_NOT_EQUAL(std::string::npos, Serial.output.find("Wake word microphone unavailable"));
  fakeMillis() += 999;
  controller.update();
  TEST_ASSERT_EQUAL_UINT(1, starts);
  ++fakeMillis();
  controller.update();
  TEST_ASSERT_TRUE(M5.Mic.running);
  TEST_ASSERT_EQUAL_UINT(2, starts);
  detectWakeWord(controller);
  TEST_ASSERT_EQUAL_UINT(1, sessionId);
}

void test_wake_capture_progress_watchdog_starts_at_attachment()
{
  RobotController controller;
  beginWithWakeWord(controller);
  detectWakeWord(controller);
  fakeMillis() += 2170;
  gatewayReady = true;
  controller.update();
  TEST_ASSERT_TRUE(attached);
  fakeMillis() += 999;
  controller.update();
  TEST_ASSERT_TRUE(M5.Mic.running);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(RobotState::LISTENING), static_cast<int>(displayed));
  ++fakeMillis();
  controller.update();
  TEST_ASSERT_TRUE(cancelRequested);
  TEST_ASSERT_FALSE(M5.Mic.running);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(RobotState::IDLE), static_cast<int>(displayed));
}

void test_wake_monitor_starts_without_sdk_clean_and_recovers_to_tap_if_reload_fails()
{
  RobotController controller;
  beginWithWakeWord(controller);
  TEST_ASSERT_EQUAL_UINT(0, WakeNetFixture::state().resets);
  TEST_ASSERT_EQUAL_UINT(1, WakeNetFixture::state().creates);
  detectWakeWord(controller);

  earlyError = RobotTranscription::Error::IO_FAILED;
  controller.update();
  TEST_ASSERT_TRUE(cancelRequested);
  acknowledgeReply(false, "", RobotTranscription::Error::CANCELLED);
  controller.update();
  WakeNetFixture::state().failCreate = true;
  controller.update();
  TEST_ASSERT_EQUAL_UINT(0, WakeNetFixture::state().resets);
  TEST_ASSERT_EQUAL_UINT(2, WakeNetFixture::state().creates);
  TEST_ASSERT_EQUAL_UINT(1, WakeNetFixture::state().destroys);
  TEST_ASSERT_EQUAL_UINT(1, WakeNetFixture::state().unloads);
  TEST_ASSERT_FALSE(M5.Mic.running);
  TEST_ASSERT_NOT_EQUAL(std::string::npos, Serial.output.find("Tap to talk"));
  controller.update();
  TEST_ASSERT_EQUAL_UINT(2, WakeNetFixture::state().creates);

  M5.Touch.pressed = true;
  controller.update();
  gatewayReady = true;
  controller.update();
  TEST_ASSERT_TRUE(attached);
  TEST_ASSERT_TRUE(M5.Mic.running);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(RobotState::LISTENING), static_cast<int>(displayed));
}

int main()
{
  UNITY_BEGIN();
  RUN_TEST(test_consecutive_audio_turns_wait_for_fresh_second_readiness_and_reuse_storage);
  RUN_TEST(test_second_turn_late_readiness_waits_for_cleanup_then_fresh_tap_recovers);
  RUN_TEST(test_brief_underrun_keeps_speaking_and_busy_taps_do_not_capture);
  RUN_TEST(test_reply_allocation_failure_is_one_diagnostic_and_next_tap_can_retry);
  RUN_TEST(test_thinking_deadline_gates_initial_speaker_admission_on_one_clock);
  RUN_TEST(test_preparation_deadline_reports_its_phase_once_and_rejects_late_readiness);
  RUN_TEST(test_transport_timeout_keeps_its_worker_diagnostic);
  RUN_TEST(test_reply_face_waits_for_both_cleanup_and_dma_drain_then_logs_once);
  RUN_TEST(test_network_or_speaker_failure_stops_once_and_recovery_waits_for_ack);
  RUN_TEST(test_legacy_transcript_is_serial_only_and_optional_reply_text_is_not_required);
  RUN_TEST(test_listening_and_watchdog_follow_successful_mic_start_and_attachment);
  RUN_TEST(test_microphone_and_attachment_failures_never_display_listening);
  RUN_TEST(test_wake_word_from_sleep_delivers_buffered_command_and_rearms_after_playback);
  RUN_TEST(test_wake_preparation_failure_cancels_and_ignores_late_ready);
  RUN_TEST(test_touch_remains_available_with_wake_word_enabled_or_unavailable);
  RUN_TEST(test_wake_word_rearms_when_cancelled_session_cleans_up_after_sleep);
  RUN_TEST(test_running_wake_microphone_without_frames_retries_across_rollover);
  RUN_TEST(test_wake_capture_progress_watchdog_starts_at_attachment);
  RUN_TEST(test_wake_monitor_starts_without_sdk_clean_and_recovers_to_tap_if_reload_fails);
  return UNITY_END();
}
