#include <unity.h>
#include <M5Unified.h>
#include <esp_heap_caps.h>
#include <cstdarg>
#include <cstdio>
#include <string>
#include <vector>

// Compile the production controller against boundary fixtures. The transport and
// renderer use their real declarations; only their hardware/RTOS methods differ.
#define TFT_WHITE 0xffff
#include "RobotController.h"

namespace
{
  struct SerialFixture
  {
    void printf(const char*, ...)
    {
    }
    void println(const char* = "")
    {
    }
    void print(const char*)
    {
    }
    void write(const uint8_t*, size_t)
    {
    }
  } Serial;

  bool gatewayReady = false;
  bool failAttachment = false;
  bool attached = false;
  RobotState displayed = RobotState::IDLE;
  std::vector<RobotState> displayedStates;
  std::vector<std::string> events;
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
RobotTranscription::Error RobotTranscription::startSession(RobotAudio& audio, uint32_t, uint32_t)
{
  requestedAudio = &audio;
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
  if (borrowed)
  {
    requestedAudio->releaseStream();
  }
  borrowed = false;
  attached = false;
  pending = false;
}
RobotTranscription::Error RobotTranscription::activeError() const
{
  return Error::NONE;
}
bool RobotTranscription::poll(Result&)
{
  return false;
}
const char* RobotTranscription::errorMessage(Error)
{
  return "fixture error";
}

void FaceRenderer::begin()
{
}
void FaceRenderer::update()
{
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
  displayed = RobotState::IDLE;
  displayedStates.clear();
  events.clear();
}
void tearDown()
{
}

void admitTap(RobotController& controller)
{
  controller.begin();
  M5.Touch.pressed = true;
  controller.update();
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

int main()
{
  UNITY_BEGIN();
  RUN_TEST(test_listening_and_watchdog_follow_successful_mic_start_and_attachment);
  RUN_TEST(test_microphone_and_attachment_failures_never_display_listening);
  return UNITY_END();
}
