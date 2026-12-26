#pragma once

#include <array>
#include <stddef.h>
#include <cstdint>
#include "MascotAnimation.h"

// Builds RGB565 rows for the display adapter. Coordinates use half-open bounds.
class CloudMascotRenderer
{
public:
  struct Bounds
  {
    int left = 0;
    int top = 0;
    int right = 0;
    int bottom = 0;
  };

  void begin(int width, int height);
  Bounds prepareFrame(const MascotPose& pose, double time);
  void drawRow(uint16_t* pixels, int x, int y, int count) const;

  static constexpr uint16_t backgroundColor() { return 0x1082; } // #121216

private:
  struct Point { float x; float y; };

  template <size_t N>
  struct Path
  {
    std::array<Point, N> points;
    float top;
    float bottom;
  };

  struct Mark
  {
    Point a;
    Point b;
    float radius;
    float opacity;
  };

  static constexpr size_t kCurveCount = 11;
  static constexpr size_t kStepsPerCurve = 8;
  static constexpr size_t kEyeSteps = 16;
  Path<kCurveCount * kStepsPerCurve> shell;
  Path<kCurveCount * kStepsPerCurve> filling;
  Path<2 * (kEyeSteps + 1)> eyes[2];
  std::array<Mark, 9> marks;
  size_t markCount = 0;
  std::array<uint16_t, 256> gradient;
  Point shadow;
  float shadowWidth = 0;
  float shadowHeight = 0;
  float shadowOpacity = 0;
  float viewportScale = 1;
  int width = 0;
  int height = 0;
  Bounds previous;

  void buildMarks(const MascotPose& pose, double time);

  template <size_t N>
  static void drawPath(const Path<N>& path, uint16_t* pixels, int x, int y,
      int count, uint16_t color);
};
