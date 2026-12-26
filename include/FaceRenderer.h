#pragma once

#include <cstdint>
#include "CloudMascotRenderer.h"
#include "RobotState.h"

// Schedules the animation and submits its completed RGB565 strips to M5GFX.
class FaceRenderer
{
public:
  void begin();
  bool update();

  void setState(RobotState state);
  void setState(MascotState state);
  void playReaction(MascotState state, uint32_t durationMs);
  void setAudioAmplitude(float amplitude);
  void setSpeed(float speed);
  void onTouch();

  MascotState getState() const { return animation.getState(); }

private:
  static constexpr int kStripWidth = 320;
  static constexpr int kStripRows = 6;
  static constexpr uint32_t kFramePeriodUs = 1000000 / 30;

  MascotAnimation animation;
  CloudMascotRenderer renderer;
  alignas(4) uint16_t strip[kStripWidth * kStripRows];
  uint32_t frameAt = 0;
  uint32_t updatedAt = 0;
  float audioAmplitude = 0;

  void advance(uint32_t now);
  bool render();
};
