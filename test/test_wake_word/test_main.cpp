#include <unity.h>

#include "esp_wn_models.h"
#include "RobotWakeWord.h"

using Status = RobotWakeWord::Status;
using WakeNetFixture::state;

void setUp()
{
  state() = WakeNetFixture::State{};
}

void tearDown() {}

void test_phrase_selection_and_missing_model()
{
  RobotWakeWord detector;
  TEST_ASSERT_TRUE(detector.begin(nullptr) == Status::NOT_REQUESTED);
  TEST_ASSERT_TRUE(detector.begin("") == Status::NOT_REQUESTED);
  TEST_ASSERT_TRUE(detector.begin("Hey StackChan") == Status::UNSUPPORTED_PHRASE);
  state().present = false;
  TEST_ASSERT_TRUE(detector.begin("Hi StackChan") == Status::MODEL_UNAVAILABLE);
  state().present = true;
  state().header.fill(0xff);
  TEST_ASSERT_TRUE(detector.begin("Hi StackChan") == Status::MODEL_UNAVAILABLE);
  WakeNetFixture::installModel();
  state().header[112] = 0xff; // First offset byte of wn9_data overlaps the next file.
  TEST_ASSERT_TRUE(detector.begin("Hi StackChan") == Status::MODEL_UNAVAILABLE);
  TEST_ASSERT_EQUAL_UINT(0, state().loads);
  TEST_ASSERT_EQUAL_UINT(0, state().creates);
}

void test_stream_chunks_and_reset()
{
  WakeNetFixture::installModel();
  {
    RobotWakeWord detector;
    TEST_ASSERT_TRUE(detector.begin("Hi StackChan") == Status::READY);
    detector.reset();
    TEST_ASSERT_EQUAL_UINT(0, state().resets);
    TEST_ASSERT_EQUAL_UINT(1, state().creates);
    int16_t frames[640];
    for (int16_t sample = 0; sample < 640; ++sample)
    {
      frames[sample] = sample;
    }
    TEST_ASSERT_FALSE(detector.detect(frames, 320));
    TEST_ASSERT_EQUAL_UINT(0, state().detections);
    state().match = true;
    TEST_ASSERT_TRUE(detector.detect(frames + 320, 320));
    TEST_ASSERT_EQUAL_UINT(1, state().detections);
    TEST_ASSERT_EQUAL_INT16_ARRAY(frames, state().lastChunk.data(), 512);

    detector.reset();
    TEST_ASSERT_EQUAL_UINT(0, state().resets);
    TEST_ASSERT_EQUAL_UINT(1, state().destroys);
    TEST_ASSERT_EQUAL_UINT(2, state().creates);
    TEST_ASSERT_EQUAL_UINT(1, state().loads);
    TEST_ASSERT_FALSE(detector.detect(frames, 400));
    TEST_ASSERT_EQUAL_UINT(1, state().detections);
    TEST_ASSERT_FALSE(detector.detect(frames + 400, 112));
    TEST_ASSERT_EQUAL_UINT(2, state().detections);
    TEST_ASSERT_EQUAL_INT16_ARRAY(frames, state().lastChunk.data(), 512);
  }
  TEST_ASSERT_EQUAL_UINT(2, state().destroys);
  TEST_ASSERT_EQUAL_UINT(1, state().unloads);
}

void test_incompatible_model_releases_storage()
{
  WakeNetFixture::installModel();
  RobotWakeWord detector;
  state().channels = 2;
  TEST_ASSERT_TRUE(detector.begin("Hi StackChan") == Status::MODEL_INCOMPATIBLE);
  state().channels = 1;
  state().sampleRate = 8000;
  TEST_ASSERT_TRUE(detector.begin("Hi StackChan") == Status::MODEL_INCOMPATIBLE);
  TEST_ASSERT_EQUAL_UINT(2, state().destroys);
  TEST_ASSERT_EQUAL_UINT(2, state().unloads);
}

int main()
{
  UNITY_BEGIN();
  RUN_TEST(test_phrase_selection_and_missing_model);
  RUN_TEST(test_stream_chunks_and_reset);
  RUN_TEST(test_incompatible_model_releases_storage);
  return UNITY_END();
}
