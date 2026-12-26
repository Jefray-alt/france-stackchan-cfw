#pragma once

#include <cstdint>

enum class MascotState : uint8_t
{
  IDLE,
  LISTENING,
  THINKING,
  SPEAKING,
  HAPPY,
  SLEEPY,
  CONFUSED,
  SURPRISED,
  TOUCHED
};

struct MascotPose
{
  // Offsets use the 320 x 240 design coordinates. Rotation is in radians.
  float x = 0;
  float y = 0;
  float scaleX = 1;
  float scaleY = 1;
  float rotation = 0;
  float leftLobe = 0;
  float centerLobe = 0;
  float rightLobe = 0;
  float eyeWidth = 1;
  float eyeHeight = 1;
  float eyeX = 0;
  float eyeY = 0;
  float eyeCurve = 0;
  float blink = 0;
  float shadowSize = 1;
  float shadowOpacity = 1;
  float thoughtDots = 0;
  float excitement = 0;
  float excitementMotion = 0;
  float sleepSymbols = 0;
  float questionMark = 0;
};

// Time and all state requests are driven from the same caller's update loop.
class MascotAnimation
{
public:
  void begin(uint32_t seed);
  void update(float deltaTime);
  void setState(MascotState state);
  void playReaction(MascotState state, uint32_t durationMs);
  void setAudioAmplitude(float amplitude);
  void setSpeed(float speed);
  void onTouch();

  MascotState getState() const;
  MascotState persistentState() const { return persistent; }
  const MascotPose& pose() const { return current; }
  double animationTime() const { return clock; }

private:
  MascotState persistent = MascotState::IDLE;
  MascotState reaction = MascotState::IDLE;
  MascotPose current;
  double clock = 0;
  double persistentTime = 0;
  double reactionTime = 0;
  double reactionRemaining = 0;
  double blinkTime = 0;
  double blinkAt = 4.6;
  uint32_t randomState = 1;
  float audioAmplitude = 0;
  float envelope = 0;
  float speed = 1;

  double blinkInterval();
  void advance(float seconds);
  MascotPose target(MascotState state, double elapsed) const;
};
