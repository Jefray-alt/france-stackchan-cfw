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

  struct Transform
  {
    Point origin;
    float scaleX;
    float scaleY;
    float cosine;
    float sine;

    Point operator()(float x, float y) const;
  };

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
    uint16_t color;
  };

  static constexpr size_t kCurveCount = 11;
  static constexpr size_t kStepsPerCurve = 8;
  static constexpr size_t kEyeSteps = 16;
  Path<kCurveCount * kStepsPerCurve> shell;
  Path<kCurveCount * kStepsPerCurve> filling;
  Path<2 * (kEyeSteps + 1)> eyes[2];
  // Three thought dots, three rays, three 3-stroke Zs, and a 7-stroke question mark.
  std::array<Mark, 22> marks;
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

  void buildMarks(const MascotPose& pose, const Transform& transform, double time);
  void addMark(Point a, Point b, float radius, uint16_t color, float opacity);
  void fitMarks(size_t first);

  template <size_t N>
  static void drawPath(const Path<N>& path, uint16_t* pixels, int x, int y,
      int count, uint16_t color);
};
