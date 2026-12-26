# Stack-chan cloud mascot

The default CoreS3 firmware displays the cloud throughout the existing voice
turn. A press starts a 1.7-second jelly reaction as the controller handles the
press. The reaction settles over the underlying pose, so listening can appear
while the wobble is still fading. The standalone playground exercises all nine
states with the same animation engine and renderer. It runs with the display,
touch and USB Serial and skips Wi-Fi, gateway, microphone and speaker setup.

## Build and flash

From the repository root, build the playground and optionally verify the normal
firmware and native tests. The commands in this first block compile or test on
the host.

```sh
pio run -e mascot-playground
pio run -e m5stack-cores3
pio test -e native
```

For an IDE-managed PlatformIO installation, substitute
`~/.platformio/penv/bin/pio` if `pio` is unavailable on your PATH.

Connect the intended CoreS3 over USB and identify its port. The upload command
replaces the firmware on the selected device.

```sh
pio device list
pio run -e mascot-playground -t upload --upload-port <device-port>
pio device monitor -e mascot-playground --port <device-port> -b 115200
```

Replace `<device-port>` with the port from `pio device list`. To restore the
normal firmware, close the monitor and upload `m5stack-cores3` using the same
port. Follow the regular configuration instructions for voice turns. The
playground code is excluded from that environment. [Firmware setup](../README.md#development)

## Offline controls

Tap anywhere above the bottom fifth of the display for a wobble. Tap the bottom
fifth to select the next state. Holding a finger down produces one press.
Send lowercase serial commands terminated by Enter. `help` lists the commands.

| Command | Effect |
| --- | --- |
| `state idle` | Float gently, breathe, glance and blink at randomized 3–6 second intervals at default speed. |
| `state listening` | Rise and stretch upward with wider eyes and three gently pulsing attention marks. |
| `state thinking` | Sway and tilt while the eyes glance and three overhead dots pulse in sequence. |
| `state speaking` | Pulse the cloud and its three upper-right marks with simulated or manually set amplitude. |
| `state happy` | Loop a bounce with smiling eyes and three energetic excitement marks. |
| `state sleepy` | Settle lower with slow breathing, relaxed eyes, and three ascending `z z Z` symbols. |
| `state confused` | Tilt and glance sideways with narrowed eyes and a floating question mark. |
| `state surprised` | Jump and stretch as three marks expand rapidly and settle into a gentler pulse. |
| `state touched` | Play the jelly reaction with a brief burst of three marks, then restore the latest persistent state. |
| `next` | Advance one state and stop the demo if it is running. |
| `demo` | Toggle automatic cycling through all nine states, with 3.2 seconds per selection. |
| `speed 1.5` | Set animation speed. The supported range is 0.25–3. Temporary reaction durations stay in real time. |
| `amplitude 0.8` | Set a constant amplitude, clamped to 0–1. |
| `amplitude auto` | Restore the default simulated audio envelope. |
| `react happy 2000` | Play a temporary reaction for 2,000 ms. If the duration is omitted, it defaults to 1,700 ms. |
| `info` | Report the display dimensions, flash size and detected PSRAM. |

Run `state speaking`, then send `amplitude 0`, `amplitude 0.8`, and
`amplitude auto` to compare the fan's response to quiet and loud input.
Leave `state sleepy` active to watch each staggered Z start small near the
cloud, grow as it rises, and fade at the top before reappearing at the bottom.
Each Z spends 2.5 seconds on the path at default speed. Switch to
`state confused` or `state idle` to check that the symbols clear. Run `state thinking`,
`react happy 2000`, and `state listening` during the happy reaction to check
that the cloud returns to listening. Manual state selection and bottom taps
stop demo cycling. A tap higher up adds a touch reaction during the demo.

## Customize

- Change silhouette control points and the four RGB565 gradient stops in
  [CloudMascotRenderer.cpp](../src/CloudMascotRenderer.cpp). The renderer scales
  the 320 × 240 design to the detected viewport and moves the lobe control
  points with the current pose.
- Tune positions, deformation, eye curves, frequencies and blending in
  [MascotAnimation.cpp](../src/MascotAnimation.cpp). That file also defines blink
  intervals and the default touch reaction duration.
- Set the frame target in [FaceRenderer.h](../include/FaceRenderer.h). The
  scheduler targets 30 FPS and skips missed deadlines. Measure timing and
  touch and voice behavior on the board before increasing the target.

The display adapter uses one 3,840-byte RGB565 strip in internal RAM, with a
cached 512-byte gradient and fixed geometry storage. Each frame composites
the union of the previous and current pose bounds, including the shadow and
accessories. M5GFX writes the completed strips to the panel. A 320 × 240 RGB565
frame would require 153,600 bytes. The renderer operates independently of PSRAM.
The default firmware still uses its existing PSRAM allocations for audio.

## Expression integration

Call the public `FaceRenderer` methods from the robot's update loop.

```cpp
face.setState(MascotState::THINKING);
face.playReaction(MascotState::HAPPY, 2000);
face.setState(MascotState::SPEAKING);
face.setAudioAmplitude(0.8f);
```

`setState` selects a persistent pose and `playReaction` overlays it temporarily.
The latest persistent state resumes on expiry. `getState` reports the active
expression. The robot maps its existing voice stages to idle, listening,
thinking and speaking, and maps its sleeping stage to sleepy. During a voice
reply the robot passes the mean absolute level of the oldest queued PCM block
through `setAudioAmplitude`. This follows the speaker queue at block granularity.
A future caller can map an `expression` event's `state` and `duration` to these
methods. Gateway event `intensity` remains future integration work.

## Device verification

Every five seconds the playground reports completed frames per second, average
and maximum render time in microseconds, free and minimum heap, free and largest
internal blocks, and free PSRAM. `info` reports physical display dimensions and
detected flash and PSRAM while the monitor is open. The board profile specifies
ESP32-S3 and 16 MB flash. A PSRAM reading of zero means the renderer is running
with internal memory alone.

1. Run `demo` for several cycles. Check legible silhouettes, gradient and eye
   arcs, three separated cream strokes in the active states, and smooth
   accessory transitions. Check for clipping, stale pixels, flicker and panel
   tearing during bounces and touch wobble.
2. Watch idle for several blink intervals and try both touch zones, repeated
   presses, and reaction interruption. Check the reading from `info` and record
   the FPS and heap range over repeated cycles.
3. Flash the default firmware and configure the existing voice gateway. Check
   quiet taps, listening and speaking cues, audible continuity, busy touches,
   repeated turns, Wi-Fi recovery and idle sleep/wake. Compare the speaking
   marks against quiet and loud parts of a reply to assess audio alignment.

The [implementation record](plan/cloud-mascot.md) lists the completed host and
build checks. Actual device FPS, flicker, touch, PSRAM and voice coexistence
remain hardware validation items.
