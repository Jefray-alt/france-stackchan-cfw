# On-device wake word

StackChan should start a voice turn when the user says **“Hi StackChan”**. The
CoreS3 detects the phrase using its own microphone and ESP32-S3. The existing
WebSocket gateway transcribes the command and delivers replies.

## Configuration

Enable the feature in the ignored `include/LocalConfig.h` and rebuild the
`m5stack-cores3` firmware. Document the same setting in
[LocalConfig.example.h](../../../include/LocalConfig.example.h).

```cpp
#define ROBOT_WAKE_WORD "Hi StackChan"
```

This selects an installed model by its phrase. The first release supports
`Hi StackChan`. Additional phrases need a matching model and a rebuild. An
unset or empty setting leaves tap-to-talk active. An unsupported phrase or a
missing model gives a startup diagnostic and leaves tap-to-talk active.

## Interaction

- Detect the wake phrase in both idle and the sleeping face. On admission show
  the listening face and open one existing WebSocket voice session. If Wi-Fi
  is unavailable, the sleeping face wakes to idle and the firmware reports
  connection readiness on Serial.
- Keep one microphone capture running through wake detection and session
  preparation. Retain command frames after the frame where WakeNet reports a
  match. Discard earlier frames locally. Send command audio only after the
  gateway sends `audio.ready`.
- Use the existing **10,000 ms** gateway preparation deadline. Prior gateway
  probes measured up to **2.17 seconds** to `audio.ready`. Wake capture uses a
  **512-frame PSRAM ring of 20 ms frames** with room for the continuously
  captured command and queued driver frames. Tap capture uses 64 frames. On
  timeout or buffer exhaustion, cancel the turn and resume detection once
  cleanup is acknowledged. [Gateway timing evidence](../../plan/gateway-audio-playback.md)
- Use the existing silence-stop, thinking, and reply flows. Pause detection
  during a voice turn and reply playback. Resume after cleanup and speaker drain.
  Touch keeps its existing behavior, including waking the sleeping face to idle.
  Give touch priority if both triggers arrive on the same update.
- Treat sleep as the existing face state. The processor and microphone stay
  active for detection when the feature is enabled. Validate detection accuracy,
  responsiveness, and available memory on CoreS3.

## Approaches considered

**WakeNet with the pre-trained “Hi StackChan” model** is the selected approach.
The phrase is acceptable for the first release, a CoreS3 example uses the same
M5Unified microphone stack, and the installed Arduino package provides ESP-SR
libraries. The example ships a separate flash image for the phrase.
[M5Stack StackChan manual](https://docs.m5stack.com/en/StackChan) ·
[CoreS3 WakeNet example](https://github.com/74th/ESP-SR-For-M5Unified)

**microWakeWord with a custom phrase** is an option if the exact phrase changes.
It adds training and a separate runtime integration.
[microWakeWord project](https://github.com/kahrendt/microWakeWord)

**Detection at the gateway** would need continuous microphone uplink while the
robot waits for the phrase. The selected approach keeps that audio on the device.
