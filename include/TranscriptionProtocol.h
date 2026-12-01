#pragma once

#include <cstddef>
#include <cstdint>

namespace TranscriptionProtocol
{
  constexpr size_t kMaxTranscriptBytes = 2048;
  constexpr size_t kMaxHeaderBytes = 1024;
  constexpr size_t kMaxLineBytes = 255;

  struct Endpoint
  {
    uint8_t address[4] = {};
    uint16_t port = 80;
  };

  bool parseBaseUrl(const char* url, Endpoint& endpoint);

  constexpr char kVoicePath[] = "/v1/voice";
  constexpr char kAudioStopMessage[] = "{\"type\":\"audio.stop\"}";
  // A transcript can use six JSON bytes (\uXXXX) per decoded ASCII byte.
  constexpr size_t kMaxVoiceMessageBytes = 6 * kMaxTranscriptBytes + 256;
  constexpr unsigned kMaxVoiceJsonDepth = 16;

  bool parseWebSocketUrl(const char* url, Endpoint& endpoint);

  enum class VoiceStatus
  {
    READING,
    READY,
    TRANSCRIPT,
    GATEWAY_ERROR,
    IGNORED,
    MALFORMED,
    TOO_LARGE,
    INVALID_UTF8
  };

  // Caller-owned storage must survive this parser: kMaxVoiceMessageBytes for
  // message and kMaxTranscriptBytes + 1 for text. Keep these out of small task
  // stacks. feed() assembles one WebSocket text message across fragments; only
  // its last fragment has finalFragment=true. reset() starts the next message.
  // Terminal status is latched until reset(). Valid unknown event types return
  // IGNORED; missing/non-string type and duplicate root type/text are malformed.
  class VoiceMessageParser
  {
  public:
    VoiceMessageParser(char* message, char* text);
    void reset();
    VoiceStatus feed(const uint8_t* bytes, size_t count, bool finalFragment);
    VoiceStatus status() const { return currentStatus; }
    size_t textLength() const { return textBytes; }
    size_t messageLength() const { return messageBytes; }

  private:
    char* message;
    char* text;
    size_t messageBytes = 0;
    size_t textBytes = 0;
    VoiceStatus currentStatus = VoiceStatus::READING;
  };

  enum class ParseStatus
  {
    READING,
    COMPLETE,
    HTTP_ERROR,
    MALFORMED,
    TOO_LARGE,
    INVALID_UTF8
  };

  // The caller supplies kMaxTranscriptBytes + 1 bytes, alive for this parser.
  class ResponseParser
  {
  public:
    explicit ResponseParser(char* text);
    ParseStatus feed(const uint8_t* bytes, size_t count);
    ParseStatus status() const { return currentStatus; }
    uint16_t httpStatus() const { return statusCode; }
    size_t textLength() const { return bodyBytes; }

  private:
    char* text;
    char line[kMaxLineBytes + 1] = {};
    size_t lineBytes = 0;
    size_t headerBytes = 0;
    size_t contentLength = 0;
    size_t bodyBytes = 0;
    uint16_t statusCode = 0;
    ParseStatus currentStatus = ParseStatus::READING;
    bool sawCr = false;
    bool inBody = false;
    bool haveLength = false;
    bool haveType = false;

    void finishLine();
  };
}
