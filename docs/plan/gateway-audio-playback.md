# Play gateway voice replies on CoreS3

**Status.** Approved on 2026-12-02. T1 is committed and independently reviewed.
T2 passed independent review after the requested retry. CoreS3 runtime
verification remains pending.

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
  `Assistant:` when present, within fixed text limits. Omit overlong assistant
  text so its logging bound does not cap playable reply duration. Oversized raw
  events use a bounded streaming discard for the pinned gateway's canonical
  type-first `assistant.transcript` shape, with incremental string and UTF-8
  validation. Ordinary bounded events retain general field-order parsing.
  Continue accepting the earlier gateway's terminal `transcript` as a
  Serial-only result with its existing text limits. Keep local no-speech
  handling and ignore busy taps through capture, playback and cleanup.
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

**Status and evidence.** In progress from T1 commit `3041088`. The developer
runs `gpt-6.1-sol` with `xhigh` reasoning because framing, flow control and
controller completion cross the worker and audio lifecycle. Independent review
will use `gpt-6.1-sol` with `xhigh` reasoning to inspect those same lifecycle
and protocol requirements. The current gateway already sends binary PCM in
successive WebSocket messages.

- Gateway contract cross-check. In a temporary checkout of pinned gateway
  `9915cd74b0e347e6be821bd8a80a7c678f8057bc`, Node v24.22.3
  `npm ci --ignore-scripts --no-audit --no-fund && npm test` exited 0 with
  7/7 gateway tests passing. This includes actual WebSocket forwarding of
  binary audio and `assistant.transcript` / `response.done` with a fake upstream.
  This validates the contract fixture independently of firmware and live
  upstream generation.
- RED. `/Users/france/.platformio/penv/bin/pio test -e native -f test_stream
  -f test_controller -f test_transcription` exited 1 before production edits.
  Three new behavior assertions fail against the current firmware: a binary
  PCM reply is rejected, `PLAYING` never enters `SPEAKING`, and
  `assistant.transcript` produces no decoded text. Existing cases passed.
  The native runner also emitted two signal-error pseudo-cases after failed
  assertions. Evidence is in `/tmp/stackchan-t2-red.log`.
- Additional assertion RED checks reproduced optional-text rejection, a
  timely speaker admission followed by an inconsistent newer deadline clock,
  and insufficient throughput for many tiny audio messages. Corrections keep
  optional text bounded, share the admission clock and coalesce bounded reads
  after reserving capacity for PCM and a possible pending sample byte.
- GREEN. `/Users/france/.platformio/penv/bin/pio test -e native` exited 0,
  106/106 cases. Tests include 70 seconds / 3,360,000 PCM bytes in one legal
  64-bit WebSocket frame, six seconds of full-ring read pause, exact sample
  order through fragments/wrap, tiny-message throughput, oversized optional
  transcript validation, rollover and deadline boundaries, and lifecycle
  cleanup/drain/failure recovery.
- Configured `/Users/france/.platformio/penv/bin/pio run -e m5stack-cores3`
  exited 0, RAM 67,332/327,680 and flash 1,115,671/6,553,600 bytes. A clean
  tracked-source copy without the ignored configuration also built, RAM
  34,852/327,680 and flash 617,703/6,553,600 bytes. The configured ELF contains
  the real worker exchange and perform implementations.
- `git diff --check` and local documentation path checks exited 0. Candidate
  frozen for independent review round 1. Review artifacts and full evidence
  are in `/tmp/stackchan-t2-review/` in the development environment.
- Independent review round 1 requested changes. A retained half-sample
  followed by a legacy transcript could incorrectly complete as a text-only
  result. The reviewer reproduced that path against frozen production objects.
  The developer is rejecting legacy completion after any received PCM bytes
  and adding a focused regression. The reviewer independently passed all
  106 native cases, the configured build, frozen hashes and documentation checks.
- Retry record (2026-12-02). The previous coordinator stopped after a usage
  limit before the correction was complete. The user requested another attempt
  and reported `TRANSCRIPTION_TIMED_OUT`. The previous workers are unavailable
  in the resumed session. A fresh developer and reviewer pair resumes the
  same T2 candidate on `main`, carrying the half-sample finding forward. The
  explicit retry starts a new three-round review budget under the workflow.
  Investigate the reported timeout within the approved timing contract and
  record reproducible findings separately from unverified device symptoms.
  Distinguish the 10-second session preparation timeout and 30-second initial
  playback timeout in controller diagnostics while retaining the limits. The
  transport's separate progress timeout remains identifiable in its diagnostic.
- Live gateway probe during retry. From the development Mac, the configured
  gateway returned HTTP health 200 and sent `audio.ready` after 2,170 ms in a
  readiness probe. A separate paced synthetic speech turn reached readiness
  after 1,216 ms, first PCM after 1,361 ms from `audio.stop`, and
  `response.done` after 1,519 ms from stop. It returned 750 ms of valid PCM
  and an assistant transcript. This exercises the real configured gateway and
  upstream. It provides no CoreS3 speaker or Wi-Fi timing evidence, and the
  device timeout remains unconfirmed without its Serial state history.
- Consecutive gateway turns during retry. Two new WebSocket sessions opened
  immediately after normal close both succeeded from the Mac. Turn 1 reached
  readiness in 1,873 ms, first PCM 1,368 ms after stop, and done in 1,492 ms.
  Turn 2 reached readiness in 1,152 ms, first PCM in 1,523 ms, and done in
  1,529 ms. Both closed with code 1000. The user's observed second-tap timeout
  occurred before the listening face, which identifies session preparation
  as the device stage requiring further evidence.
- Retry correction evidence. The incomplete-sample legacy-completion test
  failed before the guard changed, then passed with the 38 stream cases.
  Distinct controller timeout messages were also demonstrated failing before
  implementation. The diagnostics now identify session preparation at 10
  seconds and reply playback admission at 30 seconds.
- Consecutive-turn lifecycle checks cover two complete audio replies, fresh
  readiness per tap, readiness after 9,999 ms, both worker/drain completion
  orders and fixed ring allocations. Readiness at 10,000 ms times out,
  late/busy taps remain blocked until acknowledgment, and a subsequent fresh
  tap completes another audio reply. These checks found no second-session
  reset defect in the current production draft.
- Retry GREEN. The complete native suite passed 111/111. The configured
  CoreS3 build exited 0 with RAM 67,332/327,680 and flash
  1,115,791/6,553,600 bytes. Whitespace and 15 local documentation links pass.
  The candidate is freezing for resumed independent review round 1.
- Resumed independent review round 1 passed. The reviewer independently reran
  111/111 native tests, the configured CoreS3 build, whitespace and 15 local
  documentation links. All 15 frozen candidate hashes and the patch hash
  matched. The half-sample legacy-completion defect is resolved. The reported
  second-tap timeout remains unverified on CoreS3 and is not claimed fixed.

## Review and validation

- After approval, route T1 and T2 through the configured implementer and
  independently review and commit each task before advancing. Record failing
  and passing checks, review verdicts and hardware evidence here.
- T1 and T2 native, firmware build and independent review checks are recorded
  above. CoreS3 hardware verification remains pending.

## Handoff

- T1 and T2 implementation and independent review are complete on `main`.
- T1 is committed as `3041088 feat(audio): add queued pcm playback`.
- T2 is committed separately as `feat(voice): stream gateway replies to the speaker`.
- The new diagnostics identify session preparation, initial reply playback
  and transport timeout stages. Consecutive CoreS3 turns and the reported
  second-tap preparation timeout require physical runtime evidence.
