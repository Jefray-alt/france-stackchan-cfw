#pragma once

#include "FaceRenderer.h"

class MascotPlayground
{
public:
  void begin();
  void update();

private:
  FaceRenderer face;
  char line[64]{};
  unsigned length = 0;
  bool droppingLine = false;
  bool demo = false;
  bool automaticAmplitude = true;
  unsigned selected = 0;
  unsigned frames = 0;
  uint32_t statsAt = 0;
  uint32_t demoAt = 0;
  uint32_t amplitudeAt = 0;
  uint32_t renderTotalUs = 0;
  uint32_t renderMaxUs = 0;

  void readSerial();
  void runCommand();
  void select(unsigned index);
  void next();
  void logStats(uint32_t now);
};
