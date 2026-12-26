#include "RobotController.h"

#include <M5Unified.h>

namespace
{
  RobotTranscription::Error unavailableError(RobotTranscription::Readiness readiness)
  {
    using Readiness = RobotTranscription::Readiness;
    using Error = RobotTranscription::Error;
    switch (readiness)
    {
      case Readiness::UNCONFIGURED: return Error::NOT_CONFIGURED;
      case Readiness::INVALID_CONFIGURATION: return Error::INVALID_CONFIGURATION;
      case Readiness::WORKER_UNAVAILABLE: return Error::WORKER_UNAVAILABLE;
      case Readiness::CONNECTING: return Error::WIFI_DISCONNECTED;
      default: return Error::BUSY;
    }
  }
}

void RobotController::begin(const char* wakePhrase)
{
  // M5.begin() may enable audio before the controller starts its own capture.
  audio.stop();
  stateMachine.begin(millis());
  face.begin();
  face.setState(stateMachine.getState());
  transcription.begin(); // Starts association in the worker without waiting.
  wakeRetryPending = false;
  const auto wakeStatus = wakeWord.begin(wakePhrase);
  wakeEnabled = wakeStatus == RobotWakeWord::Status::READY;
  switch (wakeStatus)
  {
    case RobotWakeWord::Status::UNSUPPORTED_PHRASE:
      Serial.println("Wake word unavailable: unsupported ROBOT_WAKE_WORD. Tap to talk.");
      break;
    case RobotWakeWord::Status::MODEL_UNAVAILABLE:
      Serial.println("Wake word unavailable: install the Hi StackChan model. Tap to talk.");
      break;
    case RobotWakeWord::Status::MODEL_INCOMPATIBLE:
      Serial.println("Wake word unavailable: incompatible WakeNet model. Tap to talk.");
      break;
    case RobotWakeWord::Status::READY:
    case RobotWakeWord::Status::NOT_REQUESTED:
      break;
  }
}

bool RobotController::pollWakeWord(uint32_t now)
{
  if (audio.status() == RobotAudio::Status::MONITORING)
  {
    const bool match = audio.pollWakeWord([](void* context, const int16_t* samples, size_t count)
    {
      return static_cast<RobotWakeWord*>(context)->detect(samples, count);
    }, &wakeWord);
    if (audio.status() == RobotAudio::Status::FAILED)
    {
      retryWakeMonitoring(now);
    }
    return match;
  }

  constexpr uint32_t kRetryMs = 1000;
  if (wakeRetryPending && static_cast<uint32_t>(now - wakeRetryStartedAt) < kRetryMs)
  {
    return false;
  }
  if (!wakeWord.reset())
  {
    wakeEnabled = false;
    Serial.println("Wake word unavailable: detector could not restart. Tap to talk.");
    return false;
  }
  if (audio.startWakeMonitoring())
  {
    wakeRetryPending = false;
  }
  else
  {
    retryWakeMonitoring(millis());
  }
  return false;
}

void RobotController::retryWakeMonitoring(uint32_t now)
{
  if (!wakeRetryPending)
  {
    Serial.printf("Wake word microphone unavailable (driver error %d). Tap to talk.\n",
        static_cast<int>(audio.error()));
  }
  wakeRetryPending = true;
  wakeRetryStartedAt = now;
}

void RobotController::update()
{
  const bool wasPressed = M5.Touch.getDetail().wasPressed();
  const uint32_t now = millis();
  if (wasPressed)
  {
    face.onTouch();
  }
  const RobotState previousState = stateMachine.getState();
  const bool wasThinking = previousState == RobotState::THINKING;
  if (stateMachine.thinkingTimedOut(now))
  {
    // Expiry gates the first speaker request, before audio can start it. Use
    // this same admission clock for the THINKING decision below.
    audio.stop();
    transcription.cancel();
  }
  audio.update(now);

  // Cache an acknowledgment if it races the final capture update. A valid
  // capture must visibly enter THINKING before consuming even a fast result.
  if (transcription.poll(transcriptionResult))
  {
    hasTranscriptionResult = true;
  }
  const auto readiness = transcription.readiness();
  const auto activeError = transcription.activeError();
  RobotStateMachine::Inputs inputs;
  inputs.requestPending = transcription.hasPendingRequest();
  if (wakeEnabled && !wasPressed && !inputs.requestPending && !hasTranscriptionResult
      && (previousState == RobotState::IDLE || previousState == RobotState::SLEEPING))
  {
    // A tap can be preparing in IDLE, so use transport ownership as well as
    // the face state. A cleanup result also makes this update ineligible.
    inputs.wakeWordDetected = pollWakeWord(now);
  }
  inputs.audioStatus = audio.status();
  inputs.completedFrames = audio.completedFrameCount();
  inputs.lastCompletedFrameAt = audio.lastCompletedFrameAt();
  inputs.transcriptionReady = readiness == RobotTranscription::Readiness::READY;
  inputs.sessionReady = transcription.captureReady();
  RobotTranscription::Error error = unavailableError(readiness);
  if (hasTranscriptionResult)
  {
    error = transcriptionResult.error;
    inputs.resultRequestId = transcriptionResult.requestId;
    inputs.resultStatus = error == RobotTranscription::Error::CANCELLED
        ? RobotStateMachine::ResultStatus::CANCELLED
        : error != RobotTranscription::Error::NONE
        ? RobotStateMachine::ResultStatus::FAILED
        : transcriptionResult.audioReply
        ? RobotStateMachine::ResultStatus::AUDIO
        : (transcriptionResult.textLength == 0 ? RobotStateMachine::ResultStatus::EMPTY
            : RobotStateMachine::ResultStatus::TRANSCRIPT);
  }
  else if (activeError != RobotTranscription::Error::NONE)
  {
    error = activeError;
    inputs.resultRequestId = stateMachine.requestId();
    inputs.resultStatus = RobotStateMachine::ResultStatus::FAILED;
  }

  const uint32_t decisionAt = wasThinking ? now : millis();
  const bool changed = stateMachine.update(wasPressed, decisionAt, inputs);
  const bool stageWakeCapture = stateMachine.actions().stageWakeCapture;
  if (!stageWakeCapture)
  {
    applyDecision(changed, error);
  }
  if (stateMachine.getState() == RobotState::IDLE || stateMachine.getState() == RobotState::SLEEPING)
  {
    hasTranscriptionResult = false;
  }

  if (stateMachine.actions().startSession)
  {
    if (stageWakeCapture && !audio.stageWakeCapture())
    {
      inputs = RobotStateMachine::Inputs{};
      inputs.audioStatus = RobotAudio::Status::FAILED;
      applyDecision(stateMachine.update(false, millis(), inputs));
    }
    else
    {
      if (audio.status() == RobotAudio::Status::MONITORING)
      {
        audio.stop(); // Tap admission keeps its existing ready-first capture path.
      }
      const auto admission = transcription.startSession(audio, stateMachine.requestId(), decisionAt);
      if (admission != RobotTranscription::Error::NONE)
      {
        inputs = RobotStateMachine::Inputs{};
        inputs.resultRequestId = stateMachine.requestId();
        inputs.resultStatus = RobotStateMachine::ResultStatus::FAILED;
        applyDecision(stateMachine.update(false, millis(), inputs), admission);
      }
      else if (stageWakeCapture)
      {
        applyDecision(changed);
      }
    }
  }
  else if (stateMachine.actions().startRecording || stateMachine.actions().promoteWakeCapture)
  {
    const bool started = stateMachine.actions().promoteWakeCapture
        ? audio.promoteWakeCapture() : audio.startStreaming();
    if (!started)
    {
      inputs = RobotStateMachine::Inputs{};
      inputs.audioStatus = RobotAudio::Status::FAILED;
      applyDecision(stateMachine.update(false, millis(), inputs));
    }
    else
    {
      const auto attached = transcription.attachStream();
      if (attached != RobotTranscription::Error::NONE)
      {
        inputs = RobotStateMachine::Inputs{};
        inputs.resultRequestId = stateMachine.requestId();
        inputs.resultStatus = RobotStateMachine::ResultStatus::FAILED;
        applyDecision(stateMachine.update(false, millis(), inputs), attached);
      }
      else
      {
        // Progress starts at attachment. Frames captured during wake-word
        // monitoring or readiness cannot shorten this first watchdog window.
        const uint32_t completedFrames = audio.completedFrameCount();
        applyDecision(stateMachine.captureAttached(millis(), completedFrames));
      }
    }
  }

  if (stateMachine.getState() == RobotState::SPEAKING)
  {
    face.setAudioAmplitude(audio.queuedPlaybackAmplitude());
  }
  else if (previousState == RobotState::SPEAKING)
  {
    face.setAudioAmplitude(0);
  }
  face.update();
}

void RobotController::applyDecision(bool stateChanged,
    RobotTranscription::Error error)
{
  using Failure = RobotStateMachine::Failure;
  switch (stateMachine.failure())
  {
    case Failure::CAPTURE_FAILED:
      Serial.printf("Robot capture failed (driver error %d)\n", static_cast<int>(audio.error()));
      break;
    case Failure::CAPTURE_TIMED_OUT:
      Serial.println("Robot capture timed out");
      break;
    case Failure::PLAYBACK_FAILED:
      Serial.printf("Robot playback failed (driver error %d)\n", static_cast<int>(audio.error()));
      break;
    case Failure::TRANSCRIPTION_UNAVAILABLE:
    case Failure::TRANSCRIPTION_FAILED:
      Serial.printf("Transcription failed: %s", RobotTranscription::errorMessage(error));
      Serial.println();
      break;
    case Failure::PREPARATION_TIMED_OUT:
      Serial.println("Voice session preparation timed out (10 seconds); retry after transport cleanup");
      break;
    case Failure::WAKE_PREPARATION_TIMED_OUT:
      Serial.println("Wake voice session preparation timed out (10 seconds); retry after transport cleanup");
      break;
    case Failure::REPLY_START_TIMED_OUT:
      Serial.println("Reply timed out before playback (30 seconds); retry after transport cleanup");
      break;
    case Failure::NONE:
      break;
  }

  if (stateMachine.actions().completion == RobotStateMachine::Completion::TRANSCRIPT)
  {
    Serial.print("Transcript: ");
    Serial.write(reinterpret_cast<const uint8_t*>(transcriptionResult.text),
        transcriptionResult.textLength);
    Serial.println();
  }
  else if (stateMachine.actions().completion == RobotStateMachine::Completion::AUDIO
      && transcriptionResult.textLength)
  {
    Serial.print("Assistant: ");
    Serial.write(reinterpret_cast<const uint8_t*>(transcriptionResult.text),
        transcriptionResult.textLength);
    Serial.println();
  }
  else if (stateMachine.actions().completion == RobotStateMachine::Completion::NO_SPEECH)
  {
    Serial.println("No speech detected");
  }

  if (stateMachine.didFail()
      || stateMachine.actions().completion != RobotStateMachine::Completion::NONE)
  {
    // Join the microphone immediately; the ring borrow remains until poll()
    // acknowledges the socket close, even after a logical result timeout.
    audio.stop();
    transcription.cancel();
  }

  if (stateChanged)
  {
    notifyStateChange();
  }
}

void RobotController::notifyStateChange()
{
  const RobotState state = stateMachine.getState();
  if (state == RobotState::IDLE && !transcription.hasPendingRequest())
  {
    audio.stop();
  }
  face.setState(state);
  Serial.printf("Robot state changed: %d\n", static_cast<int>(state));
}
