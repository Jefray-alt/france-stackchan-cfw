#include "RobotStateMachine.h"

void RobotStateMachine::begin(uint32_t now)
{
  state = RobotState::IDLE;
  lastStateChange = now;
  activeRequestId = 0;
  preparing = false;
  preparingFromWake = false;
  startingCapture = false;
  lastCaptureProgressAt = now;
  lastCompletedFrames = 0;
  requestedActions = Actions{};
  currentFailure = Failure::NONE;
}

bool RobotStateMachine::setState(RobotState newState, uint32_t now)
{
  if (state == newState)
  {
    return false;
  }

  lastStateChange = now;
  state = newState;
  return true;
}

bool RobotStateMachine::fail(Failure failure, uint32_t now)
{
  preparing = false;
  preparingFromWake = false;
  startingCapture = false;
  currentFailure = failure;
  // Failed idle admission also refreshes inactivity without a face transition.
  lastStateChange = now;
  return setState(RobotState::IDLE, now);
}

bool RobotStateMachine::captureAttached(uint32_t now, uint32_t completedFrames)
{
  if (!preparing || !startingCapture)
  {
    return false;
  }
  preparing = false;
  preparingFromWake = false;
  startingCapture = false;
  lastCaptureProgressAt = now;
  lastCompletedFrames = completedFrames;
  return setState(RobotState::LISTENING, now);
}

bool RobotStateMachine::update(bool wasPressed, uint32_t now, const Inputs& inputs)
{
  requestedActions = Actions{};
  currentFailure = Failure::NONE;

  if (preparing)
  {
    if (!startingCapture && static_cast<uint32_t>(now - preparationStartedAt) >= kPreparationTimeoutMs)
    {
      return fail(preparingFromWake ? Failure::WAKE_PREPARATION_TIMED_OUT
          : Failure::PREPARATION_TIMED_OUT, now);
    }
    if (inputs.resultRequestId == activeRequestId && inputs.resultStatus != ResultStatus::NONE)
    {
      return fail(Failure::TRANSCRIPTION_FAILED, now);
    }
    if ((startingCapture || preparingFromWake) && inputs.audioStatus == RobotAudio::Status::FAILED)
    {
      return fail(Failure::CAPTURE_FAILED, now);
    }
    if (!startingCapture && inputs.sessionReady)
    {
      startingCapture = true;
      requestedActions.startRecording = !preparingFromWake;
      requestedActions.promoteWakeCapture = preparingFromWake;
    }
    return false;
  }

  if (state == RobotState::LISTENING)
  {
    if (inputs.audioStatus == RobotAudio::Status::FAILED)
    {
      return fail(Failure::CAPTURE_FAILED, now);
    }
    if (inputs.resultRequestId == activeRequestId
        && (inputs.resultStatus == ResultStatus::FAILED
            || (inputs.resultStatus == ResultStatus::CANCELLED
                && inputs.audioStatus != RobotAudio::Status::NO_SPEECH)))
    {
      return fail(Failure::TRANSCRIPTION_FAILED, now);
    }
    // A finalized capture takes precedence over missing-frame timing.
    if (inputs.audioStatus == RobotAudio::Status::RECORDED)
    {
      requestedActions.captureFinished = true;
      return setState(RobotState::THINKING, now);
    }
    if (inputs.audioStatus == RobotAudio::Status::NO_SPEECH)
    {
      requestedActions.completion = Completion::NO_SPEECH;
      return setState(RobotState::IDLE, now);
    }
    if (inputs.completedFrames != lastCompletedFrames)
    {
      lastCompletedFrames = inputs.completedFrames;
      lastCaptureProgressAt = inputs.lastCompletedFrameAt;
    }
    if (static_cast<uint32_t>(now - lastCaptureProgressAt) >= 1000)
    {
      return fail(Failure::CAPTURE_TIMED_OUT, now);
    }
    return false;
  }

  if (state == RobotState::THINKING)
  {
    if (thinkingTimedOut(now))
    {
      return fail(Failure::REPLY_START_TIMED_OUT, now);
    }
    if (inputs.audioStatus == RobotAudio::Status::FAILED)
    {
      return fail(Failure::PLAYBACK_FAILED, now);
    }
    if (inputs.resultStatus != ResultStatus::NONE &&
        inputs.resultRequestId == activeRequestId)
    {
      if (inputs.resultStatus == ResultStatus::FAILED || inputs.resultStatus == ResultStatus::CANCELLED)
      {
        return fail(Failure::TRANSCRIPTION_FAILED, now);
      }
      if (inputs.resultStatus != ResultStatus::AUDIO)
      {
        requestedActions.completion = inputs.resultStatus == ResultStatus::EMPTY
            ? Completion::NO_SPEECH : Completion::TRANSCRIPT;
        return setState(RobotState::IDLE, now);
      }
    }
    if (inputs.audioStatus == RobotAudio::Status::PLAYING
        || inputs.audioStatus == RobotAudio::Status::COMPLETE)
    {
      return setState(RobotState::SPEAKING, now);
    }
    // Ignore busy touches and stale IDs. Never queue a press.
    return false;
  }

  if (state == RobotState::SPEAKING)
  {
    if (inputs.audioStatus == RobotAudio::Status::FAILED)
    {
      return fail(Failure::PLAYBACK_FAILED, now);
    }
    if (inputs.resultRequestId == activeRequestId)
    {
      if (inputs.resultStatus == ResultStatus::FAILED || inputs.resultStatus == ResultStatus::CANCELLED)
      {
        return fail(Failure::TRANSCRIPTION_FAILED, now);
      }
      if (inputs.resultStatus == ResultStatus::AUDIO && !inputs.requestPending
          && inputs.audioStatus == RobotAudio::Status::COMPLETE)
      {
        requestedActions.completion = Completion::AUDIO;
        return setState(RobotState::IDLE, now);
      }
    }
    // PLAYING persists through underrun and DMA drain. Cleanup may finish
    // before or after the speaker; both must complete for this request.
    return false;
  }

  if (state == RobotState::SLEEPING && wasPressed)
  {
    return setState(RobotState::IDLE, now);
  }

  // A late acknowledgment can release the old ring. A coincident trigger is
  // still busy, so wait for a distinct trigger after cleanup.
  const bool wakeTriggered = inputs.wakeWordDetected && !wasPressed;
  if ((wasPressed || wakeTriggered) && !inputs.requestPending
      && inputs.resultStatus == ResultStatus::NONE)
  {
    if (!inputs.transcriptionReady)
    {
      return fail(Failure::TRANSCRIPTION_UNAVAILABLE, now);
    }
    if (++activeRequestId == 0)
    {
      ++activeRequestId;
    }
    preparing = true;
    preparingFromWake = wakeTriggered;
    startingCapture = false;
    preparationStartedAt = now;
    lastStateChange = now;
    requestedActions.startSession = true;
    requestedActions.stageWakeCapture = wakeTriggered;
    return wakeTriggered && setState(RobotState::LISTENING, now);
  }

  if (static_cast<uint32_t>(now - lastStateChange) >= 30000)
  {
    return setState(RobotState::SLEEPING, now);
  }
  return false;
}
