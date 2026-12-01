# Stream CoreS3 audio to the WebSocket gateway

**Status.** Approved on 2026-12-01. T1 candidate is ready for independent review;
T2 remains planned.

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

**Status and evidence.** Planned.

## Review and validation

- Planning checks verified local link paths, plan whitespace, and the
  protocol details in the pinned gateway and firmware source.
  Live upstream transcription, T2 transport checks and device behavior remain
  to be verified.
- T1 passed independent review in round 1 of 3. T2 will use a fresh developer
  and reviewer pair through the configured implementer.

## Handoff

- Implement and independently review T1 and T2 as separate task commits.
