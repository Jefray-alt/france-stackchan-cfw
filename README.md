# France Stack-chan firmware

Custom firmware for an M5Stack CoreS3, built with PlatformIO, the Arduino
framework, and M5Unified. A mouthless cloud mascot animates the idle, listening,
thinking, speaking, and sleeping interaction states. An idle
tap opens a fresh WebSocket to the StackChan voice gateway. Speak when the
listening face appears; its reply plays through the CoreS3 speaker as it arrives.
Optional reply text appears once as `Assistant:` in Serial.
The WebSocket path still needs CoreS3 and live upstream validation. Earlier local
record/replay and HTTP transcription were user-validated on 2026-11-24; those
observations do not validate this transport migration.

## Repository

- `platformio.ini`: board, framework, dependencies, USB flags, and serial speeds.
- `src/main.cpp`: hardware initialization and the main update loop.
- `src/RobotController.cpp`: touch input, rendering, and state-change logging.
- `src/RobotStateMachine.cpp`: hardware-independent state and inactivity decisions.
- `src/RobotAudio.cpp`: reusable PSRAM capture ring, bounded record/replay clip, and audio lifecycle.
- `src/RobotTranscription.cpp`: persistent Wi-Fi/socket worker and stream/result handoff.
- `src/TranscriptionUpload.cpp`: bounded WebSocket upgrade, masked frames and concurrent receive handling.
- `src/TranscriptionProtocol.cpp`: bounded gateway JSON messages and UTF-8 validation.
- `src/FaceRenderer.cpp`: frame scheduling and RGB565 transfer to M5GFX.
- `src/CloudMascotRenderer.cpp` and `src/MascotAnimation.cpp`: procedural cloud drawing and state animation.
- `src/MascotPlayground.cpp`: offline touch and serial controls for all nine mascot states.
- `include/`: project headers and the shared `RobotState` enum.
- `lib/`: project-specific libraries; currently contains a placeholder README.
- `test/`: native Unity controller tests and fixture instructions.
- `docs/`: planning documents and the development workflow.
- `.codex/agents/`: implementation coordinator, developer, and reviewer roles.

## Development

Install PlatformIO Core or the PlatformIO IDE extension for VS Code. Run the
commands below from this repository's root, where `platformio.ini` lives.
If working from the parent `stackchan` folder, first run
`cd france-stackchan-cfw`.

Check the CLI and build:

```sh
pio --version
pio run -e m5stack-cores3
```

The first build downloads the configured platform, toolchain, and M5Unified
dependencies. Build output goes under `.pio/`, which is ignored by Git.
If `pio` is unavailable in your shell, use the PlatformIO terminal in VS Code.
For a standard IDE-managed installation, the equivalent executable is
`~/.platformio/penv/bin/pio`.

The default `m5stack-cores3` environment selects `espressif32`, board
`m5stack-cores3`, Arduino, and `m5stack/M5Unified`. A separate `native` environment
runs host tests. M5Unified is pinned to 0.3.0 for its microphone buffer-release
callback.
Other dependency versions remain unpinned; record resolved versions when
investigating differences between machines.

The `mascot-playground` environment builds a standalone animation demo with
serial state controls, simulated audio, and FPS and memory readings. See the
[cloud mascot guide](docs/cloud-mascot.md).

### Upload and serial output

Connect the intended CoreS3 by USB, then list serial ports:

```sh
pio device list
```

Uploading replaces the firmware on the selected device. When ready to flash:

```sh
pio run -e m5stack-cores3 -t upload
pio device monitor -e m5stack-cores3 -b 115200
```

If multiple devices are connected, supply `--upload-port <device-port>` to the
upload command and `--port <device-port>` to the monitor command, replacing
the placeholder with the port from `pio device list`. Close any other serial
monitor before uploading. Exit the monitor with Ctrl+C.

The configured upload speed is 460800 baud and serial output is 115200 baud.
Startup prints `Robot initialized`; state transitions print
`Robot state changed: <number>`. State numbers follow the declaration order
in `include/RobotState.h`.

### Tap to talk

Configure the [StackChan gateway](https://github.com/Jefray-alt/stackchan-http-gateway-node/tree/9915cd74b0e347e6be821bd8a80a7c678f8057bc/server)
and Wi-Fi as below. Tap while idle and speak when the cloud stretches up and its
eyes widen. The tap starts a jelly reaction while the worker opens a fresh
WebSocket and waits for `audio.ready`, with a ten-second total preparation limit.
The listening pose and microphone progress watchdog follow successful microphone
startup and ring attachment. Busy taps during preparation, capture, thinking,
playback and cleanup animate the cloud while the current voice session continues.

Capture uses signed 16-bit little-endian mono PCM at 16 kHz. Start speaking within
three seconds; three consecutive seconds of silence after activity ends capture.
Shorter pauses keep it open. Each 20 ms frame is one 640-byte binary WebSocket
message. Leading audio and the exact final silence frame arrive in order before
one `{"type":"audio.stop"}` message. There is no firmware duration cap.
The face changes to thinking at valid capture end. The gateway sends its reply
as signed 16-bit little-endian mono PCM at 24 kHz in variable-size binary
messages. Playback starts after 200 ms of PCM, or at `response.done` for a shorter
reply. The face shows speaking from the first speaker block through underrun,
rebuffering and final DMA drain. It returns idle only after `response.done`,
speaker completion and worker cleanup. Replies have no total duration cap.
Master and playback channel volume are set to the maximum value, `255`, before
each reply.

The optional `assistant.transcript` prints once as `Assistant: <text>` after
successful playback. An older gateway's terminal `transcript` is still accepted
as a Serial-only `Transcript: <text>` result.

A quiet tap, less than 120 ms of detected activity, or an empty legacy transcript prints
`No speech detected` once. Quiet/noise capture and local cancellation close the
connection without `audio.stop`, so no upstream commit is requested. There is no
automatic replay. The standalone `startRecording()`/`startPlayback()` API retains
its reusable ten-second clip.

Streaming detection uses mean absolute energy on 20 ms frames with a threshold
of 300 PCM units, tuned above the reported CoreS3's measured room noise of
128–253 units per frame. Standalone record/replay retains its 100-unit threshold.
Tune the thresholds in `include/RobotAudio.h` for the microphone and environment;
the initial and trailing quiet windows remain three seconds.
Steady noise can keep capture open and transcription can produce text from noise.


After 30 seconds idle the face sleeps. A sleeping tap wakes to idle; the next
distinct tap starts a session. Completion and failure refresh inactivity. A
disconnected or unconfigured tap prints a diagnostic without recording.
The one-second microphone progress watchdog starts only when capture starts and
uses actual frame-completion time. A separate 30-second thinking deadline starts
at valid capture end and gates initial speaker admission. Once playback starts,
network and speaker progress watchdogs replace that deadline. Failures print one
diagnostic, stop playback and return idle. Late results
are discarded, and a new distinct tap is required after worker cleanup.

### Gateway and local configuration

This firmware requires the existing WebSocket gateway at pinned revision
`9915cd74b0e347e6be821bd8a80a7c678f8057bc`, its internet connection, and an
`OPENAI_API_KEY` on the gateway host. Follow its
[server setup](https://github.com/Jefray-alt/stackchan-http-gateway-node/blob/9915cd74b0e347e6be821bd8a80a7c678f8057bc/server/README.md),
install its packages and set the key in the gateway environment before starting
it. The voice endpoint is `/v1/voice`; the gateway resamples PCM to 24 kHz and uses
OpenAI Realtime for the voice reply. Permit inbound TCP on the selected gateway port.
The bundled [HTTP Whisper backend](backend/README.md) remains a legacy test
service and cannot serve this firmware's WebSocket sessions.

Copy the example only when creating your local configuration:

```sh
cp include/LocalConfig.example.h include/LocalConfig.h
```

Set `ROBOT_WIFI_SSID`, `ROBOT_WIFI_PASSWORD` (empty for an open network), and
`ROBOT_TRANSCRIPTION_WS_URL`, for example `ws://192.168.1.23:3000/v1/voice`.
When migrating an existing ignored header, replace `ROBOT_TRANSCRIPTION_BASE_URL`
with this new key and WebSocket URL. The old HTTP key leaves transcription
unconfigured. Use numeric LAN IPv4, optional port (default 80), and the exact
`/v1/voice` path. Hostnames, TLS, credentials in URLs, queries and fragments are
unsupported. `localhost` on CoreS3 refers to CoreS3, not the gateway computer.
This plain WebSocket transport is for a trusted LAN. Keep real Wi-Fi credentials
and gateway API keys out of committed files; the API key belongs only on the
gateway. Missing configuration still compiles and face/sleep/wake stay usable.

One persistent worker schedules Wi-Fi attempts every ten seconds. Socket I/O
runs off the interaction loop using the existing nonblocking lwIP adapter; no
additional WebSocket dependency is required. Connect, upgrade and readiness share
the ten-second preparation deadline. Each outbound frame must finish within
five seconds, including trickle writes. First relevant reply data may arrive up to
25 seconds after stop, within the controller's 30-second thinking limit. Timely
partial text retains its five-second progress window; an ignored event restores
the original first-result deadline. After relevant reply data arrives, five
seconds without PCM or accepted assistant text fails the stream. Pings and
unrelated events cannot extend this clock. Deliberate socket-read pauses caused
by a full playback ring are excluded; the speaker's separate five-second release
watchdog detects a stalled consumer. Partial frames/messages have their own
five-second progress limit. No redirects or automatic retries are performed.

Serial distinguishes the controller deadlines: `Voice session preparation timed
out (10 seconds)` means readiness did not complete before capture; `Reply timed
out before playback (30 seconds)` means the first playback did not start while
thinking. Both request cleanup before retry. A worker deadline reports
`Transcription failed: transcription transport timed out` separately. The limits
are unchanged; record the full message when diagnosing a slow turn.

The capture ring contains 64 PSRAM frames: 40,960 PCM bytes or 1.28 seconds.
Driver release precedes main-task classification and worker reading. The worker
masks into a fixed scratch frame, preserving ring PCM; the ring slot remains
reserved through the last partial socket write. Queue exhaustion fails the
session rather than accepting gaps. Before completing stop, the worker drains
currently readable input within a finite poll budget, deferring stop when that
budget is exhausted. This prevents already-queued early results from crossing the
stop boundary. A would-block read establishes the current observed boundary;
later network arrivals cannot be globally ordered against local writes.
The reply ring holds 65,536 PSRAM bytes (about 1.36 seconds). The worker reserves
capacity before each PCM read and pauses when full; unread bytes remain in the
socket. It resumes at the same byte when speaker callbacks release space.
WebSocket continuation frames, 64-bit lengths and sample bytes split across
reads or messages are handled incrementally. Each result poll reads at most
8,192 bytes and makes at most 16 reads, giving throughput margin above the
48,000 PCM bytes per second at the worker's 10 ms cadence.

Other receive storage is bounded: upgrade headers 1,024 bytes total/255 per
line, assembled JSON 12,544 bytes and decoded transcript 2,048 UTF-8 bytes.
Optional assistant text beyond the decoded limit is omitted. For oversized raw
JSON, the pinned gateway's canonical type-first `assistant.transcript` event is
validated incrementally and discarded without limiting PCM playback; other
oversized JSON remains an error. JSON and result storage live outside the
worker's 6 KiB task stack. Explicit text length preserves embedded NUL in Serial
output. A legacy transcript cannot complete a reply after any PCM sample byte.
Empty PCM, an unmatched sample byte at `response.done`, malformed data,
EOF or a gateway error fails the reply.

The main task stops and joins the microphone on cancellation. A pending request
exists independently of a ring borrow, including preparation failures. Admission
remains busy until the worker has closed its socket and acknowledged its final
read. SDK close and M5Unified driver cleanup can wait inside library calls;
logical deadlines do not preempt those calls. Exceptional close failure retains
ownership while cleanup retries. Request IDs suppress stale results after a
logical timeout.

### Verification

The [audio playback plan](docs/plan/gateway-audio-playback.md) records current
streaming reply checks and pending live upstream/device validation. The earlier
[WebSocket plan](docs/plan/websocket-transcription.md) records capture transport
checks. A build checks compilation
and linking only. On authorized CoreS3 hardware, check delayed readiness,
tap-to-listening latency, capture upload before capture ends, normal/quiet taps,
Wi-Fi recovery, stalls, overflow, repeated presses, sleep/wake and blink recovery.
Measure capture/reply ring high-water and free internal heap over repeated
sessions. Also check first PCM to audible playback, 24 kHz pitch, maximum volume,
final words, a reply beyond 60 seconds, brief underrun, busy touches during drain
and repeated successful turns after errors. Native tests and builds do not
establish audible continuity or actual speaker volume.

Run deterministic controller tests on the host (requires a C++ compiler):

```sh
pio test -e native
```

This uses Unity and compiles the same state helper as the firmware, with no
device connection or upload. See [test/README](test/README) for fixtures,
coverage, and hardware limitations. There is no separate lint command.

## Planning and development workflow

Read [AGENTS.md](AGENTS.md) and the shared
[development workflow](docs/agent-workflow.md) before implementation.

- [Product brief](docs/product-brief.md): purpose, current boundary, and assumptions.
- [Feature backlog](docs/feature-backlog.md): observed capabilities and proposed work.
- [Roadmap](docs/roadmap.md): source implementation status and validation gaps.
- [Task plans](docs/plan/): focused requirements, decisions, tasks, and evidence.
- [Plan template](docs/plan/template.md): for medium and large code/configuration
  changes. Small changes and documentation-only work do not require a plan file.

### Development agents

The project includes the source workflow's three agent roles:

- [implementer](.codex/agents/implementer.toml): coordinates tasks and reviews;
  retains `gpt-6.1-sol` with `xhigh` reasoning.
- [developer](.codex/agents/developer.toml): implements the assigned task.
- [code_reviewer](.codex/agents/code_reviewer.toml): independently reviews it.

Code changes route through the implementer by default. Developer and reviewer
model settings remain unpinned and are chosen per task. The
[agent workflow](docs/agent-workflow.md#agent-routing-and-review) describes
selection, review rounds, and commit authorization. If the new roles are not
visible in Codex, reload the project or restart Codex before using them; their
presence on disk does not verify live availability.

## Workflow origin

The planning structure and task/review protocol were adapted from
[Jefray-alt/doc-ai-node](https://github.com/Jefray-alt/doc-ai-node/tree/dfb48852723950fe559c61e93e4267ab87217c54),
at commit `dfb48852723950fe559c61e93e4267ab87217c54`. Its root `AGENTS.md`,
`README.md`, `docs/agent-workflow.md`, `docs/product-brief.md`,
`docs/feature-backlog.md`, and `docs/roadmap.md` are the source counterparts.

Web application setup guides and completed task histories were replaced by
firmware guidance and a fresh plan template. The three custom agent TOML files
were also copied and adapted for firmware validation, local edit preservation,
and commit authorization. The source's PR-validation skill was not installed.
