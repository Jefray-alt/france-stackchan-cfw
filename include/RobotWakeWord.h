#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

class RobotWakeWord
{
public:
  enum class Status
  {
    NOT_REQUESTED,
    READY,
    UNSUPPORTED_PHRASE,
    MODEL_UNAVAILABLE,
    MODEL_INCOMPATIBLE
  };

  RobotWakeWord();
  ~RobotWakeWord();

  Status begin(const char* phrase);
  bool detect(const int16_t* samples, size_t count);
  void reset();

private:
  struct Engine;
  std::unique_ptr<Engine> engine;
};
