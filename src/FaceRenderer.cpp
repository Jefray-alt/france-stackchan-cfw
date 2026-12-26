#include "FaceRenderer.h"

#include <M5Unified.h>
#include <algorithm>
#include <esp_random.h>

void FaceRenderer::begin()
{
  M5.Display.setColorDepth(16);
  M5.Display.fillScreen(CloudMascotRenderer::backgroundColor());
  renderer.begin(M5.Display.width(), M5.Display.height());
  animation.begin(esp_random());
  audioAmplitude = 0;
  render();
  frameAt = updatedAt = micros();
}

void FaceRenderer::setState(RobotState state)
{
  switch (state)
  {
    case RobotState::IDLE: setState(MascotState::IDLE); break;
    case RobotState::LISTENING: setState(MascotState::LISTENING); break;
    case RobotState::THINKING: setState(MascotState::THINKING); break;
    case RobotState::SPEAKING: setState(MascotState::SPEAKING); break;
    case RobotState::SLEEPING: setState(MascotState::SLEEPY); break;
  }
}

void FaceRenderer::setState(MascotState state)
{
  advance(micros());
  animation.setState(state);
}

void FaceRenderer::playReaction(MascotState state, uint32_t durationMs)
{
  advance(micros());
  animation.playReaction(state, durationMs);
}

void FaceRenderer::setAudioAmplitude(float amplitude)
{
  if (amplitude == audioAmplitude)
  {
    return;
  }
  advance(micros());
  animation.setAudioAmplitude(amplitude);
  audioAmplitude = amplitude;
}

void FaceRenderer::setSpeed(float speed)
{
  advance(micros());
  animation.setSpeed(speed);
}

void FaceRenderer::onTouch()
{
  advance(micros());
  animation.onTouch();
}

void FaceRenderer::advance(uint32_t now)
{
  animation.update((now - updatedAt) / 1000000.0f);
  updatedAt = now;
}

bool FaceRenderer::update()
{
  const uint32_t now = micros();
  const uint32_t elapsed = now - frameAt;
  if (elapsed < kFramePeriodUs)
  {
    return false;
  }

  // Keep the fractional interval and skip any frames whose deadlines passed.
  frameAt += (elapsed / kFramePeriodUs) * kFramePeriodUs;
  advance(now);
  return render();
}

bool FaceRenderer::render()
{
  const auto bounds = renderer.prepareFrame(animation.pose(), animation.animationTime());
  if (bounds.left >= bounds.right || bounds.top >= bounds.bottom)
  {
    return false;
  }

  auto& display = M5.Display;
  display.startWrite();
  for (int left = bounds.left; left < bounds.right; left += kStripWidth)
  {
    const int width = std::min(kStripWidth, bounds.right - left);
    display.setAddrWindow(left, bounds.top, width, bounds.bottom - bounds.top);
    for (int top = bounds.top; top < bounds.bottom; top += kStripRows)
    {
      const int rows = std::min(kStripRows, bounds.bottom - top);
      for (int row = 0; row < rows; ++row)
      {
        renderer.drawRow(strip + row * width, left, top + row, width);
      }
      const int pixels = rows * width;
      for (int i = 0; i < pixels; ++i)
      {
        strip[i] = __builtin_bswap16(strip[i]);
      }
      // Use a single DMA-sized strip in panel byte order. M5GFX falls back to
      // synchronous writes on buses without DMA. Reuse starts after transfer.
      display.writePixelsDMA(strip, pixels, false);
      display.waitDMA();
    }
  }
  display.endWrite();
  return true;
}
