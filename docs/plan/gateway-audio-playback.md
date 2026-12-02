# Play gateway voice replies on CoreS3

**Status.** Approved on 2026-12-02. T1 is implemented and independently reviewed.
T2 is pending implementation.

**Outcome.** Tap StackChan, speak when the listening face appears, and hear the
gateway's reply through the built-in CoreS3 speaker as the audio arrives. The
face shows `THINKING` until playback starts and `SPEAKING` until the speaker
finishes.

## Baseline and scope

- Planning started from clean `main` at
  `c5a19ae03d14a3cce9733dd323897be5f37090fb`, three commits ahead of
  `origin/main`. The ignored local gateway and Wi-Fi configuration is used
  in place. Implementation stays on `main`, with this draft as the only
  worktree change at approval.
- Approval record (2026-12-02). “Alright this already looks good, keep the
  development in this main branch”. The approved scope includes both tasks,
  streaming playback, the `SPEAKING` face, and maximum speaker volume.
- The user raised the proposed 60-second reply cap and asked to play audio
  as it arrives ahead of a possible GPT Live integration. The revised scope
  is streaming playback in the current turn-based flow. The existing 16 kHz
  microphone upload, silence handling, `/v1/voice` configuration and one socket
  per tap serve the new reply flow. Simultaneous listening and speaking,
  interruption and persistent sessions belong to a future live voice task.
- This is a substantial firmware change across WebSocket receive flow control,
  speaker buffer ownership and controller state. Review the speaker queue
  and its integration as separate tasks.
- The published gateway revision `9915cd74b0e347e6be821bd8a80a7c678f8057bc`
  sends signed 16-bit little-endian mono PCM at 24 kHz in binary WebSocket
  messages after `audio.stop`. It can interleave `assistant.transcript` and
  ends a successful reply with `response.done`. `assistant.transcript` is
  the generated reply text. The gateway sends `error` if generation fails.
  [Gateway session contract](https://github.com/Jefray-alt/stackchan-http-gateway-node/blob/9915cd74b0e347e6be821bd8a80a7c678f8057bc/server/src/voice-session.ts)
  · [WebSocket transport](https://github.com/Jefray-alt/stackchan-http-gateway-node/blob/9915cd74b0e347e6be821bd8a80a7c678f8057bc/server/src/voice-server.ts)

## Requirements and decisions

- Use a reusable 64 KiB PSRAM ring between the worker and speaker path. At
  48,000 bytes per second the ring holds about 1.36 seconds of queued audio.
  Start after an initial 200 ms of PCM (9,600 bytes), or as soon as a shorter
  valid reply completes. Reuse ring space as samples are consumed. The
  firmware can play replies beyond 60 seconds while the stream makes progress.
- Receive variable-size binary messages and WebSocket continuation frames
  incrementally, including across socket reads and ring wrap. Preserve the
  existing post-`audio.stop` boundary and bounded text/control handling. Hold
  incomplete sample bytes until they can be joined and reject an incomplete
  sample at `response.done`. Reserve room before reading PCM and pause socket
  reads when full so TCP applies backpressure. Resume from the same byte.
  Keep per-update work bounded and sustain 48,000 PCM bytes per second with
  margin. The gateway controls its own upstream generation and send queue.
- Keep the 25-second wait for first relevant response data and the 30-second
  capture-end-to-playback deadline in `THINKING`. During playback use progress
  watchdogs for the network and speaker. Allow five seconds without relevant
  reply progress while reads can proceed. Exclude deliberate read pauses and
  use the speaker watchdog to detect a stalled consumer. Pings and unrelated
  text cannot hold a stalled audio stream open. On a brief underrun, rebuffer
  and resume in order, or drain the available tail when `response.done` arrives.
- Keep the assistant transcript optional for playback and log it once as
  `Assistant:` when present, within fixed text limits. Continue accepting the
  earlier gateway's terminal `transcript` as a Serial-only result. Keep local
  no-speech handling and ignore busy taps through capture, playback and cleanup.
- Reuse `RobotAudio` speaker startup and DMA drain at the reply's 24 kHz sample
  rate. Start only after the microphone has finished. Queue fixed-size PCM
  blocks when a speaker slot is available and reuse each block after
  M5Unified's buffer-release callback. Keep the final audible tail through DMA
  drain. Retain the ring until both the worker and playback have finished or
  released it on cancellation. Make success require `response.done`, drain,
  and cleanup for the active request.
  [M5Unified speaker API](https://github.com/m5stack/M5Unified/blob/0.3.0/src/utility/Speaker_Class.hpp#L99-L141)
- Set the speaker master volume and the playback channel volume to their
  maximum value of `255` before every gateway reply, using the existing
  `RobotAudio` speaker setup.
- Return to idle with one diagnostic after a bad or incomplete reply, storage
  or driver failure, or timeout. A subsequent distinct tap starts a fresh
  session after cleanup. Preserve blinking and idle sleep/wake across turns.

## Ordered tasks

### T1. Add queued PCM playback to the CoreS3 audio driver

**Scope and ownership.** `RobotAudio` and its native speaker fixture own the
bounded queue, prebuffer, speaker slot ownership, underrun recovery, driver
watchdog and drain. Exercise the new path with an incremental PCM producer in
native tests. Preserve standalone record/replay and microphone capture.

**Dependencies.** M5Unified `0.3.0` and its speaker release callback.

**Acceptance.** Verify PCM order across queue wrap, stable storage until
speaker release, correct 24 kHz playback requests, and maximum master and
playback channel volume before the first block of each reply. Cover initial
buffering, short replies, recovery from underrun, final DMA drain and cleanup
after a driver stall or cancellation. Feed more than 60 seconds of synthetic
PCM through a fixed-capacity queue without increasing storage or losing samples.

**Checks.** Show focused failing native tests before implementation. Run
`pio test -e native`, `pio run -e m5stack-cores3` and `git diff --check`.
These commands do not upload.

**Proposed commit.** `feat(audio): add queued pcm playback`

**Status and evidence.** Implemented and independently reviewed. The installed M5Unified speaker
implementation and the pinned release API were inspected during planning.
The developer runs `gpt-6.1-sol` with `xhigh` reasoning because callback and
producer ownership cross tasks. Independent review will use `gpt-6.1-sol`
with `xhigh` reasoning to check storage lifetime and progress recovery.

- RED. `/Users/france/.platformio/penv/bin/pio test -e native -f test_audio`
  exited 1 with the new queue API absent. An assertion-level rerun against
  temporary admission-denying stubs also exited 1. All eight existing audio
  tests passed and all five new queued-playback cases failed at admission.
  Evidence is in `/tmp/stackchan-t1-red.log` and
  `/tmp/stackchan-t1-runtime-red.log` in the development environment.
- GREEN. `/Users/france/.platformio/penv/bin/pio test -e native` exited 0,
  79/79 cases, including 18/18 audio cases and 70 seconds of sample-exact PCM
  through one 65,536-byte allocation. The callback clock-interleaving and
  retained speaker mixer configuration regressions also pass.
- `/Users/france/.platformio/penv/bin/pio run -e m5stack-cores3` exited 0.
  RAM was 67,332/327,680 bytes and flash 1,113,263/6,553,600 bytes. The
  playback buffer allocates 65,536 PSRAM bytes at runtime.
- `git diff --check` exited 0. Candidate frozen for independent review round 1.
  Hardware audible continuity, volume, I2S scheduling and final-tail checks
  remain pending.
- Independent review round 1 requested changes. Playback preparation could
  admit an active standalone or unborrowed streaming capture. The developer
  is adding a busy-admission regression and rejecting recording before any
  allocation or mutation. The review also corrected the validation summary.
- Correction RED. Two focused active-capture cases failed against unchanged
  production code, while the existing 18 audio tests passed. The admission
  guard now rejects recording before allocation. Both regressions verify
  preserved driver buffers and callbacks, including failed-heap conditions.
  Focused audio checks passed 20/20 and the full native suite passed 81/81.
  The CoreS3 build and `git diff --check` exited 0 with the same memory usage.
  The corrected candidate is frozen for independent review round 2.
- Independent review round 2 passed. The reviewer reran the complete native
  suite (81/81), the CoreS3 build, file-hash/frozen-patch consistency, whitespace
  and documentation link checks. Both round 1 findings are resolved.

### T2. Stream gateway replies through the speaker

**Scope and ownership.** `TranscriptionProtocol`, `TranscriptionUpload` and
`RobotTranscription` handle reply framing, backpressure and worker handoff.
`RobotController` and `RobotStateMachine` drive the face and session lifecycle.
Update the firmware README, native stream and controller fixtures, and test
guidance for the new turn behavior.

**Dependencies.** T1 and a gateway serving the voice reply contract above.
A CoreS3 connected to that gateway is needed for audible validation.

**Acceptance.** Playback begins before `response.done` on an ongoing reply.
Send a reply longer than 60 seconds through the transport fixture, including a
burst that fills the ring. Verify byte-for-byte playback order and resumption
after backpressure. Cover split reads, fragmentation, early data, short or
invalid replies, optional assistant and legacy transcripts, unrelated events,
stalls, error or EOF after playback starts, stale results, and a successful
turn after cleanup. The face returns to idle only after the final audio drains
and the request is released, or on failure.

**Checks.** Show focused failing native tests before implementation. Run
`pio test -e native`, `pio run -e m5stack-cores3` and `git diff --check`.
These commands do not upload. On an authorized CoreS3, measure first PCM to
audible playback, check pitch and final words, and exercise consecutive turns,
a longer fixture, busy touches, failure recovery and sleep/wake with blinking.

**Proposed commit.** `feat(voice): stream gateway replies to the speaker`

**Status and evidence.** Pending implementation. The current gateway already sends
binary PCM in successive WebSocket messages.

## Review and validation

- After approval, route T1 and T2 through the configured implementer and
  independently review and commit each task before advancing. Record failing
  and passing checks, review verdicts and hardware evidence here.
- T1 native and firmware build checks are recorded above. Hardware verification
  and T2 integration checks remain pending.

## Handoff

- Implement T1 and T2 in order on `main` and commit each after review.
