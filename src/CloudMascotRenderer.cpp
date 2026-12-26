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
  constexpr uint16_t kCream = rgb565(0xfff1e7);
  constexpr float kTau = 6.28318530718f;
  constexpr float kVisibleOpacity = 1.0f / 256;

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

  float ease(float value)
  {
    const float t = std::max(0.0f, std::min(value, 1.0f));
    return t * t * (3 - 2 * t);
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

CloudMascotRenderer::Point CloudMascotRenderer::Transform::operator()(float x, float y) const
{
  x *= scaleX;
  y *= scaleY;
  return {origin.x + x * cosine - y * sine, origin.y + x * sine + y * cosine};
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
  const Transform transform{{width * 0.5f + pose.x * viewportScale,
      height * 0.5f + (pose.y - 7) * viewportScale},
      pose.scaleX * viewportScale, pose.scaleY * viewportScale,
      std::cos(pose.rotation), std::sin(pose.rotation)};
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

  buildMarks(pose, transform, time);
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

void CloudMascotRenderer::addMark(Point a, Point b, float radius, uint16_t color, float opacity)
{
  const uint16_t shaded = mix565(backgroundColor(), color, opacity * 256);
  if (shaded != backgroundColor())
  {
    marks[markCount++] = {a, b, radius, shaded};
  }
}

void CloudMascotRenderer::fitMarks(size_t first)
{
  if (first == markCount)
  {
    return;
  }

  float left = width, top = height, right = 0, bottom = 0;
  for (size_t i = first; i < markCount; ++i)
  {
    const Mark& mark = marks[i];
    left = std::min(left, std::min(mark.a.x, mark.b.x) - mark.radius);
    top = std::min(top, std::min(mark.a.y, mark.b.y) - mark.radius);
    right = std::max(right, std::max(mark.a.x, mark.b.x) + mark.radius);
    bottom = std::max(bottom, std::max(mark.a.y, mark.b.y) + mark.radius);
  }
  const float dx = std::max(0.0f, 1 - left) - std::max(0.0f, right - (width - 1));
  const float dy = std::max(0.0f, 1 - top) - std::max(0.0f, bottom - (height - 1));
  for (size_t i = first; i < markCount; ++i)
  {
    marks[i].a.x += dx;
    marks[i].a.y += dy;
    marks[i].b.x += dx;
    marks[i].b.y += dy;
  }
}

void CloudMascotRenderer::buildMarks(const MascotPose& pose, const Transform& transform, double time)
{
  markCount = 0;
  const float scale = (transform.scaleX + transform.scaleY) * 0.5f;

  if (pose.thoughtDots >= kVisibleOpacity)
  {
    for (int dot = 0; dot < 3; ++dot)
    {
      const float crest = std::max(0.0f, wave(1.31 * time - 0.17 * dot));
      const Point center = transform(16 * (dot - 1), -90 - 6 * crest);
      addMark(center, center, (2.5f + crest) * scale, kAccent,
          pose.thoughtDots * (0.52f + 0.48f * crest));
    }
    fitMarks(0);
  }

  if (pose.excitement >= kVisibleOpacity)
  {
    const size_t first = markCount;
    constexpr Point rays[] = {{0.17f, -0.985f}, {0.54f, -0.84f}, {0.84f, -0.54f}};
    const float anchorY = -51 + 0.6f * pose.rightLobe;
    for (size_t i = 0; i < sizeof(rays) / sizeof(rays[0]); ++i)
    {
      const float stagger = 0.13f * i;
      const float strength = ease((pose.excitement - stagger) / (1 - stagger));
      const float pulse = pose.excitementMotion * wave(1.65 * time - stagger);
      const float start = 12 + 7 * strength + 1.6f * pulse;
      const float end = start + 5 + 5 * strength + 1.7f * pulse;
      const Point ray = rays[i];
      addMark(transform(76 + start * ray.x, anchorY + start * ray.y),
          transform(76 + end * ray.x, anchorY + end * ray.y),
          1.55f * scale, kCream, strength);
    }
    fitMarks(first);
  }

  // Scale line glyphs about their own centers and keep them upright as the cloud tilts.
  const auto glyph = [&](const auto& points, Point center, float size, float opacity)
  {
    const auto place = [&](Point point) -> Point
    {
      return {center.x + size * point.x, center.y + size * point.y};
    };
    for (size_t i = 1; i < sizeof(points) / sizeof(points[0]); ++i)
    {
      addMark(place(points[i - 1]), place(points[i]), size * 0.08f, kCream, opacity);
    }
  };

  if (pose.sleepSymbols >= kVisibleOpacity)
  {
    constexpr double kSleepCycleSeconds = 3.0;
    constexpr Point z[] = {{-0.35f, -0.4f}, {0.35f, -0.4f},
        {-0.35f, 0.4f}, {0.35f, 0.4f}};
    for (int i = 0; i < 3; ++i)
    {
      // All three Zs travel the same path, one third of a cycle apart.
      const float phase = std::fmod(time / kSleepCycleSeconds + i / 3.0, 1.0);
      const float fade = ease(phase / 0.13f) * (1 - ease((phase - 0.72f) / 0.28f));
      const Point center = transform(76 + 50 * phase, -49 - 55 * phase);
      const float size = (7 + 14 * phase) * scale;
      const size_t first = markCount;
      glyph(z, center, size, pose.sleepSymbols * fade);
      fitMarks(first);
    }
  }

  if (pose.questionMark >= kVisibleOpacity)
  {
    const size_t first = markCount;
    constexpr Point hook[] = {{-0.29f, -0.27f}, {-0.17f, -0.43f}, {0.12f, -0.48f},
        {0.30f, -0.32f}, {0.26f, -0.13f}, {0.02f, 0.04f}, {0, 0.17f}};
    const Point center = transform(98 + 2 * wave(0.46 * time + 0.25), -65 - 4 * wave(0.46 * time));
    const float size = 22 * scale;
    glyph(hook, center, size, pose.questionMark);
    const Point dot{center.x, center.y + 0.42f * size};
    addMark(dot, dot, size * 0.08f, kCream, pose.questionMark);
    fitMarks(first);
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
    // Each short stroke is swept by overlapping discs. Compute its union first
    // so the stroke is painted once even where adjacent discs overlap.
    float left = width;
    float right = 0;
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
    paintSpan(pixels, x, count, left, right, mark.color);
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
