#include "MascotPlayground.h"

#include <Arduino.h>
#include <M5Unified.h>
#include <algorithm>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <esp_heap_caps.h>

namespace
{
  struct StateEntry
  {
    const char* name;
    MascotState state;
  };

  constexpr StateEntry kStates[] = {
    {"idle", MascotState::IDLE}, {"listening", MascotState::LISTENING},
    {"thinking", MascotState::THINKING}, {"speaking", MascotState::SPEAKING},
    {"happy", MascotState::HAPPY}, {"sleepy", MascotState::SLEEPY},
    {"confused", MascotState::CONFUSED}, {"surprised", MascotState::SURPRISED},
    {"touched", MascotState::TOUCHED}
  };
  constexpr unsigned kStateCount = sizeof(kStates) / sizeof(kStates[0]);
  constexpr uint32_t kDemoDwellMs = 3200;
  constexpr uint32_t kStatsIntervalMs = 5000;
  constexpr uint32_t kSampleIntervalMs = 20;

  int stateIndex(const char* name)
  {
    if (name)
    {
      for (unsigned i = 0; i < kStateCount; ++i)
      {
        if (std::strcmp(name, kStates[i].name) == 0)
        {
          return i;
        }
      }
    }
    return -1;
  }

  bool readNumber(const char* text, float& value)
  {
    if (!text)
    {
      return false;
    }
    char* end = nullptr;
    value = std::strtof(text, &end);
    return end != text && *end == '\0' && std::isfinite(value);
  }

  bool readDuration(const char* text, uint32_t& duration)
  {
    if (!text)
    {
      return true;
    }
    if (*text < '0' || *text > '9')
    {
      return false;
    }
    char* end = nullptr;
    errno = 0;
    const unsigned long value = std::strtoul(text, &end, 10);
    duration = static_cast<uint32_t>(value);
    return *end == '\0' && value > 0 && value == duration && errno != ERANGE;
  }

  void printHelp()
  {
    Serial.println("Tap the cloud to wobble or the bottom fifth of the screen to advance.");
    Serial.println("state <idle|listening|thinking|speaking|happy|sleepy|confused|surprised|touched>");
    Serial.println("next | demo | react <state> [ms] | speed <0.25..3> | amplitude <0..1|auto> | info | help");
  }

  void printDeviceInfo()
  {
    Serial.printf("display=%dx%d flash=%lu psram=%lu (bytes)\n",
        static_cast<int>(M5.Display.width()), static_cast<int>(M5.Display.height()),
        static_cast<unsigned long>(ESP.getFlashChipSize()), static_cast<unsigned long>(ESP.getPsramSize()));
  }
}

void MascotPlayground::begin()
{
  face.begin();
  statsAt = millis();
  Serial.println("Stack-chan cloud playground");
  printDeviceInfo();
  printHelp();
}

void MascotPlayground::update()
{
  readSerial();

  const auto& touch = M5.Touch.getDetail();
  if (touch.wasPressed())
  {
    if (touch.y >= M5.Display.height() * 4 / 5)
    {
      demo = false;
      next();
    }
    else
    {
      face.onTouch();
    }
  }

  const uint32_t now = millis();
  if (demo && now - demoAt >= kDemoDwellMs)
  {
    demoAt = now;
    next();
  }

  if (automaticAmplitude && now - amplitudeAt >= kSampleIntervalMs)
  {
    amplitudeAt = now;
    constexpr float tau = 6.28318530718f;
    const float seconds = (now % 10000) / 1000.0f;
    const float syllables = std::max(0.0f, std::sin(tau * 2.9f * seconds));
    const float phrase = 0.55f + 0.35f * std::sin(tau * 0.9f * seconds);
    face.setAudioAmplitude(0.08f + phrase * syllables);
  }

  const uint32_t startUs = micros();
  if (face.update())
  {
    const uint32_t duration = micros() - startUs;
    ++frames;
    renderTotalUs += duration;
    renderMaxUs = std::max(renderMaxUs, duration);
  }
  logStats(millis());
}

void MascotPlayground::readSerial()
{
  // Keep command processing bounded even if a host transmits continuously.
  for (unsigned budget = 0; budget < sizeof(line) && Serial.available() > 0; ++budget)
  {
    const int input = Serial.read();
    if (input == '\r' || input == '\n')
    {
      if (droppingLine)
      {
        Serial.println("Command too long. Type help for commands.");
      }
      else if (length)
      {
        line[length] = '\0';
        runCommand();
      }
      length = 0;
      droppingLine = false;
    }
    else if (!droppingLine && input >= 0)
    {
      if (length + 1 == sizeof(line))
      {
        droppingLine = true;
      }
      else
      {
        line[length++] = static_cast<char>(input);
      }
    }
  }
}

void MascotPlayground::runCommand()
{
  char* rest = nullptr;
  const char* command = strtok_r(line, " \t", &rest);
  if (!command)
  {
    return;
  }
  const char* arg = strtok_r(nullptr, " \t", &rest);
  const char* extra = strtok_r(nullptr, " \t", &rest);
  const char* surplus = strtok_r(nullptr, " \t", &rest);
  float number = 0;

  if (std::strcmp(command, "state") == 0 && !extra)
  {
    const int index = stateIndex(arg);
    if (index >= 0)
    {
      demo = false;
      select(index);
      return;
    }
  }
  else if (std::strcmp(command, "react") == 0 && !surplus)
  {
    const int index = stateIndex(arg);
    uint32_t duration = 1700;
    if (index >= 0 && readDuration(extra, duration))
    {
      face.playReaction(kStates[index].state, duration);
      Serial.printf("reaction=%s duration=%lu ms\n", arg, static_cast<unsigned long>(duration));
      return;
    }
  }
  else if (std::strcmp(command, "next") == 0 && !arg)
  {
    demo = false;
    next();
    return;
  }
  else if (std::strcmp(command, "demo") == 0 && !arg)
  {
    demo = !demo;
    if (demo)
    {
      demoAt = millis();
      select(0);
    }
    Serial.println(demo ? "Demo started" : "Demo stopped");
    return;
  }
  else if (std::strcmp(command, "speed") == 0 && !extra && readNumber(arg, number))
  {
    number = std::max(0.25f, std::min(number, 3.0f));
    face.setSpeed(number);
    Serial.printf("speed=%.2f\n", number);
    return;
  }
  else if (std::strcmp(command, "amplitude") == 0 && !extra)
  {
    if (arg && std::strcmp(arg, "auto") == 0)
    {
      automaticAmplitude = true;
      Serial.println("amplitude=auto");
      return;
    }
    if (readNumber(arg, number))
    {
      automaticAmplitude = false;
      number = std::max(0.0f, std::min(number, 1.0f));
      face.setAudioAmplitude(number);
      Serial.printf("amplitude=%.2f\n", number);
      return;
    }
  }
  else if (std::strcmp(command, "info") == 0 && !arg)
  {
    printDeviceInfo();
    return;
  }
  else if (std::strcmp(command, "help") == 0 && !arg)
  {
    printHelp();
    return;
  }
  Serial.println("Invalid command. Type help for commands.");
}

void MascotPlayground::select(unsigned index)
{
  selected = index;
  face.setState(kStates[selected].state);
  Serial.printf("state=%s\n", kStates[selected].name);
}

void MascotPlayground::next()
{
  select((selected + 1) % kStateCount);
}

void MascotPlayground::logStats(uint32_t now)
{
  const uint32_t elapsed = now - statsAt;
  if (elapsed < kStatsIntervalMs)
  {
    return;
  }
  constexpr uint32_t internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
  Serial.printf("fps=%.1f render_avg_us=%lu render_max_us=%lu heap_free=%lu heap_min=%lu "
      "internal_free=%lu internal_largest=%lu psram_free=%lu\n",
      1000.0f * frames / elapsed, static_cast<unsigned long>(frames ? renderTotalUs / frames : 0),
      static_cast<unsigned long>(renderMaxUs), static_cast<unsigned long>(ESP.getFreeHeap()),
      static_cast<unsigned long>(ESP.getMinFreeHeap()), static_cast<unsigned long>(heap_caps_get_free_size(internal)),
      static_cast<unsigned long>(heap_caps_get_largest_free_block(internal)),
      static_cast<unsigned long>(ESP.getFreePsram()));
  statsAt = now;
  frames = 0;
  renderTotalUs = 0;
  renderMaxUs = 0;
}
