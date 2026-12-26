# CoreS3 cloud mascot animation

**Status:** In progress.

**Outcome:** CoreS3 displays an expressive, mouthless cloud throughout the
existing voice interaction and offers an offline playground for all nine states.

## Baseline and scope

- Branch `feat/cloud-mascot` starts at `00df028ca930f6dd438387eee6074ff70e636508`.
  The worktree was created in the requested empty workspace from the clean
  neighboring `france-stackchan-cfw` checkout. No local edits were present.
- The target is PlatformIO `m5stack-cores3`, ESP32-S3 with Arduino and M5Unified
  0.3.0. M5GFX configures ILI9342-series CoreS3 panels and FT5x06 touch. The
  board profile specifies 16 MB flash and enables PSRAM support. Detect display
  dimensions and PSRAM at runtime to confirm the attached unit's configuration.
- `RobotController` polls touch, `RobotStateMachine` owns the voice lifecycle,
  and `FaceRenderer` draws directly to `M5.Display`. Capture and playback use
  their existing PSRAM buffers. The transcription worker owns networking.
- Scope includes the renderer, nine animations, touch overlay, standalone mode,
  firmware and host validation, and device instructions. Gateway changes and
  measurement of live PCM amplitude are future integrations. The mascot exposes
  normalized amplitude and expression APIs for callers on the animation loop.
- The three tasks keep animation math, firmware integration, and playground
  verification individually reviewable while delivering the requested scope.

## Requirements and decisions

- Preserve the voice controller's touch and timeout decisions. A touch also
  starts a 1.7-second visual overlay, after which the newest persistent state
  resumes. Updating a persistent state during an overlay must leave the overlay
  intact. Explicit interruptions start from the currently displayed pose.
- Render an asymmetrical three-lobe cloud at approximately 65% of the viewport
  width and 60% of its height with the supplied colors, dark morphing eyes, and
  shadow. Use screen-relative geometry, a cached RGB565 gradient, and reusable
  strip storage across the dirty region, including the previous pose. A full
  320 × 240 RGB565 frame would cost 153,600 bytes. Bounded strip storage keeps
  animation independent of PSRAM and leaves heap available for voice work.
- Target 30 frames per second on the existing loop. Schedule against elapsed
  time, avoid allocations in the render path, and measure frame throughput
  before considering 60 FPS. Report display and memory values through Serial.
- The playground uses a separate PlatformIO environment and bypasses voice
  setup. Touch can exercise cycling and the jelly reaction. Serial selects
  states, speed, simulated amplitude, temporary reactions, and a nine-state demo.

## Ordered tasks

### T1. Implement procedural animation and state control

**Scope and ownership:** Add a platform-independent animation engine and
the public state type, with focused native tests and test configuration.

**Acceptance:** Nine distinct time-dependent poses. Smooth transitions and
eye morphs, seeded blink scheduling at 3–6 seconds, normalized audio input,
real-time reaction expiry, idempotent persistent state requests, and restoration
of the latest persistent state after interrupted reactions.

**Checks:** `pio test -e native`. Exercise pose transitions, timing, clamping,
interruption, and persistent-state restoration without a device.

**Proposed commit:** `feat(mascot): add procedural animation and state control`

**Status and evidence:** Self-reviewed. The new test suite could not compile
before the engine existed. `pio test -e native` then passed all 118 tests,
including seven new timing and state tests.

### T2. Draw the cloud and integrate with CoreS3

**Scope and ownership:** Add the neutral cloud and animated rendering to the
face path. Integrate with `RobotController` and preserve existing worker and
speaker behavior. Add covered rendering checks where practical.

**Dependencies:** T1.

**Acceptance:** Asymmetrical gradient and outline with mouthless eye expressions,
shadow and state accessories. Touch reaches both the mascot and controller.
Frames reuse memory and replace the old and new pose in the same render pass.

**Checks:** `pio run -e m5stack-cores3` and `pio test -e native`. Check physical
panel appearance, touch latency, flicker and voice continuity on an authorized
CoreS3 with the relevant firmware and gateway configuration.

**Proposed commit:** `feat(display): render and integrate the cloud mascot`

**Status and evidence:** Self-reviewed. `pio test -e native` passed all 120
tests, including RGB565 geometry, dirty bounds, and the controller touch hook.
`pio run -e m5stack-cores3` succeeded with 42,292 bytes reported static RAM
and a 641,247-byte program image. Inspected a host raster contact sheet of the
nine states. A follow-up layers the jelly reaction over the persistent pose so
listening can appear while the wobble settles. Native tests then passed 121
cases and the production image built at 641,423 bytes. LCD transfer, touch, and
voice coexistence remain device checks.

### T3. Add the standalone playground and device guide

**Scope and ownership:** Add the playground environment and serial controls,
measurements, and usage documentation. Record build and test evidence.

**Dependencies:** T1 and T2.

**Acceptance:** Every state is reachable offline. Reactions, speed, simulated
audio, and demo cycling work. Serial reports FPS, heap, PSRAM, and viewport.
Production excludes the playground. Documentation covers flashing, tuning,
future expression integration, and on-device verification.

**Checks:** `pio run -e m5stack-cores3 -e mascot-playground` and
`pio test -e native`. Upload and visual checks require authorized device access.

**Proposed commit:** `feat(mascot): add offline animation playground`

**Status and evidence:** Pending approval.

## Review and validation

- The user approved the plan and direct implementation with self-review on
  December 26, 2026. The configured custom roles were unavailable in this session.
- Baseline `pio test -e native` passed all 111 existing tests.
- Baseline `pio run -e m5stack-cores3` succeeded with 34,884 bytes reported
  static RAM and a 621,527-byte program image.
- Keep native outcomes, compiler and linker results, and device observations
  distinct. A build cannot establish visual quality, timing, or responsiveness.

## Handoff

- Record the firmware and documentation paths, commit mapping, assessment
  against acceptance criteria, and any unverified physical-device checks.
