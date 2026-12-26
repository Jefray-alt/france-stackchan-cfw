#include <unity.h>
#include <initializer_list>
#include "RobotStateMachine.h"

RobotStateMachine machine;
using AudioStatus = RobotAudio::Status;
using Inputs = RobotStateMachine::Inputs;
using ResultStatus = RobotStateMachine::ResultStatus;
using Completion = RobotStateMachine::Completion;
using Failure = RobotStateMachine::Failure;

void setUp()
{
  machine = RobotStateMachine{};
}

void tearDown()
{
}

bool tick(bool pressed, uint32_t now, Inputs inputs = Inputs{})
{
  const bool changed = machine.update(pressed, now, inputs);
  if (machine.actions().startSession)
  {
    inputs.sessionReady = true; // Existing capture cases use an immediately ready gateway.
    machine.update(false, now, inputs);
    return machine.captureAttached(now); // Model successful mic startup + ring attachment.
  }
  return changed;
}

Inputs audio(AudioStatus status)
{
  Inputs inputs;
  inputs.audioStatus = status;
  return inputs;
}

Inputs result(uint32_t requestId, ResultStatus status)
{
  Inputs inputs;
  inputs.resultRequestId = requestId;
  inputs.resultStatus = status;
  return inputs;
}

void assertState(RobotState expected)
{
  TEST_ASSERT_EQUAL_INT(static_cast<int>(expected), static_cast<int>(machine.getState()));
}

void assertFailure(Failure expected)
{
  TEST_ASSERT_EQUAL_INT(static_cast<int>(expected), static_cast<int>(machine.failure()));
}

void assertCompletion(Completion expected)
{
  TEST_ASSERT_EQUAL_INT(static_cast<int>(expected), static_cast<int>(machine.actions().completion));
}

void assertNoActions()
{
  TEST_ASSERT_FALSE(machine.actions().startRecording);
  TEST_ASSERT_FALSE(machine.actions().captureFinished);
  assertCompletion(Completion::NONE);
}

uint32_t enterThinking(uint32_t now)
{
  machine.begin(now);
  TEST_ASSERT_TRUE(tick(true, now));
  TEST_ASSERT_TRUE(machine.actions().startRecording);
  TEST_ASSERT_TRUE(tick(false, now + 2000, audio(AudioStatus::RECORDED)));
  TEST_ASSERT_TRUE(machine.actions().captureFinished);
  assertState(RobotState::THINKING);
  return machine.requestId();
}

void test_startup_is_idle_without_actions()
{
  machine.begin(100);
  assertState(RobotState::IDLE);
  TEST_ASSERT_FALSE(tick(false, 100));
  TEST_ASSERT_FALSE(machine.didFail());
  assertNoActions();
}

void test_unavailable_press_reports_once_without_capturing_and_can_retry()
{
  Inputs unavailable;
  unavailable.transcriptionReady = false;
  TEST_ASSERT_FALSE(tick(true, 100, unavailable));
  assertState(RobotState::IDLE);
  assertFailure(Failure::TRANSCRIPTION_UNAVAILABLE);
  assertNoActions();
  TEST_ASSERT_FALSE(tick(false, 101, unavailable)); // Held touch has no new press.
  TEST_ASSERT_FALSE(machine.didFail());
  TEST_ASSERT_FALSE(tick(false, 30099, unavailable));
  TEST_ASSERT_TRUE(tick(true, 30100)); // A fresh press takes precedence over sleep.
  assertState(RobotState::LISTENING);
  TEST_ASSERT_TRUE(machine.actions().startRecording);
}

void test_busy_presses_and_held_touches_do_not_queue_actions()
{
  TEST_ASSERT_TRUE(tick(true, 100));
  TEST_ASSERT_TRUE(machine.actions().startRecording);
  TEST_ASSERT_FALSE(tick(true, 101, audio(AudioStatus::RECORDING)));
  assertNoActions();
  TEST_ASSERT_FALSE(tick(false, 102, audio(AudioStatus::RECORDING)));
  assertNoActions();
  TEST_ASSERT_TRUE(tick(true, 2100, audio(AudioStatus::RECORDED)));
  TEST_ASSERT_TRUE(machine.actions().captureFinished);
  TEST_ASSERT_FALSE(tick(true, 2101, audio(AudioStatus::RECORDED)));
  assertNoActions();
  TEST_ASSERT_FALSE(tick(false, 2102));
  assertNoActions();
  assertState(RobotState::THINKING);
}

void test_ten_cycles_capture_submit_and_complete_once()
{
  unsigned captures = 0;
  unsigned submissions = 0;
  unsigned transcripts = 0;
  unsigned emptyResults = 0;
  for (uint32_t cycle = 0; cycle < 10; ++cycle)
  {
    const uint32_t now = 100 + cycle * 5000;
    TEST_ASSERT_TRUE(tick(true, now));
    captures += machine.actions().startRecording;
    TEST_ASSERT_EQUAL_UINT32(cycle + 1, machine.requestId());
    const uint32_t id = machine.requestId();
    TEST_ASSERT_FALSE(tick(false, now + 1, audio(AudioStatus::COMPLETE)));
    assertNoActions();
    TEST_ASSERT_TRUE(tick(true, now + 2000, audio(AudioStatus::RECORDED)));
    submissions += machine.actions().captureFinished;
    TEST_ASSERT_FALSE(tick(true, now + 2001, audio(AudioStatus::RECORDED)));
    assertNoActions();
    const auto status = cycle % 2 == 0 ? ResultStatus::TRANSCRIPT : ResultStatus::EMPTY;
    TEST_ASSERT_TRUE(tick(true, now + 4000, result(id, status)));
    transcripts += machine.actions().completion == Completion::TRANSCRIPT;
    emptyResults += machine.actions().completion == Completion::NO_SPEECH;
    assertState(RobotState::IDLE);
    TEST_ASSERT_FALSE(machine.didFail());
    TEST_ASSERT_FALSE(tick(true, now + 4001, result(id, status)));
    assertNoActions(); // Duplicate result and coincident press cannot print or record.
    TEST_ASSERT_FALSE(tick(false, now + 4002));
    assertNoActions();
  }
  TEST_ASSERT_EQUAL_UINT(10, captures);
  TEST_ASSERT_EQUAL_UINT(10, submissions);
  TEST_ASSERT_EQUAL_UINT(5, transcripts);
  TEST_ASSERT_EQUAL_UINT(5, emptyResults);
}

void test_transcription_wait_survives_capture_watchdog()
{
  const uint32_t id = enterThinking(100);
  TEST_ASSERT_FALSE(tick(false, 7100, audio(AudioStatus::RECORDED)));
  assertState(RobotState::THINKING);
  TEST_ASSERT_FALSE(machine.didFail());
  assertNoActions();
  TEST_ASSERT_TRUE(tick(false, 32099, result(id, ResultStatus::TRANSCRIPT)));
  assertCompletion(Completion::TRANSCRIPT);
  assertState(RobotState::IDLE);
}

void test_playback_status_enters_speaking_before_terminal_result()
{
  enterThinking(100);
  TEST_ASSERT_TRUE(tick(false, 2101, audio(AudioStatus::PLAYING)));
  TEST_ASSERT_FALSE(tick(true, 2102, audio(AudioStatus::PLAYING)));
  assertState(RobotState::SPEAKING);
  assertNoActions();
}

void test_capture_watchdog_boundary_and_rollover_allow_finalized_clip()
{
  const uint32_t starts[] = {100, 0xFFFFF000u};
  for (uint32_t start : starts)
  {
    machine.begin(start);
    TEST_ASSERT_TRUE(tick(true, start));
    TEST_ASSERT_FALSE(tick(true, start + 999, audio(AudioStatus::RECORDING)));
    TEST_ASSERT_TRUE(tick(true, start + 1000, audio(AudioStatus::RECORDED)));
    assertState(RobotState::THINKING);
    TEST_ASSERT_TRUE(machine.actions().captureFinished);
    TEST_ASSERT_FALSE(machine.didFail());
    TEST_ASSERT_FALSE(tick(false, start + 1001, audio(AudioStatus::RECORDED)));
    assertNoActions();

    machine.begin(start);
    TEST_ASSERT_TRUE(tick(true, start));
    TEST_ASSERT_TRUE(tick(false, start + 1000, audio(AudioStatus::RECORDING)));
    assertState(RobotState::IDLE);
    assertFailure(Failure::CAPTURE_TIMED_OUT);
    assertNoActions();
    TEST_ASSERT_FALSE(tick(false, start + 1001, audio(AudioStatus::RECORDED)));
    TEST_ASSERT_FALSE(machine.didFail());
    TEST_ASSERT_TRUE(tick(true, start + 1002));
    TEST_ASSERT_TRUE(machine.actions().startRecording);
  }
}

void test_capture_no_speech_returns_idle_once_without_finalizing_stream_and_allows_retry()
{
  const uint32_t starts[] = {100u, 0xFFFFF000u};
  for (uint32_t start : starts)
  {
    machine.begin(start);
    TEST_ASSERT_TRUE(tick(true, start));
    TEST_ASSERT_TRUE(tick(true, start + 3000, audio(AudioStatus::NO_SPEECH)));
    assertState(RobotState::IDLE);
    assertCompletion(Completion::NO_SPEECH);
    TEST_ASSERT_FALSE(machine.actions().captureFinished);
    TEST_ASSERT_FALSE(machine.actions().startRecording);
    TEST_ASSERT_FALSE(machine.didFail());
    TEST_ASSERT_FALSE(tick(false, start + 3001, audio(AudioStatus::NO_SPEECH)));
    assertNoActions();
    TEST_ASSERT_TRUE(tick(true, start + 3002));
    TEST_ASSERT_TRUE(machine.actions().startRecording);
  }
}

void test_request_watchdog_has_its_own_boundary_and_rollover()
{
  const uint32_t starts[] = {100, 0xFFFFF000u};
  for (uint32_t start : starts)
  {
    machine.begin(start);
    TEST_ASSERT_TRUE(tick(true, start));
    TEST_ASSERT_TRUE(tick(false, start + 4999, audio(AudioStatus::RECORDED)));
    const uint32_t submittedAt = start + 4999;
    Inputs pending;
    pending.requestPending = true;
    TEST_ASSERT_FALSE(tick(true, submittedAt + 29999, pending));
    assertState(RobotState::THINKING);
    TEST_ASSERT_FALSE(machine.didFail());
    TEST_ASSERT_TRUE(tick(true, submittedAt + 30000,
        result(machine.requestId(), ResultStatus::TRANSCRIPT)));
    assertState(RobotState::IDLE);
    assertFailure(Failure::REPLY_START_TIMED_OUT);
    assertNoActions(); // A simultaneous result cannot win at the deadline.
    TEST_ASSERT_FALSE(tick(false, submittedAt + 30001, pending));
    TEST_ASSERT_FALSE(machine.didFail());
  }
}

void test_capture_driver_failure_and_immediate_admission_failure_allow_retry()
{
  machine.begin(100);
  TEST_ASSERT_TRUE(tick(true, 100));
  TEST_ASSERT_TRUE(tick(false, 101, audio(AudioStatus::FAILED)));
  assertFailure(Failure::CAPTURE_FAILED);
  assertState(RobotState::IDLE);
  assertNoActions();
  TEST_ASSERT_FALSE(tick(false, 102, audio(AudioStatus::FAILED)));
  TEST_ASSERT_FALSE(machine.didFail());
  TEST_ASSERT_TRUE(tick(true, 103));
  TEST_ASSERT_TRUE(tick(false, 2103, audio(AudioStatus::RECORDED)));
  const uint32_t rejectedId = machine.requestId();
  TEST_ASSERT_TRUE(tick(false, 2103, result(rejectedId, ResultStatus::FAILED)));
  assertFailure(Failure::TRANSCRIPTION_FAILED);
  assertNoActions();
  TEST_ASSERT_FALSE(tick(false, 2104, result(rejectedId, ResultStatus::FAILED)));
  TEST_ASSERT_FALSE(machine.didFail());
  TEST_ASSERT_TRUE(tick(true, 2105));
  TEST_ASSERT_TRUE(machine.actions().startRecording);
  TEST_ASSERT_NOT_EQUAL(rejectedId, machine.requestId());
}

void test_worker_failure_is_one_diagnostic_signal_and_refreshes_inactivity()
{
  const uint32_t id = enterThinking(100);
  TEST_ASSERT_TRUE(tick(true, 2500, result(id, ResultStatus::FAILED)));
  assertFailure(Failure::TRANSCRIPTION_FAILED);
  assertState(RobotState::IDLE);
  assertNoActions();
  TEST_ASSERT_FALSE(tick(false, 2501, result(id, ResultStatus::FAILED)));
  TEST_ASSERT_FALSE(machine.didFail());
  TEST_ASSERT_FALSE(tick(false, 32499));
  TEST_ASSERT_TRUE(tick(false, 32500));
  assertState(RobotState::SLEEPING);
}

void test_timeout_holds_admission_until_ack_and_discards_late_transcript()
{
  const uint32_t id = enterThinking(100);
  Inputs pending;
  pending.requestPending = true;
  // Even a readiness snapshot saying ready cannot overrule buffer ownership.
  pending.transcriptionReady = true;
  TEST_ASSERT_TRUE(tick(false, 32100, pending));
  assertFailure(Failure::REPLY_START_TIMED_OUT);
  TEST_ASSERT_FALSE(tick(true, 32101, pending));
  TEST_ASSERT_FALSE(machine.didFail());
  assertNoActions();
  TEST_ASSERT_FALSE(tick(false, 32102, pending));
  TEST_ASSERT_FALSE(tick(true, 32103, result(id, ResultStatus::TRANSCRIPT)));
  assertState(RobotState::IDLE);
  assertNoActions();
  TEST_ASSERT_FALSE(tick(false, 32104));
  TEST_ASSERT_TRUE(tick(true, 32105));
  TEST_ASSERT_TRUE(machine.actions().startRecording);
  TEST_ASSERT_NOT_EQUAL(id, machine.requestId());
}

void test_stale_ids_cannot_complete_or_fail_a_new_request()
{
  const uint32_t oldId = enterThinking(100);
  TEST_ASSERT_TRUE(tick(false, 2200, result(oldId, ResultStatus::TRANSCRIPT)));
  TEST_ASSERT_TRUE(tick(true, 2300));
  TEST_ASSERT_TRUE(tick(false, 4300, audio(AudioStatus::RECORDED)));
  const uint32_t currentId = machine.requestId();
  TEST_ASSERT_FALSE(tick(true, 4301, result(oldId, ResultStatus::TRANSCRIPT)));
  assertNoActions();
  TEST_ASSERT_FALSE(tick(false, 4302, result(oldId, ResultStatus::FAILED)));
  TEST_ASSERT_FALSE(machine.didFail());
  assertState(RobotState::THINKING);
  TEST_ASSERT_TRUE(tick(true, 4303, result(currentId, ResultStatus::EMPTY)));
  assertCompletion(Completion::NO_SPEECH);
  TEST_ASSERT_FALSE(tick(false, 4304));
  assertNoActions();
}

void test_idle_pending_transport_rejects_capture_without_duplicate_error()
{
  Inputs pending;
  pending.requestPending = true;
  TEST_ASSERT_FALSE(tick(true, 100, pending));
  assertState(RobotState::IDLE);
  assertNoActions();
  TEST_ASSERT_FALSE(machine.didFail());
  TEST_ASSERT_TRUE(tick(false, 30000, pending));
  assertState(RobotState::SLEEPING);
  TEST_ASSERT_TRUE(tick(true, 30001, pending));
  assertState(RobotState::IDLE);
  TEST_ASSERT_FALSE(tick(true, 30002, pending));
  assertNoActions();
}

void test_idle_sleep_boundary_and_press_precedence()
{
  TEST_ASSERT_FALSE(tick(false, 29999));
  TEST_ASSERT_TRUE(tick(true, 30000));
  assertState(RobotState::LISTENING);
  machine.begin();
  TEST_ASSERT_TRUE(tick(false, 30000));
  assertState(RobotState::SLEEPING);
  TEST_ASSERT_FALSE(tick(false, 60000));
  assertState(RobotState::SLEEPING);
}

void test_idle_inactivity_boundary_across_uint32_rollover()
{
  machine.begin(0xFFFFF000u);
  TEST_ASSERT_FALSE(tick(false, 0xFFFFFFFFu));
  TEST_ASSERT_FALSE(tick(false, 25903)); // Elapsed 29,999 ms.
  TEST_ASSERT_TRUE(tick(false, 25904));
  assertState(RobotState::SLEEPING);
  TEST_ASSERT_TRUE(tick(true, 26004));
  assertState(RobotState::IDLE);
  assertNoActions();
}

void test_repeated_sleep_wake_requires_a_fresh_recording_press()
{
  for (uint32_t cycle = 0; cycle < 3; ++cycle)
  {
    const uint32_t sleepAt = 30000 + cycle * 30100;
    TEST_ASSERT_TRUE(tick(false, sleepAt));
    assertState(RobotState::SLEEPING);
    TEST_ASSERT_TRUE(tick(true, sleepAt + 100));
    assertState(RobotState::IDLE);
    assertNoActions();
    TEST_ASSERT_FALSE(tick(false, sleepAt + 101));
    TEST_ASSERT_FALSE(tick(false, sleepAt + 30099));
  }
  TEST_ASSERT_TRUE(tick(true, 120300));
  TEST_ASSERT_TRUE(machine.actions().startRecording);
}

void test_all_completion_and_failure_paths_refresh_idle_clock()
{
  const uint32_t starts[] = {100, 0xFFFFF000u};
  for (uint32_t start : starts)
  {
    for (unsigned outcome = 0; outcome < 6; ++outcome)
    {
      uint32_t endedAt;
      if (outcome < 3 || outcome == 5)
      {
        const uint32_t id = enterThinking(start);
        endedAt = start + (outcome == 5 ? 32000 : 2100);
        const ResultStatus statuses[] = {
            ResultStatus::TRANSCRIPT, ResultStatus::EMPTY, ResultStatus::FAILED};
        TEST_ASSERT_TRUE(tick(true, endedAt,
            outcome == 5 ? Inputs{} : result(id, statuses[outcome])));
      }
      else
      {
        machine.begin(start);
        TEST_ASSERT_TRUE(tick(true, start));
        endedAt = start + (outcome == 3 ? 100 : 1000);
        TEST_ASSERT_TRUE(tick(true, endedAt,
            audio(outcome == 3 ? AudioStatus::FAILED : AudioStatus::RECORDING)));
      }
      assertState(RobotState::IDLE);
      TEST_ASSERT_FALSE(tick(false, endedAt + 29999));
      TEST_ASSERT_TRUE(tick(false, endedAt + 30000));
      assertState(RobotState::SLEEPING);
      TEST_ASSERT_TRUE(tick(true, endedAt + 30001));
      assertState(RobotState::IDLE);
      assertNoActions();
    }
  }
}

void test_begin_resets_actions_failures_ids_and_uses_current_uptime()
{
  TEST_ASSERT_TRUE(tick(true, 100));
  machine.begin(90000);
  assertState(RobotState::IDLE);
  assertNoActions();
  TEST_ASSERT_FALSE(machine.didFail());
  TEST_ASSERT_EQUAL_UINT32(0, machine.requestId());
  TEST_ASSERT_FALSE(tick(false, 119999));
  TEST_ASSERT_TRUE(tick(false, 120000));
  assertState(RobotState::SLEEPING);
}

void test_backend_rejection_during_capture_stops_listening_once()
{
  machine.begin(100);
  TEST_ASSERT_TRUE(tick(true, 100));
  Inputs rejected = result(machine.requestId(), ResultStatus::FAILED);
  rejected.audioStatus = AudioStatus::RECORDING;
  rejected.requestPending = true; // Socket close can still own the session.
  TEST_ASSERT_TRUE(tick(false, 200, rejected));
  assertState(RobotState::IDLE);
  assertFailure(Failure::TRANSCRIPTION_FAILED);
  TEST_ASSERT_FALSE(tick(true, 201, rejected));
  TEST_ASSERT_FALSE(machine.didFail());
  assertNoActions();
  TEST_ASSERT_FALSE(tick(true, 202, result(machine.requestId(), ResultStatus::FAILED)));
  TEST_ASSERT_FALSE(tick(false, 203));
  TEST_ASSERT_TRUE(tick(true, 204));
  TEST_ASSERT_EQUAL_UINT32(2, machine.requestId());
}

void test_capture_progress_has_no_total_deadline_and_uses_actual_frame_time()
{
  for (uint32_t start : {100u, 0xFFFFF000u})
  {
    machine.begin(start);
    TEST_ASSERT_TRUE(tick(true, start));
    Inputs progress = audio(AudioStatus::RECORDING);
    for (uint32_t frame = 1; frame <= 3500; ++frame)
    {
      progress.completedFrames = frame;
      progress.lastCompletedFrameAt = start + frame * 20;
      TEST_ASSERT_FALSE(tick(false, progress.lastCompletedFrameAt, progress));
      assertState(RobotState::LISTENING);
      TEST_ASSERT_FALSE(machine.didFail());
    }
    TEST_ASSERT_FALSE(tick(false, progress.lastCompletedFrameAt + 999, progress));
    TEST_ASSERT_TRUE(tick(false, progress.lastCompletedFrameAt + 1000, progress));
    assertFailure(Failure::CAPTURE_TIMED_OUT);

    machine.begin(start);
    TEST_ASSERT_TRUE(tick(true, start));
    progress.completedFrames = 1;
    progress.lastCompletedFrameAt = start + 20;
    TEST_ASSERT_TRUE(tick(false, start + 1020, progress)); // Delayed observation is not fresh progress.
    assertFailure(Failure::CAPTURE_TIMED_OUT);
  }
}

void test_capture_finalization_and_worker_failure_or_cancel_ordering()
{
  for (AudioStatus status : {AudioStatus::RECORDED, AudioStatus::NO_SPEECH})
  {
    machine.begin(100);
    TEST_ASSERT_TRUE(tick(true, 100));
    Inputs failed = result(machine.requestId(), ResultStatus::FAILED);
    failed.audioStatus = status;
    TEST_ASSERT_TRUE(tick(false, 200, failed));
    assertFailure(Failure::TRANSCRIPTION_FAILED);
    assertCompletion(Completion::NONE);
    assertState(RobotState::IDLE);
    TEST_ASSERT_FALSE(tick(true, 201, failed));
    TEST_ASSERT_FALSE(machine.didFail());
  }
  for (bool earlyAcknowledgment : {false, true})
  {
    machine.begin(100);
    TEST_ASSERT_TRUE(tick(true, 100));
    Inputs quiet = audio(AudioStatus::NO_SPEECH);
    quiet.resultRequestId = machine.requestId();
    quiet.requestPending = !earlyAcknowledgment;
    if (earlyAcknowledgment) quiet.resultStatus = ResultStatus::CANCELLED;
    TEST_ASSERT_TRUE(tick(true, 3100, quiet));
    assertCompletion(Completion::NO_SPEECH);
    TEST_ASSERT_FALSE(machine.didFail());
    quiet.resultStatus = ResultStatus::CANCELLED;
    quiet.requestPending = false;
    TEST_ASSERT_FALSE(tick(true, 3101, quiet));
    TEST_ASSERT_FALSE(machine.didFail());
    assertNoActions();
    TEST_ASSERT_FALSE(tick(false, 3102));
    TEST_ASSERT_TRUE(tick(true, 3103));
    TEST_ASSERT_TRUE(machine.actions().startRecording);
  }
  machine.begin(100);
  TEST_ASSERT_TRUE(tick(true, 100));
  Inputs fast = result(machine.requestId(), ResultStatus::TRANSCRIPT);
  fast.audioStatus = AudioStatus::RECORDED;
  TEST_ASSERT_TRUE(tick(false, 5200, fast));
  assertState(RobotState::THINKING);
  assertCompletion(Completion::NONE);
  TEST_ASSERT_TRUE(tick(false, 5201, fast));
  assertCompletion(Completion::TRANSCRIPT);
  TEST_ASSERT_FALSE(tick(false, 5202, fast));
  assertNoActions();
}

void test_tap_waits_idle_for_gateway_before_starting_microphone()
{
  machine.begin(100);
  machine.update(true, 100, Inputs{});
  assertState(RobotState::IDLE);
  TEST_ASSERT_FALSE(machine.actions().startRecording);
  TEST_ASSERT_EQUAL_UINT32(1, machine.requestId());
  TEST_ASSERT_FALSE(machine.update(true, 5100, Inputs{}));
  assertState(RobotState::IDLE);
  TEST_ASSERT_FALSE(machine.didFail());
}

void test_preparation_ignores_busy_taps_starts_watchdog_after_attachment()
{
  for (uint32_t start : {100u, 0xFFFFF000u})
  {
    machine.begin(start);
    TEST_ASSERT_FALSE(machine.update(true, start, Inputs{}));
    TEST_ASSERT_TRUE(machine.actions().startSession);
    const uint32_t id = machine.requestId();
    Inputs pending;
    pending.requestPending = true;
    for (uint32_t wait : {1u, 1000u, 8000u, 9998u})
    {
      TEST_ASSERT_FALSE(machine.update(true, start + wait, pending));
      TEST_ASSERT_FALSE(machine.actions().startSession);
      TEST_ASSERT_FALSE(machine.actions().startRecording);
      TEST_ASSERT_FALSE(machine.didFail());
      TEST_ASSERT_EQUAL_UINT32(id, machine.requestId());
      assertState(RobotState::IDLE);
    }
    pending.sessionReady = true;
    TEST_ASSERT_FALSE(machine.update(true, start + 9999, pending));
    TEST_ASSERT_TRUE(machine.actions().startRecording);
    TEST_ASSERT_FALSE(machine.actions().startSession);
    assertState(RobotState::IDLE);
    TEST_ASSERT_FALSE(machine.update(true, start + 11499, pending));
    TEST_ASSERT_FALSE(machine.actions().startRecording); // Startup isn't requested twice.
    TEST_ASSERT_FALSE(machine.didFail());
    TEST_ASSERT_TRUE(machine.captureAttached(start + 11499));
    assertState(RobotState::LISTENING);
    TEST_ASSERT_FALSE(machine.captureAttached(start + 11500)); // Ignore duplicate acknowledgment.
    TEST_ASSERT_FALSE(machine.update(false, start + 12498, pending));
    TEST_ASSERT_TRUE(machine.update(false, start + 12499, pending));
    assertFailure(Failure::CAPTURE_TIMED_OUT);
    TEST_ASSERT_FALSE(machine.update(true, start + 12500, pending));
    assertNoActions();
  }
}

void test_preparation_timeout_or_worker_failure_reports_once_and_blocks_until_ack()
{
  for (bool timeout : {false, true})
  {
    machine.begin(100);
    machine.update(true, 100, Inputs{});
    const uint32_t id = machine.requestId();
    Inputs pending;
    pending.requestPending = true;
    pending.resultRequestId = id;
    if (!timeout) pending.resultStatus = ResultStatus::FAILED;
    pending.sessionReady = true; // A failure/deadline takes precedence over readiness.
    const uint32_t endedAt = timeout ? 10100 : 200;
    TEST_ASSERT_FALSE(machine.update(true, endedAt, pending));
    assertFailure(timeout ? Failure::PREPARATION_TIMED_OUT : Failure::TRANSCRIPTION_FAILED);
    assertState(RobotState::IDLE);
    TEST_ASSERT_FALSE(machine.actions().startRecording);
    pending.resultStatus = ResultStatus::NONE;
    TEST_ASSERT_FALSE(machine.update(true, endedAt + 1, pending));
    TEST_ASSERT_FALSE(machine.didFail());
    pending.requestPending = false;
    pending.resultStatus = ResultStatus::TRANSCRIPT;
    TEST_ASSERT_FALSE(machine.update(true, endedAt + 2, pending));
    assertNoActions();
    TEST_ASSERT_FALSE(machine.update(false, endedAt + 3, Inputs{}));
    TEST_ASSERT_FALSE(machine.update(true, endedAt + 4, Inputs{}));
    TEST_ASSERT_TRUE(machine.actions().startSession);
    TEST_ASSERT_EQUAL_UINT32(id + 1, machine.requestId());
  }
}

void test_speaking_waits_for_active_done_release_and_drain_without_total_limit()
{
  for (uint32_t start : {100u, 0xfffff000u})
  {
    const auto id = enterThinking(start);
    TEST_ASSERT_TRUE(tick(true, start + 2100, audio(AudioStatus::PLAYING)));
    assertState(RobotState::SPEAKING);
    for (uint32_t elapsed : {30000u, 60000u, 71000u})
    {
      TEST_ASSERT_FALSE(tick(true, start + elapsed, audio(AudioStatus::PLAYING)));
      assertNoActions();
      TEST_ASSERT_FALSE(machine.didFail());
    }
    Inputs done = result(id, ResultStatus::AUDIO);
    done.audioStatus = AudioStatus::PLAYING;
    TEST_ASSERT_FALSE(tick(true, start + 72000, done));
    assertState(RobotState::SPEAKING);
    done.audioStatus = AudioStatus::COMPLETE;
    done.requestPending = true;
    TEST_ASSERT_FALSE(tick(true, start + 72001, done));
    assertNoActions();
    done.requestPending = false;
    done.resultRequestId = id - 1;
    TEST_ASSERT_FALSE(tick(true, start + 72002, done));
    assertNoActions();
    done.resultRequestId = id;
    TEST_ASSERT_TRUE(tick(true, start + 72003, done));
    assertCompletion(Completion::AUDIO);
    assertState(RobotState::IDLE);
    TEST_ASSERT_FALSE(tick(true, start + 72004, done));
    assertNoActions();
    TEST_ASSERT_TRUE(tick(true, start + 72005));
    TEST_ASSERT_NOT_EQUAL(id, machine.requestId());
  }
}

void test_short_audio_result_waits_for_playback_and_failures_report_once()
{
  const auto id = enterThinking(100);
  auto done = result(id, ResultStatus::AUDIO);
  done.audioStatus = AudioStatus::RECORDED;
  TEST_ASSERT_FALSE(tick(true, 2200, done));
  assertState(RobotState::THINKING);
  done.audioStatus = AudioStatus::PLAYING;
  TEST_ASSERT_TRUE(tick(true, 2201, done));
  done.audioStatus = AudioStatus::COMPLETE;
  TEST_ASSERT_TRUE(tick(true, 2202, done));
  assertCompletion(Completion::AUDIO);
  for (bool driver : {false, true})
  {
    const auto next = enterThinking(5000);
    TEST_ASSERT_TRUE(tick(false, 7100, audio(AudioStatus::PLAYING)));
    auto failed = result(next, driver ? ResultStatus::NONE : ResultStatus::FAILED);
    failed.audioStatus = driver ? AudioStatus::FAILED : AudioStatus::PLAYING;
    failed.requestPending = true;
    TEST_ASSERT_TRUE(tick(true, 7200, failed));
    assertFailure(driver ? Failure::PLAYBACK_FAILED : Failure::TRANSCRIPTION_FAILED);
    assertState(RobotState::IDLE);
    TEST_ASSERT_FALSE(tick(true, 7201, failed));
    TEST_ASSERT_FALSE(machine.didFail());
    assertNoActions();
  }
  enterThinking(10000);
  TEST_ASSERT_TRUE(tick(false, 12100, audio(AudioStatus::FAILED)));
  assertFailure(Failure::PLAYBACK_FAILED);
}

void test_thinking_deadline_wins_over_late_playback_at_boundary()
{
  for (uint32_t wait : {29999u, 30000u})
  {
    enterThinking(100);
    TEST_ASSERT_TRUE(tick(true, 2100 + wait, audio(AudioStatus::PLAYING)));
    assertState(wait == 30000 ? RobotState::IDLE : RobotState::SPEAKING);
    assertFailure(wait == 30000 ? Failure::REPLY_START_TIMED_OUT : Failure::NONE);
  }
}

void test_wake_trigger_from_sleep_and_touch_priority()
{
  for (bool touch : {false, true})
  {
    machine.begin(0);
    TEST_ASSERT_TRUE(machine.update(false, 30000, {}));
    assertState(RobotState::SLEEPING);
    Inputs inputs;
    inputs.wakeWordDetected = true;
    TEST_ASSERT_TRUE(machine.update(touch, 30020, inputs));
    TEST_ASSERT_EQUAL(!touch, machine.actions().startSession);
    TEST_ASSERT_EQUAL(!touch, machine.actions().stageWakeCapture);
    TEST_ASSERT_EQUAL_UINT(touch ? 0 : 1, machine.requestId());
    assertState(touch ? RobotState::IDLE : RobotState::LISTENING);
  }

  machine.begin(0);
  machine.update(false, 30000, {});
  Inputs offline;
  offline.wakeWordDetected = true;
  offline.transcriptionReady = false;
  TEST_ASSERT_TRUE(machine.update(false, 30020, offline));
  assertState(RobotState::IDLE);
  assertFailure(Failure::TRANSCRIPTION_UNAVAILABLE);
  TEST_ASSERT_FALSE(machine.actions().startSession);
}

void test_wake_readiness_deadline_across_rollover()
{
  const uint32_t triggeredAt = UINT32_MAX - 500;
  for (uint32_t wait : {9999u, 10000u})
  {
    machine.begin(triggeredAt);
    Inputs wake;
    wake.wakeWordDetected = true;
    TEST_ASSERT_TRUE(machine.update(false, triggeredAt, wake));
    assertState(RobotState::LISTENING);
    Inputs ready = audio(AudioStatus::RECORDING);
    ready.sessionReady = true;
    ready.requestPending = true;
    machine.update(false, triggeredAt + wait, ready);
    TEST_ASSERT_EQUAL(wait == 9999, machine.actions().promoteWakeCapture);
    TEST_ASSERT_FALSE(machine.actions().startRecording);
    assertState(wait == 9999 ? RobotState::LISTENING : RobotState::IDLE);
    assertFailure(wait == 9999 ? Failure::NONE : Failure::WAKE_PREPARATION_TIMED_OUT);
    if (wait == 9999)
    {
      machine.captureAttached(triggeredAt + wait);
      machine.update(false, triggeredAt + wait + 999, {});
      assertState(RobotState::LISTENING);
    }
  }
}

int main()
{
  UNITY_BEGIN();
  RUN_TEST(test_speaking_waits_for_active_done_release_and_drain_without_total_limit);
  RUN_TEST(test_short_audio_result_waits_for_playback_and_failures_report_once);
  RUN_TEST(test_thinking_deadline_wins_over_late_playback_at_boundary);
  RUN_TEST(test_tap_waits_idle_for_gateway_before_starting_microphone);
  RUN_TEST(test_preparation_ignores_busy_taps_starts_watchdog_after_attachment);
  RUN_TEST(test_preparation_timeout_or_worker_failure_reports_once_and_blocks_until_ack);
  RUN_TEST(test_capture_finalization_and_worker_failure_or_cancel_ordering);
  RUN_TEST(test_capture_progress_has_no_total_deadline_and_uses_actual_frame_time);
  RUN_TEST(test_backend_rejection_during_capture_stops_listening_once);
  RUN_TEST(test_startup_is_idle_without_actions);
  RUN_TEST(test_unavailable_press_reports_once_without_capturing_and_can_retry);
  RUN_TEST(test_busy_presses_and_held_touches_do_not_queue_actions);
  RUN_TEST(test_ten_cycles_capture_submit_and_complete_once);
  RUN_TEST(test_transcription_wait_survives_capture_watchdog);
  RUN_TEST(test_playback_status_enters_speaking_before_terminal_result);
  RUN_TEST(test_capture_watchdog_boundary_and_rollover_allow_finalized_clip);
  RUN_TEST(test_capture_no_speech_returns_idle_once_without_finalizing_stream_and_allows_retry);
  RUN_TEST(test_request_watchdog_has_its_own_boundary_and_rollover);
  RUN_TEST(test_capture_driver_failure_and_immediate_admission_failure_allow_retry);
  RUN_TEST(test_worker_failure_is_one_diagnostic_signal_and_refreshes_inactivity);
  RUN_TEST(test_timeout_holds_admission_until_ack_and_discards_late_transcript);
  RUN_TEST(test_stale_ids_cannot_complete_or_fail_a_new_request);
  RUN_TEST(test_idle_pending_transport_rejects_capture_without_duplicate_error);
  RUN_TEST(test_idle_sleep_boundary_and_press_precedence);
  RUN_TEST(test_idle_inactivity_boundary_across_uint32_rollover);
  RUN_TEST(test_repeated_sleep_wake_requires_a_fresh_recording_press);
  RUN_TEST(test_all_completion_and_failure_paths_refresh_idle_clock);
  RUN_TEST(test_begin_resets_actions_failures_ids_and_uses_current_uptime);
  RUN_TEST(test_wake_trigger_from_sleep_and_touch_priority);
  RUN_TEST(test_wake_readiness_deadline_across_rollover);
  return UNITY_END();
}
