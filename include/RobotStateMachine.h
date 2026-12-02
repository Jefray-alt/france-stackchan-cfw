#pragma once

#include <cstdint>
#include "RobotAudio.h"
#include "RobotState.h"

class RobotStateMachine
{
public:
  // Main-task facts only; no Wi-Fi, socket, queue or driver dependencies.
  enum class ResultStatus
  {
    NONE,
    TRANSCRIPT,
    AUDIO,
    EMPTY,
    CANCELLED,
    FAILED
  };

  enum class Completion
  {
    NONE,
    TRANSCRIPT,
    AUDIO,
    NO_SPEECH
  };

  enum class Failure
  {
    NONE,
    TRANSCRIPTION_UNAVAILABLE,
    CAPTURE_FAILED,
    CAPTURE_TIMED_OUT,
    PLAYBACK_FAILED,
    TRANSCRIPTION_FAILED,
    PREPARATION_TIMED_OUT,
    REPLY_START_TIMED_OUT
  };

  struct Inputs
  {
    RobotAudio::Status audioStatus = RobotAudio::Status::IDLE;
    uint32_t completedFrames = 0;
    uint32_t lastCompletedFrameAt = 0;
    bool transcriptionReady = true;
    bool requestPending = false;
    bool sessionReady = false;
    ResultStatus resultStatus = ResultStatus::NONE;
    uint32_t resultRequestId = 0;
  };

  struct Actions
  {
    bool startSession = false;
    bool startRecording = false;
    bool captureFinished = false;
    Completion completion = Completion::NONE;
  };

  void begin(uint32_t now = 0);
  RobotState getState() const { return state; }
  bool thinkingTimedOut(uint32_t now) const
  {
    return state == RobotState::THINKING && static_cast<uint32_t>(now - lastStateChange) >= 30000;
  }
  bool update(bool wasPressed, uint32_t now, const Inputs& inputs);
  // Main acknowledges successful microphone startup and stream attachment.
  // Until this point the ready-triggered startRecording action keeps IDLE.
  bool captureAttached(uint32_t now);
  const Actions& actions() const { return requestedActions; }
  Failure failure() const { return currentFailure; }
  bool didFail() const { return currentFailure != Failure::NONE; }
  uint32_t requestId() const { return activeRequestId; }

private:
  RobotState state = RobotState::IDLE;
  uint32_t lastStateChange = 0;
  bool preparing = false;
  bool startingCapture = false;
  uint32_t preparationStartedAt = 0;
  uint32_t activeRequestId = 0;
  uint32_t lastCaptureProgressAt = 0;
  uint32_t lastCompletedFrames = 0;
  Actions requestedActions;
  Failure currentFailure = Failure::NONE;

  bool setState(RobotState newState, uint32_t now);
  bool fail(Failure failure, uint32_t now);
};
