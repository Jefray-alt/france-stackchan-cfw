#include <cmath>
#include <initializer_list>
#include <limits>
#include <unity.h>

#include "CloudMascotRenderer.h"
#include "MascotAnimation.h"

void setUp() {}
void tearDown() {}

namespace
{
  void advance(MascotAnimation& animation, int frames, float step = 1.0f / 60)
  {
    for (int i = 0; i < frames; ++i)
    {
      animation.update(step);
    }
  }

  void test_touch_expires_to_latest_persistent_state()
  {
    MascotAnimation animation;
    animation.setState(MascotState::LISTENING);
    animation.onTouch();
    advance(animation, 30);
    animation.setState(MascotState::THINKING);
    animation.update(1.19f);
    TEST_ASSERT_TRUE(animation.getState() == MascotState::TOUCHED);
    animation.update(0.011f);
    TEST_ASSERT_TRUE(animation.getState() == MascotState::THINKING);
  }

  void test_expiry_uses_wall_time_at_both_speed_extremes()
  {
    for (float speed : {0.25f, 3.0f})
    {
      MascotAnimation animation;
      animation.setSpeed(speed);
      animation.playReaction(MascotState::HAPPY, 500);
      animation.update(0.49f);
      TEST_ASSERT_TRUE(animation.getState() == MascotState::HAPPY);
      animation.update(0.02f);
      TEST_ASSERT_TRUE(animation.getState() == MascotState::IDLE);
    }
  }

  void test_touch_smiles_then_reveals_listening_before_expiry()
  {
    MascotAnimation animation;
    animation.onTouch();
    advance(animation, 12);
    TEST_ASSERT_GREATER_THAN_FLOAT(0.6f, animation.pose().eyeCurve);
    animation.setState(MascotState::LISTENING);
    advance(animation, 45);
    TEST_ASSERT_TRUE(animation.getState() == MascotState::TOUCHED);
    TEST_ASSERT_FLOAT_WITHIN(0.05f, 0, animation.pose().eyeCurve);
    TEST_ASSERT_GREATER_THAN_FLOAT(1.06f, animation.pose().eyeHeight);
  }

  void test_interruptions_preserve_pose_and_keep_the_new_reaction()
  {
    MascotAnimation animation;
    animation.setState(MascotState::SLEEPY);
    advance(animation, 120);
    TEST_ASSERT_LESS_THAN_FLOAT(-0.4f, animation.pose().eyeCurve);
    animation.onTouch();
    advance(animation, 22);
    const auto before = animation.pose();
    animation.playReaction(MascotState::SURPRISED, 900);
    TEST_ASSERT_EQUAL_FLOAT(before.scaleY, animation.pose().scaleY);
    TEST_ASSERT_EQUAL_FLOAT(before.eyeCurve, animation.pose().eyeCurve);
    animation.update(0.001f);
    TEST_ASSERT_FLOAT_WITHIN(0.02f, before.scaleY, animation.pose().scaleY);
    TEST_ASSERT_FLOAT_WITHIN(0.03f, before.eyeCurve, animation.pose().eyeCurve);
    advance(animation, 55);
    TEST_ASSERT_TRUE(animation.getState() == MascotState::SLEEPY);
  }

  void test_repeated_persistent_requests_preserve_phase()
  {
    MascotAnimation repeated;
    MascotAnimation control;
    control.setState(MascotState::SURPRISED);
    for (int i = 0; i < 120; ++i)
    {
      repeated.setState(MascotState::SURPRISED);
      repeated.update(1.0f / 60);
      control.update(1.0f / 60);
      TEST_ASSERT_EQUAL_FLOAT(control.pose().y, repeated.pose().y);
    }
  }

  void test_speaking_amplitude_clamps_and_changes_pose()
  {
    MascotAnimation quiet;
    MascotAnimation loud;
    MascotAnimation max;
    quiet.setState(MascotState::SPEAKING);
    loud.setState(MascotState::SPEAKING);
    max.setState(MascotState::SPEAKING);
    quiet.setAudioAmplitude(-1);
    loud.setAudioAmplitude(4);
    max.setAudioAmplitude(1);
    advance(quiet, 40);
    advance(loud, 40);
    advance(max, 40);
    TEST_ASSERT_EQUAL_FLOAT(max.pose().scaleY, loud.pose().scaleY);
    TEST_ASSERT_TRUE(std::abs(loud.pose().scaleY - quiet.pose().scaleY) > 0.04f);
    loud.setAudioAmplitude(std::numeric_limits<float>::quiet_NaN());
    advance(loud, 60);
    advance(quiet, 60);
    TEST_ASSERT_FLOAT_WITHIN(0.001f, quiet.pose().scaleY, loud.pose().scaleY);
  }

  void test_interpolation_tracks_elapsed_time()
  {
    MascotAnimation at30;
    MascotAnimation at60;
    at30.setState(MascotState::LISTENING);
    at60.setState(MascotState::LISTENING);
    advance(at30, 4, 1.0f / 30);
    advance(at60, 8);
    TEST_ASSERT_FLOAT_WITHIN(0.0001f, at30.pose().eyeWidth, at60.pose().eyeWidth);
    TEST_ASSERT_FLOAT_WITHIN(0.1f, at30.pose().y, at60.pose().y);
  }

  void test_idle_blinks_have_variable_three_to_six_second_intervals()
  {
    MascotAnimation animation;
    animation.begin(1234);
    int lastBlink = 0;
    int previousGap = 0;
    int count = 0;
    bool varied = false;
    bool wasBlinking = false;
    for (int frame = 1; frame <= 4500; ++frame)
    {
      animation.update(0.01f);
      const bool blinking = animation.pose().blink > 0.25f;
      if (blinking && !wasBlinking)
      {
        const int gap = frame - lastBlink;
        TEST_ASSERT_INT_WITHIN(154, 450, gap);
        varied |= count > 0 && gap != previousGap;
        ++count;
        lastBlink = frame;
        previousGap = gap;
      }
      wasBlinking = blinking;
    }
    TEST_ASSERT_GREATER_OR_EQUAL_INT(7, count);
    TEST_ASSERT_TRUE(varied);
  }

  void test_neutral_cloud_has_two_eyes_and_the_requested_scale()
  {
    CloudMascotRenderer renderer;
    renderer.begin(320, 240);
    const auto bounds = renderer.prepareFrame(MascotPose{}, 0);
    TEST_ASSERT_INT_WITHIN(6, 208, bounds.right - bounds.left);
    TEST_ASSERT_INT_WITHIN(5, 39, bounds.top);

    uint16_t pixels[320];
    constexpr uint16_t darkEyes = 0x18c3;
    renderer.drawRow(pixels, 0, 123, 320);
    TEST_ASSERT_EQUAL_HEX16(darkEyes, pixels[133]);
    TEST_ASSERT_EQUAL_HEX16(darkEyes, pixels[187]);
    TEST_ASSERT_NOT_EQUAL(darkEyes, pixels[160]);
    const uint16_t faceColor = pixels[160];
    renderer.drawRow(pixels, 0, 147, 320);
    TEST_ASSERT_NOT_EQUAL(darkEyes, pixels[160]);
    TEST_ASSERT_NOT_EQUAL(faceColor, pixels[160]);

    renderer.drawRow(pixels, 0, 179, 320);
    TEST_ASSERT_NOT_EQUAL(CloudMascotRenderer::backgroundColor(), pixels[160]);
    renderer.drawRow(pixels, 0, 190, 320);
    TEST_ASSERT_EQUAL_HEX16(CloudMascotRenderer::backgroundColor(), pixels[160]);
  }

  void test_dirty_region_includes_the_previous_pose_and_clips_to_the_panel()
  {
    CloudMascotRenderer renderer;
    renderer.begin(240, 320);
    MascotPose pose;
    pose.x = -35;
    const auto first = renderer.prepareFrame(pose, 0);
    pose.x = 115;
    const auto dirty = renderer.prepareFrame(pose, 0.1);
    TEST_ASSERT_EQUAL_INT(first.left, dirty.left);
    TEST_ASSERT_EQUAL_INT(240, dirty.right);
    uint16_t pixels[24];
    renderer.drawRow(pixels, first.left, 168, 24);
    for (const auto pixel : pixels)
    {
      TEST_ASSERT_EQUAL_HEX16(CloudMascotRenderer::backgroundColor(), pixel);
    }
  }
}

int main()
{
  UNITY_BEGIN();
  RUN_TEST(test_touch_expires_to_latest_persistent_state);
  RUN_TEST(test_expiry_uses_wall_time_at_both_speed_extremes);
  RUN_TEST(test_touch_smiles_then_reveals_listening_before_expiry);
  RUN_TEST(test_interruptions_preserve_pose_and_keep_the_new_reaction);
  RUN_TEST(test_repeated_persistent_requests_preserve_phase);
  RUN_TEST(test_speaking_amplitude_clamps_and_changes_pose);
  RUN_TEST(test_interpolation_tracks_elapsed_time);
  RUN_TEST(test_idle_blinks_have_variable_three_to_six_second_intervals);
  RUN_TEST(test_neutral_cloud_has_two_eyes_and_the_requested_scale);
  RUN_TEST(test_dirty_region_includes_the_previous_pose_and_clips_to_the_panel);
  return UNITY_END();
}
