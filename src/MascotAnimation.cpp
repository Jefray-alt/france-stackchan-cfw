#include "MascotAnimation.h"

#include <algorithm>
#include <cmath>

namespace
{
  constexpr double kTau = 6.283185307179586;
  constexpr double kBlinkDuration = 0.19;
  constexpr uint32_t kTouchDurationMs = 1700;

  float wave(double time, double frequency)
  {
    return static_cast<float>(std::sin(kTau * frequency * time));
  }

  float smooth(float value)
  {
    const float t = std::max(0.0f, std::min(value, 1.0f));
    return t * t * (3 - 2 * t);
  }

  float blendWeight(float rate, float seconds)
  {
    return 1 - std::exp(-rate * seconds);
  }

  constexpr float MascotPose::* kBlendedProperties[] = {
    &MascotPose::x, &MascotPose::y, &MascotPose::scaleX, &MascotPose::scaleY,
    &MascotPose::rotation, &MascotPose::leftLobe, &MascotPose::centerLobe,
    &MascotPose::rightLobe, &MascotPose::eyeWidth, &MascotPose::eyeHeight,
    &MascotPose::eyeX, &MascotPose::eyeY, &MascotPose::eyeCurve,
    &MascotPose::shadowSize, &MascotPose::shadowOpacity, &MascotPose::thoughtDots,
    &MascotPose::excitement, &MascotPose::excitementMotion,
    &MascotPose::sleepSymbols, &MascotPose::questionMark
  };
}

void MascotAnimation::begin(uint32_t seed)
{
  *this = MascotAnimation{};
  randomState = seed ? seed : 1;
  blinkAt = blinkInterval();
}

void MascotAnimation::setState(MascotState state)
{
  if (state == MascotState::TOUCHED)
  {
    if (getState() != MascotState::TOUCHED)
    {
      onTouch();
    }
  }
  else if (state != persistent)
  {
    persistent = state;
    persistentTime = 0;
  }
}

void MascotAnimation::playReaction(MascotState state, uint32_t durationMs)
{
  if (durationMs)
  {
    reaction = state;
    reactionTime = 0;
    reactionRemaining = durationMs / 1000.0;
  }
}

void MascotAnimation::onTouch()
{
  playReaction(MascotState::TOUCHED, kTouchDurationMs);
}

MascotState MascotAnimation::getState() const
{
  return reactionRemaining > 0 ? reaction : persistent;
}

void MascotAnimation::setAudioAmplitude(float amplitude)
{
  audioAmplitude = std::isnan(amplitude) ? 0 : std::max(0.0f, std::min(amplitude, 1.0f));
}

void MascotAnimation::setSpeed(float value)
{
  if (std::isfinite(value))
  {
    speed = std::max(0.25f, std::min(value, 3.0f));
  }
}

void MascotAnimation::update(float deltaTime)
{
  if (!std::isfinite(deltaTime) || deltaTime <= 0)
  {
    return;
  }

  // Integrate each side of the expiry with its own target, even on a late frame.
  double remaining = deltaTime;
  if (reactionRemaining > 0)
  {
    const double slice = std::min(remaining, reactionRemaining);
    advance(static_cast<float>(slice));
    reactionRemaining -= slice;
    remaining -= slice;
    if (reactionRemaining < 0.000001)
    {
      reactionRemaining = 0;
    }
  }
  if (remaining > 0)
  {
    advance(static_cast<float>(remaining));
  }
}

void MascotAnimation::advance(float seconds)
{
  const double animationStep = static_cast<double>(seconds) * speed;
  const MascotState state = getState();
  clock += animationStep;
  persistentTime += animationStep;
  if (reactionRemaining > 0)
  {
    reactionTime += animationStep;
  }

  float blink = 0;
  if (state == MascotState::IDLE)
  {
    blinkTime += animationStep;
    if (blinkTime >= blinkAt + kBlinkDuration)
    {
      blinkAt += blinkInterval();
      if (blinkTime >= blinkAt)
      {
        // A paused loop can miss blinks. Schedule the next one from now.
        blinkAt = blinkTime + blinkInterval();
      }
    }
    const float phase = static_cast<float>(blinkTime - blinkAt);
    blink = smooth(phase / 0.065f) * (1 - smooth((phase - 0.08f) / 0.11f));
  }

  envelope += (audioAmplitude - envelope) * blendWeight(audioAmplitude > envelope ? 21 : 8, seconds);
  const auto destination = target(state, reactionRemaining > 0 ? reactionTime : persistentTime);
  const float blend = blendWeight(13, seconds);
  for (auto member : kBlendedProperties)
  {
    current.*member += (destination.*member - current.*member) * blend;
  }
  current.blink += (blink - current.blink) * blendWeight(55, seconds);
}

double MascotAnimation::blinkInterval()
{
  // Small local PRNG, seeded from the device. Host tests can use a fixed seed.
  randomState ^= randomState << 13;
  randomState ^= randomState >> 17;
  randomState ^= randomState << 5;
  return 3.0 + (randomState >> 8) * (3.0 / 16777216.0);
}

MascotPose MascotAnimation::target(MascotState state, double elapsed) const
{
  MascotPose pose;
  const bool touched = state == MascotState::TOUCHED;
  const double stateTime = touched ? persistentTime : elapsed;
  const float breath = wave(clock, 0.42);
  pose.y = -3.5f * wave(clock, 0.34);
  pose.scaleX += 0.012f * breath;
  pose.scaleY -= 0.016f * breath;
  pose.centerLobe = 1.5f * breath;
  pose.leftLobe = wave(clock + 0.36, 0.42);
  pose.rightLobe = wave(clock - 0.20, 0.42);

  switch (touched ? persistent : state)
  {
    case MascotState::IDLE:
    {
      const float glance = (wave(clock, 0.16) + 1) * 0.5f;
      pose.eyeX = 4 * glance * glance * glance * wave(clock + 0.4, 0.12);
      pose.eyeY = 0.8f * wave(clock, 0.24);
      break;
    }
    case MascotState::LISTENING:
      pose.y -= 10;
      pose.scaleX -= 0.055f;
      pose.scaleY += 0.09f;
      pose.eyeWidth = 1.22f;
      pose.eyeHeight = 1.12f;
      pose.eyeY = -2;
      pose.excitement = 0.58f;
      pose.excitementMotion = 0.25f;
      break;
    case MascotState::THINKING:
      pose.x = 9 * wave(clock, 0.37);
      pose.rotation = 0.08f * wave(clock + 0.12, 0.37);
      pose.eyeX = 9 * wave(clock + 0.14, 0.55);
      pose.eyeY = -5;
      pose.eyeHeight = 0.82f;
      pose.thoughtDots = 1;
      break;
    case MascotState::SPEAKING:
    {
      const float rhythm = wave(clock, 1.8);
      const float pulse = 0.018f * rhythm + envelope * (0.12f + 0.05f * rhythm);
      pose.y -= 27 * pulse;
      pose.scaleX -= 0.66f * pulse;
      pose.scaleY += pulse;
      pose.leftLobe += 5 * pulse * wave(clock, 2);
      pose.rightLobe -= 6 * pulse * wave(clock, 2);
      pose.eyeHeight = 1 + 1.3f * pulse;
      pose.eyeX = 2.5f * wave(clock, 0.31);
      pose.excitement = 0.52f + 0.48f * envelope;
      pose.excitementMotion = 0.20f + 0.60f * envelope;
      break;
    }
    case MascotState::HAPPY:
    {
      const float bounce = wave(stateTime, 1.26);
      pose.y -= 17 * std::max(0.0f, bounce);
      pose.scaleX -= 0.09f * bounce;
      pose.scaleY += 0.11f * bounce;
      pose.leftLobe -= 4 * bounce;
      pose.rightLobe += 3 * bounce;
      pose.eyeWidth = 1.6f;
      pose.eyeHeight = 0.22f;
      pose.eyeCurve = 1;
      pose.excitement = 1;
      pose.excitementMotion = 1;
      break;
    }
    case MascotState::SLEEPY:
    {
      const float settle = smooth(static_cast<float>(stateTime) / 1.35f);
      const float slowBreath = wave(clock, 0.24);
      pose.y = 22 * settle + 1.6f * slowBreath;
      pose.scaleX = 1 + 0.13f * settle + 0.02f * slowBreath;
      pose.scaleY = 1 - 0.19f * settle - 0.016f * slowBreath;
      pose.centerLobe -= 3 * settle;
      pose.eyeWidth = 1 + 0.36f * settle;
      pose.eyeHeight = 1 - 0.83f * settle;
      pose.eyeCurve = -0.66f * settle;
      pose.sleepSymbols = 1;
      break;
    }
    case MascotState::CONFUSED:
    {
      const float tilt = wave(stateTime + 0.22, 0.54);
      pose.rotation = 0.14f * tilt;
      pose.x = 4 * tilt;
      pose.eyeX = 9 * tilt;
      pose.eyeY = -2;
      pose.eyeHeight = 0.58f;
      pose.eyeWidth = 0.95f;
      pose.leftLobe += 2 * tilt;
      pose.rightLobe -= 2 * tilt;
      pose.questionMark = 1;
      break;
    }
    case MascotState::SURPRISED:
    {
      const float time = static_cast<float>(stateTime);
      const float jump = smooth(time / 0.12f) * std::exp(-2.7f * time);
      pose.y -= 25 * jump + 3;
      pose.scaleX -= 0.09f * jump;
      pose.scaleY += 0.23f * jump;
      pose.eyeWidth = 1.36f + 0.67f * jump;
      pose.eyeHeight = 1.1f + 0.46f * jump;
      pose.excitement = std::min(1.0f, 0.49f + 0.88f * jump);
      pose.excitementMotion = 0.26f;
      break;
    }
    case MascotState::TOUCHED:
      break; // Touch is layered over the current persistent pose below.
  }

  if (touched)
  {
    const float decay = static_cast<float>(std::exp(-2.15 * elapsed));
    const float wobble = wave(elapsed, 3.5);
    pose.rotation += 0.16f * decay * wave(elapsed, 2.55);
    pose.y -= 12 * decay * wobble;
    pose.scaleX += 0.24f * decay * wobble;
    pose.scaleY -= 0.23f * decay * wobble;
    pose.leftLobe += 10 * decay * wave(elapsed - 0.08, 3.5);
    pose.centerLobe += 7 * decay * wobble;
    pose.rightLobe += 8 * decay * wave(elapsed + 0.08, 3.5);
    // Reveal listening and other persistent cues while the last wobble settles.
    const float smile = 1 - smooth((static_cast<float>(elapsed) - 0.25f) / 0.44f);
    pose.eyeWidth += (1.52f - pose.eyeWidth) * smile;
    pose.eyeHeight += (0.25f - pose.eyeHeight) * smile;
    pose.eyeCurve += (0.92f - pose.eyeCurve) * smile;
    const float burst = 1 - smooth((static_cast<float>(elapsed) - 0.09f) / 0.73f);
    pose.excitement += (1 - pose.excitement) * burst;
    pose.excitementMotion += (1.4f - pose.excitementMotion) * burst;
    pose.sleepSymbols *= 1 - burst;
    pose.questionMark *= 1 - burst;
  }

  pose.shadowSize = 1 + 0.007f * pose.y;
  pose.shadowOpacity = 1 + 0.009f * pose.y;
  return pose;
}
