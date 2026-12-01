# Stream CoreS3 audio to the WebSocket gateway

**Status.** Approved on 2026-12-01. T1 and T2 are implemented and independently
reviewed. CoreS3 runtime checks and live upstream recognition remain pending.

**Outcome.** Tap the CoreS3, speak when the listening face appears, and see one
final transcript in Serial through the existing StackChan gateway.

## Baseline and scope

- Initial planning started from clean `main` at
  `7dfd1375bcf6822ff337093a256ced4bc8705b22`. Implementation starts from that
  revision on `feat/websocket-transcription` with this draft as the only
  local change.
- Approval record (2026-12-01). “Okay, looks good. Can we start implementingt
  this.” Approved scope is T1 and T2, including one WebSocket per accepted
  tap. Touches during connection setup, listening, thinking or cleanup are
  ignored. A sleeping tap wakes the face and a subsequent distinct tap starts
  the next session.
- The [firmware](../../src/TranscriptionUpload.cpp) already streams audio as
  it is captured using a chunked HTTP POST. The
  [gateway at `27b75ab`](https://github.com/Jefray-alt/stackchan-http-gateway-node/blob/27b75ab7dbc7581b95579076ce833cb184310716/server/src/server.ts#L13-L142)
  exposes raw WebSocket at `/v1/voice`. Both use 16 kHz, signed 16-bit
  little-endian mono PCM in 20 ms, 640-byte frames. The gateway resamples to
  24 kHz and uses OpenAI Realtime for transcription. With this migration,
  transcription requires gateway internet access and an OpenAI API key on
  the gateway host.
- The gateway's
  [input spec](https://github.com/Jefray-alt/stackchan-http-gateway-node/blob/27b75ab7dbc7581b95579076ce833cb184310716/server/docs/stackchan-input-spec.md)
  describes the legacy HTTP firmware. Use the pinned server implementation as
  the WebSocket contract.
- Medium scope across the firmware transport, tap admission, configuration and
  tests. The first cut uses the existing gateway on a trusted LAN and delivers
  final transcripts. Persistent connections, TLS, partial transcripts and
  generated replies are outside this plan. Use the gateway as published. If
  verification exposes a required gateway change, revise this plan first.

## Requirements and decisions

- Configure `ROBOT_TRANSCRIPTION_WS_URL` in the ignored local header, for example
  `ws://192.168.1.23:3000/v1/voice`. Keep the current numeric LAN IPv4 setup,
  with port 80 as the URL default if omitted. Document the required path and
  replacement of the HTTP config key. The bundled HTTP backend is for older
  firmware and local Whisper testing.
- One fresh WebSocket per accepted tap. The existing worker opens it and waits
  up to a proposed 10 seconds total for the upgrade and `{"type":"audio.ready"}`.
  The gateway silently discards binary frames before readiness. Keep the idle
  face and animations active during preparation, ignore busy taps, and start
  the mic and the capture-progress clock only after readiness. The listening
  face means the user can speak. Measure tap-to-listening latency on CoreS3.
- Send each captured PCM frame as one 640-byte binary WebSocket message, in
  order, using the existing PSRAM ring. Preserve the current three-second
  initial silence window, three-second trailing pause and minimum activity.
  Drain through the final frame of a valid capture, then send
  `{"type":"audio.stop"}` once. On local no speech or capture cancellation,
  close without sending `audio.stop`. The gateway opens a separate upstream
  session per connection and has no application-level cancel message.
- Accept one `{"type":"transcript","text":"…"}` after the stop message.
  Preserve one Serial transcript with a 2,048-byte decoded UTF-8 limit. Map an
  empty transcript to the current no-speech result. Bound WebSocket receive
  allocations and total assembled JSON bytes, including fragmented messages.
  Handle malformed responses, gateway `error` events and disconnects with one
  diagnostic and return to idle.
- Retain the one-second microphone progress watchdog and 30-second thinking
  deadline. Allow up to 25 seconds for the first result data after stop,
  subject to the controller's overall thinking deadline. Keep
  transport I/O off the interaction loop. Retain each ring slot until the
  client has finished reading it. Fail on sustained backpressure or an
  incomplete send to avoid gaps. Preserve busy-touch, sleep/wake and blink
  behavior. Worker cleanup acknowledges release before another tap can start.
  Discard stale results by request ID and require a fresh tap after failures.
- Evaluate [arduinoWebSockets](https://github.com/Links2004/arduinoWebSockets)
  on the existing CoreS3 Arduino target. Pin a release only after checking
  bounded connect, send, receive and cleanup behavior. Confirm the client
  cannot modify ring PCM during masking. Use a bounded scratch frame if needed.
- T2 evaluation chose the existing nonblocking lwIP socket and incremental
  upload seam for the WebSocket adapter. In arduinoWebSockets 2.7.2, upgrade
  headers use `readStringUntil`, and framework network writes reset retries
  on positive progress. The current socket seam supports explicit byte bounds,
  elapsed-time deadlines and partial-write offsets in native tests. Keep
  bounded upgrade parsing, outbound masking, control frames and fragmented
  incoming messages in that adapter.

## Ordered tasks

### T1. Validate the gateway contract and add the firmware protocol codec

**Scope and ownership.** Device endpoint and JSON message codec in
`TranscriptionProtocol` or a companion source/header and native protocol tests.

**Dependencies.** The pinned gateway contract above.

**Acceptance.** The codec recognizes readiness, errors and final transcript
events, emits the stop message, validates the configured endpoint, and handles
empty, escaped, multibyte, oversized and malformed inputs with bounded storage.
Replay a known speech fixture against the pinned gateway at 20 ms intervals,
starting after readiness, and confirm one final result after stop. Also verify
that disconnecting without stop cannot deliver a result into the next session.
Use synthetic or prerecorded test audio for the upstream check.

**Checks.** Demonstrate failing native contract tests before implementation.
Run `pio test -e native` and `pio run -e m5stack-cores3`. Record the paced
gateway replay result and prerequisites. These checks do not flash hardware.

**Proposed commit.** `feat(transcription): add the gateway voice protocol codec`

**Status and evidence.** Implemented and independently reviewed with PASS in
round 1 of 3 on 2026-12-01.
The baseline remains `7dfd1375bcf6822ff337093a256ced4bc8705b22` on
`feat/websocket-transcription`. The approved plan was the only pre-existing
local change. Owned files are `include/TranscriptionProtocol.h`,
`src/TranscriptionProtocol.cpp`, `test/test_transcription/test_main.cpp`,
`test/README`, and this plan's T1 evidence. HTTP callers remain supported until
T2. No files were staged, committed, pushed or flashed by the developer.

- The codec accepts the exact numeric IPv4 `ws://.../v1/voice` endpoint and
  emits `{"type":"audio.stop"}`. It recognizes ready, transcript and error
  events; valid unknown event types are ignored after full JSON validation.
  Fragment assembly waits for the final fragment. Status stays latched until
  an explicit reset; decoded transcript length includes embedded NUL bytes.
- The caller provides separate 12,544-byte JSON and 2,049-byte transcript
  buffers, avoiding allocation during parsing and allowing worker-owned storage
  outside the small task stack. The aggregate JSON bound permits 2,048 decoded
  bytes even with six-byte JSON escapes; nesting is limited to 16 containers.
  Malformed JSON/UTF-8, invalid surrogate pairs, ambiguous root type/text fields
  and oversized input/output fail without publishing partial text.
- RED: after adding tests and an inert API scaffold, before implementing the
  codec, `/Users/france/.platformio/penv/bin/pio test -e native -f test_transcription`
  exited 1: the seven HTTP cases passed, eight new behavior cases failed, and
  the new malformed-rejection case passed against the reject-all scaffold.
- GREEN: the same focused command exited 0 with 16/16 cases. The full
  `/Users/france/.platformio/penv/bin/pio test -e native` exited 0 with 58/58
  cases. `/Users/france/.platformio/penv/bin/pio run -e m5stack-cores3` exited 0:
  RAM 54,700/327,680 bytes (16.7%), flash 1,101,671/6,553,600 bytes (16.8%).
  Compiler warnings were limited to unused variables in the M5GFX dependency.
- Parent-supplied gateway evidence: in the pinned gateway `27b75ab` temporary
  checkout `/tmp/stackchan-ws-replay.CwOrl6/gateway/server`,
  `npm ci --no-audit --no-fund` and `npm run build` exited 0.
  `node /tmp/stackchan-ws-replay.CwOrl6/replay.cjs`
  exited 0 against the real `/v1/voice` server on loopback, replacing only
  `OpenAIRealtimeWS` with a deterministic fixture. A pre-ready audio frame was
  dropped. Five 640-byte frames paced 20 ms apart then disconnect closed the
  upstream with zero commits. A fresh session sent ten paced frames, one stop,
  exactly one upstream commit, 9,600 resampled 24 kHz bytes and one final
  transcript, with no result leaking from the cancelled session.
- The gateway check used synthetic audio and stubbed upstream inference.
  No `OPENAI_API_KEY` was available, so live known-speech transcription remains
  unverified. CoreS3 behavior was not tested and no upload was run. T1 does not
  integrate WebSocket framing or sockets; configured transport and device
  behavior checks remain with T2.
- The developer used the configured `developer` role with
  `gpt-6.1-sol` and `xhigh` reasoning for bounded JSON and UTF-8 handling.
  The independent `code_reviewer` used separately selected
  `gpt-6.2-astra` and `xhigh` reasoning. The reviewer reran all 58 native
  cases and the CoreS3 build, matched the complete frozen candidate, and checked
  5,600 fragmented/truncated JSON inputs. Their paced synthesized-speech gateway
  replay sent 86 frames and produced one commit with 82,560 resampled bytes and
  one final event through the deterministic upstream stub. No blocking findings.

### T2. Use WebSocket for tap-to-transcribe on CoreS3

**Scope and ownership.** `RobotTranscription`, the upload state machine, tap
admission in `RobotController` and `RobotStateMachine`, PlatformIO dependency
and native test setup, configuration example, and setup and verification docs.
Replace HTTP-only firmware code and its tests as part of the transport switch.

**Dependencies.** T1. Hardware testing requires authorized CoreS3 access.

**Acceptance.** Each accepted tap produces at most one session. Capture begins
after `audio.ready`. Ordered PCM arrives during recording and the exact tail
precedes one stop. A quiet tap closes without stop. Missing readiness, network
loss, stalls, early or late transcripts, and slow cleanup cannot print stale
results or start a second capture. On the device, the next eligible tap works
after cleanup and the face stays responsive through repeated cycles.

**Checks.** Demonstrate failing native session/admission cases first where
practical. Run `pio test -e native`, `pio run -e m5stack-cores3`, and
`node --test backend/server.test.mjs` for the bundled backend regression.
These commands do not flash hardware. On an authorized CoreS3, verify delayed
readiness, first audio arrival before capture ends, normal and quiet taps,
Wi-Fi loss and recovery, stalls and ring overflow, repeated presses, sleep/wake
and blink recovery. Record tap-to-listening time, ring high-water mark and free
internal heap over repeated sessions.

**Proposed commit.** `feat(transcription)!: switch tap-to-transcribe to websocket`
with a `BREAKING CHANGE:` footer covering the gateway and config migration.

**Status and evidence.** Starting from clean `feat/websocket-transcription`
at `f76f451e89fa401dbd7e8ab6fc5abacf23deb53f` after T1's independent PASS
and task commit. The only existing local edit was implementer-owned plan metadata
recording the adapter decision and T2 baseline; it was preserved. The ignored
`include/LocalConfig.h` was neither read nor changed.

Owned files are the controller/state and transcription/upload source/header pairs,
`TranscriptionProtocol`'s obsolete HTTP removal, native controller/stream/codec
and controller-lifecycle tests, native fixture/configuration setup,
`include/LocalConfig.example.h`, `README.md`, `test/README`,
`backend/README.md`, and this plan's T2 evidence. No PlatformIO dependency change
was needed. T1's voice codec, audio capture implementation and gateway are reused.
The developer did not stage, commit, push, flash, or delegate.

- Admission now assigns an ID at the accepted tap and prepares while IDLE. The
  worker publishes readiness only after validated upgrade plus `audio.ready`;
  main starts the mic, borrows the ring and publishes attachment afterward.
  Pending request ownership is independent of that borrow, so startup failures
  and slow close still block new taps until acknowledgment.
- The nonblocking adapter validates the expected SHA-1/base64 accept, bounded
  headers and RFC6455 frame fields. Each PCM frame is masked into fixed scratch
  storage and its ring slot stays reserved until every socket write completes.
  Text continuations, interleaved ping/pong, bounded close replies, JSON limits,
  early-result phase latching and exact tail/stop ordering use native-tested code.
  Close after a valid transcript is immediate best effort and cannot turn that
  accepted result into a close-write failure. Cancellation aborts without stop.
- RED before the admission change:
  `/Users/france/.platformio/penv/bin/pio test -e native -f test_controller`
  exited 1: the new preparation test expected IDLE but observed LISTENING; the
  previous 22 controller cases passed. A later focused late-connect case also
  failed before its fix with
  `/Users/france/.platformio/penv/bin/pio test -e native -f test_stream` (exit 1).
  The header write budget now begins at the first socket poll, while TCP connect
  still counts against the ten-second total readiness deadline.
- Initial candidate GREEN `/Users/france/.platformio/penv/bin/pio test -e native` exited 0:
  57/57 cases (25 controller, 15 stream, eight audio, nine voice codec).
  Coverage includes delayed/missing ready, busy taps and cleanup, watchdog
  boundaries and rollover, 70-second capture, partial writes and unchanged PCM,
  initial/trailing quiet and minimum activity, joined exact tail and one stop,
  cancellation during a write, fragmented/oversized/malformed/early responses,
  embedded NUL, gateway errors/EOF, trickle backpressure and late readable data.
- `/Users/france/.platformio/penv/bin/pio run -e m5stack-cores3` exited 0 in
  the checkout: RAM 34,788/327,680 bytes (10.6%), flash
  610,343/6,553,600 bytes (9.3%). Missing the new WS key allows the linker to
  discard the worker, so a second configured build was required.
- A clean temporary source copy was populated from `git ls-files` working-tree
  contents, excluding all ignored files, then given only `DUMMY_WS` Wi-Fi values
  and `ws://192.0.2.1:3000/v1/voice` in its own local header. The same build
  command exited 0 in
  `/var/folders/fg/ntpjkv552bn0ktx4lkp_j0gr0000gn/T/stackchan-t2-configured-iu6f2l5h`:
  RAM 67,284/327,680 bytes (20.5%), flash 1,107,831/6,553,600 bytes (16.9%).
  Resolved platform/framework were Espressif32 8.0.0 / Arduino ESP32 3.3.12,
  M5Unified 0.3.0, M5GFX 0.3.1. An initial compile exposed the framework's removed
  `mbedtls_sha1_ret` API; the installed `mbedtls_sha1` API builds successfully.
- `node --test backend/server.test.mjs` exited 0 with 44/44 legacy-backend tests.
  `git diff --check` and local documentation path checks exited 0. The initial
  candidate had no untracked files; its complete tracked diff was supplied.
- Parent-run real TCP replay used production `RobotAudio`, `TranscriptionUpload`
  and voice codec against the pinned gateway at `27b75ab`, replacing only upstream
  inference with a deterministic fixture. A paced 150-frame quiet session closed
  without a transcript or commit. A fresh ten-active/150-quiet-frame session
  delivered one stop, one upstream commit, 153,600 resampled 24 kHz bytes and one
  final transcript, with both sockets cleaned up. The fixture also passed with
  AddressSanitizer and UndefinedBehaviorSanitizer; no findings were reported.
- Native fixtures and loopback replay do not prove CoreS3 I2S continuity, RTOS
  scheduling, real Wi-Fi/close timing, microphone quality or face responsiveness.
  No authorized device upload was assigned. CoreS3 tap-to-listening latency,
  first PCM before capture end, quiet/normal taps, repeated use, Wi-Fi recovery,
  stalls/overflow, ring high-water/internal heap, sleep/wake and blink recovery
  remain pending. No OpenAI key was available; live upstream recognition remains
  unverified. The candidate is ready for independent review, not hardware-confirmed.

**Corrections after independent review.** Following the user's explicit retry,
the implementer reported CHANGES_REQUESTED from review round 1. The same T2
task and developer/reviewer pair continue; review counting remains with the
implementer. The four findings and their corrections are:

- Early text could hide behind the 256-byte receive poll and be accepted after
  stop. A shared 256-byte/16-read budget now drains currently readable input to
  would-block before stop, including each partial stop write. Budget exhaustion
  defers stop to the next poll. Regressions cover 257 control bytes before early
  text, a multi-poll control backlog, injection during the last PCM write and a
  partial stop. A would-block read establishes only the current observed boundary;
  later network arrivals cannot be globally ordered against local writes.
- Readiness previously published LISTENING and its watchdog before mic startup
  and ring attachment. Readiness now requests startup while remaining IDLE;
  `captureAttached(now)` publishes LISTENING using the post-start timestamp only
  after both operations succeed. Production-controller lifecycle tests compile
  `RobotController.cpp` with real `RobotAudio` and fixture transport/renderer
  methods. They prove 1,500 ms startup work consumes no progress-watchdog time,
  and mic/attachment failure never displays LISTENING. Native support and test
  configuration include this fixture without compiling firmware RTOS methods.
- A complete valid ignored event left the partial-text timer active. It now
  resumes the original 25-second stop-based first-result deadline. Tests accept a
  transcript at 9 seconds and 24,999 ms after an ignored event at 100 ms, and
  reject it at 25,000 ms. Partial-message and control timers stay bounded.
- Two legal coalesced pings previously failed. The single pending Pong buffer now
  keeps the latest payload, as RFC6455 permits. Tests cover coalesced pings during
  capture and while a PCM frame is partially sent; Pong follows the frame boundary.

Correction RED command
`/Users/france/.platformio/penv/bin/pio test -e native -f test_stream -f test_controller_lifecycle`
exited 1 before production fixes: six new assertion failures reproduced the four
findings; the previous 15 stream cases passed. After correction, the focused
stream/lifecycle command exited 0 with 22/22 cases. Final full
`/Users/france/.platformio/penv/bin/pio test -e native` exited 0 with 64/64
(25 controller, 20 stream, two lifecycle, eight audio, nine codec).

The final `/Users/france/.platformio/penv/bin/pio run -e m5stack-cores3`
exited 0 in the checkout: RAM 34,788 bytes, flash 610,439 bytes. The same command
exited 0 in the existing clean dummy-configured copy above after synchronizing
all final production files: RAM 67,284 bytes, flash 1,108,123 bytes. Compiler
warnings remained in M5GFX dependency unused variables. The actual ignored local
header was neither read nor replaced. `node --test backend/server.test.mjs`
again exited 0 with 44/44 cases. `git diff --check`, new-file whitespace and
local documentation paths passed. The new untracked lifecycle test is included
in the complete candidate patch and manifest for independent re-review.

The parent reran the corrected production adapter and pinned real gateway with
AddressSanitizer/UndefinedBehaviorSanitizer, exit 0: 150 quiet frames cancelled
without a commit/result, then a fresh 160-frame valid capture produced one stop,
one commit, 153,600 resampled bytes and one final transcript; both sockets cleaned
up. Upstream inference was still a deterministic fixture. All previously listed
CoreS3 runtime measurements and live upstream recognition remain unverified;
these corrections did not authorize or perform a device upload.

**Cancellation correction after the next review.** The implementer reported
review round 2 CHANGES_REQUESTED: all four preceding fixes passed, but a
cancellation delivered by an input read between the loop guard and stop write
still allowed `audio.stop` to complete. The correction stays within T2: both
session cancellation and attached-audio cancellation are checked after each read
before processing returned bytes, and immediately before every write, including
post-drain partial-stop retries. No API or file-ownership expansion was needed.

`/Users/france/.platformio/penv/bin/pio test -e native -f test_stream` exited 1
before this production fix: three new failures showed a complete stop after
cancellation, 26 remaining partial-stop bytes sent, and readable early text
winning over cancellation; the previous 20 stream cases passed. The same command
then exited 0 with 23/23 cases. These regressions exercise both cancellation
signals, would-block/readable callbacks, partial retries, no further stop bytes
and retained ring ownership until cleanup acknowledgment.

Final validation of this candidate: full
`/Users/france/.platformio/penv/bin/pio test -e native` exited 0 with 67/67
(25 controller, 23 stream, two lifecycle, eight audio, nine codec);
`node --test backend/server.test.mjs` exited 0 with 44/44. Both
`/Users/france/.platformio/penv/bin/pio run -e m5stack-cores3` builds exited 0:
checkout RAM 34,788 bytes / flash 610,439 bytes; clean dummy-configured copy
RAM 67,284 bytes / flash 1,108,195 bytes. The ignored local header was preserved.
Whitespace/new-file and documentation-path checks passed. The parent also reran
this final source over real TCP against the pinned gateway with deterministic
upstream and ASan/UBSan, exit 0: 150 quiet frames cancelled without a commit or
result, then 160 valid frames produced one final result/commit, 153,600 resampled
bytes and both sockets cleaned up, with no sanitizer findings. CoreS3 runtime
measurements and live OpenAI recognition remain pending; no upload was run.

## Review and validation

- Planning checks verified local link paths, plan whitespace, and the
  protocol details in the pinned gateway and firmware source.
  Live upstream transcription and CoreS3 behavior remain to be verified.
- T1 passed independent review in round 1 of 3. T2's same developer and reviewer
  pair completed the correction cycle through the configured implementer.
- T2 used the configured `developer` role with `gpt-6.1-sol` and `xhigh`
  reasoning for session ownership, framing and timing. The independently selected
  `code_reviewer` used `gpt-6.2-astra` and `xhigh` reasoning. An initial
  review attempt ended at a service usage limit without a verdict. The user's
  explicit retry began a new three-round review budget with the same pair.
- T2 passed independent review in round 3 of 3. All five findings from rounds
  1 and 2 are resolved. The reviewer reran 67 native cases, 44 backend cases,
  both firmware builds and the sanitized gateway replay. Their rebuilt
  cancellation probe checked both signals after all 26 partial stop-frame
  lengths and observed no further bytes after cancellation.

## Handoff

- T1 and T2 are delivered as separate reviewed task commits.
- T1 commit is `f76f451 feat(transcription): add the gateway voice protocol codec`.
- T2 commit is `feat(transcription)!: switch tap-to-transcribe to websocket`.
- Configure `ROBOT_TRANSCRIPTION_WS_URL` with the gateway's numeric LAN address
  and `/v1/voice` path before device use. The example and setup instructions
  describe the migration. Physical device behavior and live upstream recognition
  still require validation.
