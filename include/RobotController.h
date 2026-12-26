#pragma once

#include "RobotStateMachine.h"
#include "RobotTranscription.h"
#include "RobotWakeWord.h"
#include "FaceRenderer.h"

class RobotController
{
public:
  void begin(const char* wakePhrase = nullptr);
  void update();

private:
  RobotStateMachine stateMachine;
  RobotAudio audio;
  RobotTranscription transcription;
  RobotTranscription::Result transcriptionResult;
  bool hasTranscriptionResult = false;
  FaceRenderer face;
  RobotWakeWord wakeWord;
  bool wakeEnabled = false;
  bool wakeRetryPending = false;
  uint32_t wakeRetryStartedAt = 0;

  bool pollWakeWord(uint32_t now);
  void retryWakeMonitoring(uint32_t now);
  void applyDecision(bool stateChanged,
      RobotTranscription::Error error = RobotTranscription::Error::NONE);
  void notifyStateChange();
};
