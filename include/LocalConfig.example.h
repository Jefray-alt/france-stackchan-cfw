#pragma once

// Copy to include/LocalConfig.h (ignored by Git), then enter local settings.
#define ROBOT_WIFI_SSID "your-wifi-name"
#define ROBOT_WIFI_PASSWORD "your-wifi-password"
// Plain WebSocket, numeric LAN IPv4, optional port (default 80), exact path.
// This is the StackChan gateway computer, not localhost or backend/server.mjs.
// Replaces the older ROBOT_TRANSCRIPTION_BASE_URL HTTP setting.
#define ROBOT_TRANSCRIPTION_WS_URL "ws://192.168.1.23:3000/v1/voice"

// Optional on-device wake word. Install its model before enabling.
// #define ROBOT_WAKE_WORD "Hi StackChan"
