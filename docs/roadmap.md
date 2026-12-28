# Roadmap

Updated on 2026-12-26 to record on-device wake-word detection.
This roadmap has no delivery estimates. Future work remains
subject to the user's priorities.

## Completed: establish a reliable interactive face

**Outcome:** A CoreS3 displays an expressive face, responds to touch, blinks
while awake, sleeps after inactivity, and wakes into its prior awake state.
The user confirmed the original milestone on CoreS3; see the historical
[validation record](plan/interactive-face-validation.md) and
[product brief](product-brief.md). The reviewed baseline included the sleep/wake
fix in `3313304`; the exact flashed revision and detailed scenario logs were
not supplied.

| Area | Observed implementation | Validation evidence |
|---|---|---|
| Hardware foundation | PlatformIO environment `m5stack-cores3`, Arduino, M5Unified, USB serial flags | Original milestone user-validated on CoreS3; refactored firmware compiles. |
| Startup and update loop | `M5.begin`, serial initialization, `M5.update`, robot updates, and a 10 ms loop delay | Previously user-validated on CoreS3. |
| Face states | Idle, listening, thinking, speaking, and sleeping enum values and rendering | Previously user-validated on CoreS3. |
| Touch transitions | Cycles awake states and handles touch while sleeping | Previously user-validated; refactored state decisions covered by native tests. |
| Inactivity and wake | 30-second threshold and previous-awake-state tracking | Original fix committed in `3313304` and user-validated; native boundary/rollover/wake tests pass. |
| Blinking | Approximately 3 seconds open and 150 ms closed while awake | Previously user-validated, including wake recovery; no automated renderer/blink coverage. |
| Automated checks | Native Unity controller suite; see [test instructions](../test/README) | 15/15 pass; results and limitations are in the [controller test plan](plan/controller-unit-tests.md). |

## Completed: local audio record and replay

Local two-second microphone capture and automatic speaker replay replace manual
state cycling. Busy presses are ignored, sleep is idle-only, and a sleeping
press wakes to idle. The 12 current native tests cover decisions, recovery, and
timing; firmware compiles. On 2026-11-24 the user confirmed audio is now working
through hardware validation on CoreS3. The local record/replay milestone is
complete based on that confirmation; see the
[validation record](plan/audio-record-replay.md#hardware-validation-follow-up).

## Completed: tap to transcribe with silence-stop

An idle tap records until sustained silence or a ten-second cap and submits
one variable-length request to the disposable local Whisper backend. Quiet or
brief-noise captures return idle without uploading. Thinking remains responsive.
A transcript or no-speech message prints once, then the robot returns idle.
Readiness rejects disconnected taps. Separate 11/30-second watchdogs recover
capture/request failures. Worker ownership prevents buffer reuse after a logical
timeout. The controller discards late results by request ID and handles idle
sleep and wake-to-idle.

The user confirmed the flow works on CoreS3 on 2026-11-24. All 34 native cases
(19 controller, 8 audio, 7 protocol) and the firmware build passed for the
five-second pause settings. Earlier backend validation passed 33 tests, and a
real ten-second local-model request returned words beyond the old two-second
cutoff. See the [CoreS3 confirmation and automated evidence](plan/speech-silence-stop.md#cores3-validation-follow-up).

## Implemented: cloud mascot and standalone playground

The default firmware displays procedural cloud expressions during the voice
lifecycle. A separate offline build exercises all nine states with touch and
Serial controls. Both builds and the native suite pass. CoreS3 panel behavior,
touch and voice coexistence, frame timing and available memory remain device
checks. [Implementation and validation record](plan/cloud-mascot.md)

## Implemented: animated cloud expression accessories

The upper-right fan follows the cloud in listening, speaking, happy,
surprised, and touched. Speaking uses queued reply PCM levels. Sleepy shows
three staggered Zs that grow as they rise and fade at the top. Confused shows
a drifting question mark, and thinking keeps its three sequential dots. The
standalone playground can exercise every cue. Native tests cover pose
transitions, raster placement and queued audio amplitude. Both firmware
environments build. CoreS3 checks still cover visual timing and readability,
panel edges and flicker, frame timing, and alignment between the speaking
marks and audible playback.
[Playground controls and device verification](cloud-mascot.md#device-verification)

## Implemented: configurable on-device wake word

`#define ROBOT_WAKE_WORD "Hi StackChan"` in `include/LocalConfig.h` enables the WakeNet
model on the CoreS3. A match from idle or the sleeping face starts the
WebSocket voice flow. The microphone retains command frames in a 320 KiB PSRAM
buffer during the ten-second readiness window. Tap-to-talk remains available.
Native tests exercise model fallback, capture ordering and ownership, timeout
recovery, speaker rearming, and touch priority.
[Model and configuration setup](../README.md#say-hi-stackchan)

The first device check reported a `LoadProhibited` reboot just after WakeNet
initialization. The linked WakeNet9 reset routine reads beyond its queue table.
The firmware now uses the fresh model at boot and recreates the detector when
rearming after inference. Native regressions cover both paths and tap fallback
if the detector cannot restart. On 2026-12-26, the user confirmed successful
operation on CoreS3 after flashing the reset fix.

Detailed CoreS3 validation remains pending. Check repeated voice turns, the
start of an immediate command, latency
to the listening pose, detection in room noise, false triggers during speaker
playback, Wi-Fi loss and recovery, ring high-water, minimum free internal heap,
animation timing, and repeated sleep/wake and blink recovery. Check ordinary
tap-to-talk with the model enabled, absent, and disabled. Verify that gateway
audio starts after `audio.ready` and that silence-stop and reply playback
continue to work. Record the flashed revision, test conditions, and results.
Earlier development Mac probes measured up to 2.17 seconds before readiness.
[Gateway timing evidence](plan/gateway-audio-playback.md)

## Remaining verification detail

Playback now uses 80% master speaker volume for voice replies and local replay.
The mixer uses M5Unified's CoreS3 default magnification of 4 in place of the
firmware override of 12. Native tests check both settings on successive replies.
Listening on CoreS3 is still needed to confirm loudness and clarity.

Device evidence is user-reported. The exact flashed revision, Serial logs,
cycle counts, and per-scenario results for clip tails, busy touches, sleep/wake,
blink recovery, and driver cleanup remain unrecorded. The earlier third-attempt
playback issue has no confirmed diagnosis in this record.

## Development workflow

The CoreS3 build pins Espressif32 8.0.0 (Arduino-ESP32 3.3.12) for the WebSocket
handshake's Mbed TLS API. The build fix was verified on the host. The existing
CoreS3 voice regression checks above still require a device run.

The planning and review documents are adapted from `doc-ai-node`; see the
[migration plan](plan/development-workflow.md) for the source revision,
decisions, and checks. That migration did not validate hardware; the later user
confirmation and controller-test results are recorded separately above.

## Next

Detailed device regression scenarios are listed in the
[transcription checklist](plan/tap-to-transcribe.md#t3-connect-tap-recording-to-transcript-results).
Future feature choices are in the [backlog](feature-backlog.md).
