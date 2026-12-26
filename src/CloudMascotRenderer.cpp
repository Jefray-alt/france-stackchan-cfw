#include "CloudMascotRenderer.h"

#include <algorithm>
#include <cmath>

namespace
{
  constexpr uint16_t rgb565(unsigned rgb)
  {
    return ((rgb >> 8) & 0xf800) | ((rgb >> 5) & 0x07e0) | ((rgb >> 3) & 0x001f);
  }

  constexpr uint16_t kOutline = rgb565(0xfff9f1);
  constexpr uint16_t kEyes = rgb565(0x19191e);
  constexpr uint16_t kShadow = rgb565(0x26242f);
  constexpr uint16_t kAccent = rgb565(0xe8c5ed);
  constexpr float kTau = 6.28318530718f;

  struct Point
  {
    float x;
    float y;
    float left = 0;
    float center = 0;
    float right = 0;
  };

  struct Cubic
  {
    Point controlA;
    Point controlB;
    Point end;
  };

  // One closed outline with two shoulders and a taller, off-center crown.
  // The last three point coordinates are weights for vertical lobe movement.
  const Point kStart{-10, -74, 0, 1, 0};
  const Cubic kCloud[] = {
    {{15, -75, 0, 1, 0}, {35, -63, 0, 0.8f, 0}, {45, -42, 0, 0.5f, 0}},
    {{48, -36, 0, 0.4f, 0}, {49, -28, 0, 0.2f, 0.3f}, {55, -31, 0, 0.1f, 0.6f}},
    {{82, -45, 0, 0, 1}, {105, -17, 0, 0, 1}, {104, 12, 0, 0, 0.65f}},
    {{103, 32, 0, 0, 0.4f}, {94, 47, 0, 0, 0.2f}, {82, 55}},
    {{63, 67}, {38, 71}, {8, 70}},
    {{-15, 69}, {-44, 70}, {-63, 64}},
    {{-86, 58}, {-104, 47, 0.25f}, {-104, 25, 0.55f}},
    {{-104, 2, 0.7f}, {-94, -21, 1}, {-73, -27, 1}},
    {{-62, -30, 1}, {-54, -27, 0.8f}, {-47, -25, 0.6f, 0.1f}},
    {{-43, -24, 0.5f, 0.1f}, {-42, -29, 0.2f, 0.4f}, {-40, -34, 0, 0.5f}},
    {{-33, -56, 0, 0.8f}, {-29, -73, 0, 1}, kStart}
  };

  float wave(double phase)
  {
    return static_cast<float>(std::sin(kTau * phase));
  }

  uint16_t mix565(uint16_t from, uint16_t to, int alpha)
  {
    const int red = (((from >> 11) * (256 - alpha) + (to >> 11) * alpha + 128) >> 8);
    const int green = ((((from >> 5) & 63) * (256 - alpha)
        + ((to >> 5) & 63) * alpha + 128) >> 8);
    const int blue = (((from & 31) * (256 - alpha) + (to & 31) * alpha + 128) >> 8);
    return (red << 11) | (green << 5) | blue;
  }

  void paintSpan(uint16_t* pixels, int x, int count, float left, float right, uint16_t color)
  {
    left = std::max(left, static_cast<float>(x));
    right = std::min(right, static_cast<float>(x + count));
    if (left >= right)
    {
      return;
    }

    // Blend only the fractional edges. The fully covered run is a single fill.
    const int leftPixel = static_cast<int>(left) - x;
    const int rightPixel = static_cast<int>(right) - x;
    if (leftPixel == rightPixel)
    {
      pixels[leftPixel] = mix565(pixels[leftPixel], color, (right - left) * 256);
      return;
    }
    pixels[leftPixel] = mix565(pixels[leftPixel], color, (x + leftPixel + 1 - left) * 256);
    std::fill(pixels + leftPixel + 1, pixels + rightPixel, color);
    if (rightPixel < count && right > x + rightPixel)
    {
      pixels[rightPixel] = mix565(pixels[rightPixel], color, (right - x - rightPixel) * 256);
    }
  }
}

void CloudMascotRenderer::begin(int displayWidth, int displayHeight)
{
  width = displayWidth;
  height = displayHeight;
  viewportScale = std::min(width / 320.0f, height / 240.0f);
  previous = {};

  struct Stop { int index; unsigned color; };
  const Stop stops[] = {{0, 0xfff8e9}, {94, 0xfff1e7}, {178, 0xe8c5ed}, {255, 0xa69aef}};
  for (size_t segment = 1; segment < sizeof(stops) / sizeof(stops[0]); ++segment)
  {
    const Stop from = stops[segment - 1];
    const Stop to = stops[segment];
    for (int index = from.index; index <= to.index; ++index)
    {
      const int span = to.index - from.index;
      const int part = index - from.index;
      unsigned rgb = 0;
      for (int shift = 16; shift >= 0; shift -= 8)
      {
        const unsigned a = (from.color >> shift) & 255;
        const unsigned b = (to.color >> shift) & 255;
        rgb |= ((a * (span - part) + b * part + span / 2) / span) << shift;
      }
      gradient[index] = rgb565(rgb);
    }
  }
}

CloudMascotRenderer::Bounds CloudMascotRenderer::prepareFrame(const MascotPose& pose, double time)
{
  const float originX = width * 0.5f + pose.x * viewportScale;
  const float originY = height * 0.5f + (pose.y - 7) * viewportScale;
  const float cosine = std::cos(pose.rotation);
  const float sine = std::sin(pose.rotation);
  const auto transform = [&](float x, float y) -> Point
  {
    x *= pose.scaleX * viewportScale;
    y *= pose.scaleY * viewportScale;
    return {originX + x * cosine - y * sine, originY + x * sine + y * cosine};
  };
  const auto deformY = [&](const auto& point)
  {
    return point.y + point.left * pose.leftLobe + point.center * pose.centerLobe
        + point.right * pose.rightLobe;
  };

  Bounds bounds{width, height, 0, 0};
  const auto cover = [&](Point point, float radius)
  {
    bounds.left = std::min(bounds.left, static_cast<int>(std::floor(point.x - radius)));
    bounds.top = std::min(bounds.top, static_cast<int>(std::floor(point.y - radius)));
    bounds.right = std::max(bounds.right, static_cast<int>(std::ceil(point.x + radius)));
    bounds.bottom = std::max(bounds.bottom, static_cast<int>(std::ceil(point.y + radius)));
  };
  const auto setPoint = [](auto& path, size_t index, Point point)
  {
    path.points[index] = point;
    path.top = index ? std::min(path.top, point.y) : point.y;
    path.bottom = index ? std::max(path.bottom, point.y) : point.y;
  };

  static_assert(sizeof(kCloud) / sizeof(kCloud[0]) == kCurveCount, "Update the path capacity");
  auto start = kStart;
  size_t index = 0;
  for (const auto& curve : kCloud)
  {
    const float y0 = deformY(start);
    const float y1 = deformY(curve.controlA);
    const float y2 = deformY(curve.controlB);
    const float y3 = deformY(curve.end);
    for (size_t step = 0; step < kStepsPerCurve; ++step, ++index)
    {
      const float t = step / static_cast<float>(kStepsPerCurve);
      const float rest = 1 - t;
      const float a = rest * rest * rest;
      const float b = 3 * rest * rest * t;
      const float c = 3 * rest * t * t;
      const float d = t * t * t;
      const float x = a * start.x + b * curve.controlA.x + c * curve.controlB.x + d * curve.end.x;
      const float y = a * y0 + b * y1 + c * y2 + d * y3;
      const Point outer = transform(x, y);
      setPoint(shell, index, outer);
      setPoint(filling, index, transform(0.985f * x, 0.980f * y));
      cover(outer, 1);
    }
    start = curve.end;
  }

  const float halfWidth = 7.5f * pose.eyeWidth;
  const float halfHeight = std::max(1.1f, 13.5f * pose.eyeHeight * (1 - 0.96f * pose.blink));
  const float radius = std::min(halfWidth, halfHeight);
  const float leftSide = halfWidth - radius;
  for (size_t eye = 0; eye < 2; ++eye)
  {
    const float eyeX = (eye == 0 ? -27 : 27) + pose.eyeX;
    const float eyeY = 10 + pose.eyeY;
    for (size_t step = 0; step <= kEyeSteps; ++step)
    {
      const float u = 2 * step / static_cast<float>(kEyeSteps) - 1;
      const float x = halfWidth * u;
      const float capX = std::max(0.0f, std::abs(x) - leftSide);
      const float reach = halfHeight - radius + std::sqrt(std::max(0.0f, radius * radius - capX * capX));
      const float bend = pose.eyeCurve * (8.5f * u * u - 3.0f);
      eyes[eye].points[step] = transform(eyeX + x, eyeY + bend - reach);
      eyes[eye].points[2 * kEyeSteps + 1 - step] = transform(eyeX + x, eyeY + bend + reach);
    }
    // The polygon is written from both ends, so compute its ordered bounds here.
    eyes[eye].top = eyes[eye].bottom = eyes[eye].points.front().y;
    for (const Point point : eyes[eye].points)
    {
      eyes[eye].top = std::min(eyes[eye].top, point.y);
      eyes[eye].bottom = std::max(eyes[eye].bottom, point.y);
    }
  }

  shadow = {width * 0.5f + pose.x * viewportScale * 0.30f, height * 0.5f + 87 * viewportScale};
  shadowWidth = 59 * viewportScale * pose.shadowSize;
  shadowHeight = 6 * viewportScale * pose.shadowSize;
  shadowOpacity = std::min(1.0f, pose.shadowOpacity);
  cover({shadow.x - shadowWidth, shadow.y - shadowHeight}, 1);
  cover({shadow.x + shadowWidth, shadow.y + shadowHeight}, 1);

  buildMarks(pose, time);
  for (size_t i = 0; i < markCount; ++i)
  {
    cover(marks[i].a, marks[i].radius + 1);
    cover(marks[i].b, marks[i].radius + 1);
  }

  bounds.left = std::max(0, bounds.left);
  bounds.top = std::max(0, bounds.top);
  bounds.right = std::min(width, bounds.right);
  bounds.bottom = std::min(height, bounds.bottom);
  Bounds dirty = bounds;
  if (previous.right > previous.left && previous.bottom > previous.top)
  {
    dirty.left = std::min(dirty.left, previous.left);
    dirty.top = std::min(dirty.top, previous.top);
    dirty.right = std::max(dirty.right, previous.right);
    dirty.bottom = std::max(dirty.bottom, previous.bottom);
  }
  previous = bounds;
  return dirty;
}

void CloudMascotRenderer::buildMarks(const MascotPose& pose, double time)
{
  markCount = 0;
  const float x = width * 0.5f + 0.78f * pose.x * viewportScale;
  const float y = height * 0.5f + 0.36f * pose.y * viewportScale;
  const auto mark = [&](float x0, float y0, float x1, float y1, float radius, float opacity)
  {
    marks[markCount++] = {{x + x0 * viewportScale, y + y0 * viewportScale},
        {x + x1 * viewportScale, y + y1 * viewportScale}, radius * viewportScale, opacity};
  };

  if (pose.thoughtDots > 0.02f)
  {
    for (int dot = 0; dot < 3; ++dot)
    {
      const float crest = std::max(0.0f, wave(1.31 * time - 0.17 * dot));
      const float dx = 16 * (dot - 1);
      const float dy = -97 - 6 * crest;
      mark(dx, dy, dx, dy, 2.5f + crest, pose.thoughtDots * (0.52f + 0.48f * crest));
    }
  }
  if (pose.excitement > 0.02f)
  {
    const float lift = 3 * wave(1.6 * time);
    const float opacity = pose.excitement * 0.82f;
    mark(-91, -42 + lift, -98, -48 + lift, 1.5f, opacity);
    mark(-83, -47 + lift, -86, -55 + lift, 1.5f, opacity);
    mark(91, -47 - lift, 97, -54 - lift, 1.5f, opacity);
  }
  if (pose.emphasis > 0.02f)
  {
    const float length = 5 + 6 * pose.emphasis + 2 * wave(2.8 * time);
    mark(-64, -76, -64 - length * 0.7f, -76 - length, 1.5f, pose.emphasis);
    mark(49, -78, 49 + length * 0.55f, -78 - length, 1.5f, pose.emphasis);
    mark(62, -69, 62 + length, -69 - length * 0.55f, 1.5f, pose.emphasis);
  }
}

template <size_t N>
void CloudMascotRenderer::drawPath(const Path<N>& path, uint16_t* pixels, int x, int y,
    int count, uint16_t color)
{
  const float scan = y + 0.5f;
  if (scan < path.top || scan >= path.bottom)
  {
    return;
  }

  float crossings[N];
  size_t crossingCount = 0;
  Point previousPoint = path.points.back();
  for (const Point point : path.points)
  {
    if ((point.y > scan) != (previousPoint.y > scan))
    {
      crossings[crossingCount++] = previousPoint.x
          + (scan - previousPoint.y) * (point.x - previousPoint.x) / (point.y - previousPoint.y);
    }
    previousPoint = point;
  }
  std::sort(crossings, crossings + crossingCount);
  for (size_t i = 1; i < crossingCount; i += 2)
  {
    paintSpan(pixels, x, count, crossings[i - 1], crossings[i], color);
  }
}

void CloudMascotRenderer::drawRow(uint16_t* pixels, int x, int y, int count) const
{
  std::fill_n(pixels, count, backgroundColor());
  const float scan = y + 0.5f;
  if (shadowHeight > 0 && std::abs(scan - shadow.y) < shadowHeight)
  {
    const float offset = (scan - shadow.y) / shadowHeight;
    const float reach = shadowWidth * std::sqrt(1 - offset * offset);
    const int shade = shadowOpacity * (1 - 0.48f * std::abs(offset)) * 256;
    paintSpan(pixels, x, count, shadow.x - reach, shadow.x + reach, mix565(backgroundColor(), kShadow, shade));
  }

  for (size_t i = 0; i < markCount; ++i)
  {
    const Mark& mark = marks[i];
    if (scan < std::min(mark.a.y, mark.b.y) - mark.radius
        || scan > std::max(mark.a.y, mark.b.y) + mark.radius)
    {
      continue;
    }
    const uint16_t color = mix565(backgroundColor(), kAccent, mark.opacity * 256);
    // Each short stroke is swept by overlapping discs. Compute its union first
    // so the stroke is painted once even where adjacent discs overlap.
    float left = mark.a.x + 20 * viewportScale;
    float right = mark.a.x - 20 * viewportScale;
    constexpr int samples = 12;
    for (int step = 0; step <= samples; ++step)
    {
      const float fraction = step / static_cast<float>(samples);
      const float dy = scan - (mark.a.y + (mark.b.y - mark.a.y) * fraction);
      if (std::abs(dy) < mark.radius)
      {
        const float reach = std::sqrt(mark.radius * mark.radius - dy * dy);
        const float cx = mark.a.x + (mark.b.x - mark.a.x) * fraction;
        left = std::min(left, cx - reach);
        right = std::max(right, cx + reach);
      }
    }
    paintSpan(pixels, x, count, left, right, color);
  }

  if (scan >= shell.top && scan < shell.bottom)
  {
    const float depth = (scan - shell.top) / (shell.bottom - shell.top);
    const int shade = static_cast<int>(255 * depth + 0.5f);
    drawPath(shell, pixels, x, y, count, kOutline);
    drawPath(filling, pixels, x, y, count, gradient[shade]);
    for (const auto& eye : eyes)
    {
      drawPath(eye, pixels, x, y, count, kEyes);
    }
  }
}
