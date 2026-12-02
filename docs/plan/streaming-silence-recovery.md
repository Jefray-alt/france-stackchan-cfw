# Stop streaming reliably after speech

**Status.** Approved on 2026-12-01. Implemented and independently reviewed with
PASS in round 1 of 3. Quiet and spoken capture completion were observed on
CoreS3. Live transcript response failure remains a separate investigation.

**Outcome.** On the reported CoreS3, one tap starts capture and a three-second
pause after speech ends it. A quiet tap returns idle without a transcript.

## Baseline and scope

- Checkout on `feat/websocket-transcription` at
  `17f2c31af628c629456abd3256d84144eb3fbba6` with only this draft as a local
  change. Keep the fix on this branch to test the same WebSocket firmware.
- Approval record (2026-12-01). The user answered “Yes please implement” to
  proceeding with this plan and flashing the temporary diagnostic build.
- The user reports the robot remains in state 1 after speech. The face keeps
  blinking and Serial shows no further messages. State 1 means `LISTENING`.
  This places the stall before the local capture-finished transition.
- Limit production scope to streaming speech/silence classification. Preserve
  the three-second windows, capture transport, and one-tap interaction. Avoid
  choosing a replacement threshold without CoreS3 measurements. This may need
  changes across capture, temporary instrumentation and focused tests.

## Requirements and decisions

- Before this fix, each 20 ms frame with a mean absolute amplitude of at least 100 reset the
  current quiet counter. One qualifying frame every three seconds is enough
  to keep listening. Host reproduction and CoreS3 measurements confirmed this
  mechanism on the reported device.
- Use a short-lived diagnostic build to report aggregate frame levels and the
  length of the current quiet run at most once per second. Keep diagnostics in
  an isolated source copy and report numeric levels through Serial. Test quiet
  room noise, normal speech followed by quiet, and a short pause mid-sentence.
- Choose the smallest correction that fits the measurements. Tune the activity
  threshold if quiet and speech show a usable separation. If the measurements
  point to a different failure or a material change to the stop rule, revise
  this plan before that change.
- Measured decision on 2026-12-01 uses a separate 300-unit streaming threshold.
  Keep standalone record/replay at 100 units, both three-second quiet windows,
  the cumulative 120 ms activity minimum, one-tap flow and transport unchanged.
  Quiet frames measured 128–253 units over 26 seconds; window means were
  158–185. Every one of those 1,300 frames exceeded the original threshold,
  leaving the current quiet run at zero. Speech windows averaged 267–458
  with a maximum frame of 937. Lower speech windows overlap the threshold.
  Physical speech and repeated attempts were checked below; detailed short-pause
  continuity observations remain limited.

## Ordered tasks

### T1. Confirm the listening stall and correct the measured cause

**Scope and ownership.** `include/RobotAudio.h`, `src/RobotAudio.cpp`, focused
`test/test_stream/test_main.cpp` regressions, matching `README.md` and
`test/README` documentation, and evidence in this plan. Keep temporary
diagnostic logging outside the production commit. The main session owns all
Serial and device uploads; the developer owns only the source candidate.

**Dependencies.** Access to the same CoreS3 and approval to upload the
temporary diagnostic and final candidate. The attached Serial port is already
in use by the user's monitor.

**Acceptance.** A quiet tap returns idle with one no-speech message. A spoken
test phrase followed by quiet leaves LISTENING, enters THINKING, and produces
one result through the existing gateway. A short pause mid-sentence keeps
recording. Repeat normal and quiet taps and verify no false early stop.

**Checks.** Record the device energy and silence evidence. Reproduce the
selected regression with a focused native test where practical, then run
`pio test -e native` and `pio run -e m5stack-cores3`. Device upload via
`pio run -e m5stack-cores3 -t upload` flashes firmware and requires device
authorization. Record the tested revision and physical observations.

**Proposed commit.** `fix(audio): stop streaming reliably after speech`

**Status and evidence.** Implemented. The initial focused controller, lifecycle
and stream native run passed 50/50. A temporary host harness using production
`RobotAudio` stayed in recording for eight extra seconds when a 110-unit
frame appeared every 800 ms amid 99-unit frames. A later uninterrupted run
of 150 below-threshold frames finalized capture. These synthetic values
established a possible cause before the device diagnostics confirmed it.

- Temporary diagnostics lived only in an isolated copy of tracked baseline
  source. The added numeric logs reported 50-frame absolute-average PCM
  aggregates, above-threshold counts, current and longest quiet runs, capture
  start and before/after the streaming `Mic.end()`. Classification and timing
  stayed unchanged. The main session built/flashed this diagnostic copy and
  supplied the measurements above. During the reported quiet run the code
  never reached `Mic.end()`, establishing the classifier as the source of
  the listening stall. Temporary diagnostics stayed in the isolated source copy.
- RED, before production changes:
  `/Users/france/.platformio/penv/bin/pio test -e native -f test_stream`
  exited 1. Both new measured-noise cases failed at the three-second boundary:
  quiet expected `NO_SPEECH` (3), got `RECORDING` (1); post-speech expected
  `RECORDED` (2), got `RECORDING` (1). PlatformIO also reported SIGINT as the
  failed native runner terminated. Frames used a 170-unit room-noise level
  with periodic 253-unit peaks, and 600-unit speech in the spoken case.
- GREEN: `/Users/france/.platformio/penv/bin/pio test -e native` exited 0:
  69/69 cases passed. Both new cases repeat twice. Quiet remains recording
  through 149 frames and cancels on frame 150 without `audio.stop` or a
  transcript; speech plus the same noise finishes on frame 150, emits one
  stop and accepts the existing gateway-fixture result. Streaming boundary
  fixtures now exercise 299/300 units, negative amplitude, cumulative minimum
  activity, a 2.98-second pause and clock rollover; the 70-second ordered
  stream fixture remains active above the new threshold. Standalone tests
  and their 100-unit threshold are unchanged.
- Configured firmware build:
  `/Users/france/.platformio/penv/bin/pio run -e m5stack-cores3` exited 0.
  RAM 67,268/327,680 bytes (20.5%); flash 1,106,499/6,553,600 (16.9%). The
  existing ignored configuration was used without reading or printing it.
  Physical observations follow separately below.

## Review and validation

- A CoreS3 was connected over USB. The user confirmed blinking continued with
  no further Serial lines on the original firmware. The authorized temporary
  diagnostic flash confirmed the measured classifier cause above.
- The main session flashed the configured production candidate with
  `pio run -e m5stack-cores3 -t upload --upload-port /dev/cu.usbmodem101`,
  exit 0, with verified flash hashes and reset. The firmware binary SHA-256 was
  `70f71405c5521bb469a53ef47b6cac329bdd96b7b3abed952402bd3124213eab`.
  Serial ran at 115200 baud.
- On 2026-12-01 the fixed candidate logged LISTENING at 22:50:50.303,
  `No speech detected` at 22:50:53.434, IDLE at 22:50:53.470 and sleep at
  22:51:23.458. Quiet capture completed after approximately 3.13 seconds.
- On 2026-12-02 the user performed the requested spoken test with a pause on
  the same flashed candidate. LISTENING at 09:01:28.634 changed to THINKING at
  09:01:32.921, after 4.287 seconds. A second attempt changed from LISTENING at
  09:01:38.782 to THINKING at 09:01:43.094, after 4.312 seconds. Both attempts
  completed capture and returned idle after a gateway-response diagnostic.
  The diagnostic was `invalid transcription response framing or media`, at
  09:01:34.130 and 09:01:44.769 respectively. Final transcript delivery remains
  unverified and the response issue has its own investigation. The user also
  reported the device was working after the earlier test.
- Independent review used the configured `code_reviewer` with separately
  selected `gpt-6.1-sol` and `xhigh` reasoning. Round 1 of 3 returned PASS
  without code findings. The reviewer matched all six frozen files, reran all
  69 native cases and the configured CoreS3 build, verified the flashed binary
  hash, and checked whitespace, documentation links and configuration syntax.
  Only this plan's outcome and review metadata were updated after that freeze.
- Detailed timing of a mid-sentence pause, quiet-speech sensitivity across
  environments and exhaustive repeated-session observations remain limited.
  The native cases cover the exact silence boundary and short-pause logic.

## Handoff

- The streaming activity threshold is 300 units. Quiet and spoken hardware
  attempts now leave LISTENING. Final transcript response compatibility is
  recorded as a separate validation gap.
- T1 is one cohesive task commit containing the classifier correction, its
  measured-noise regressions and the matching documentation.
