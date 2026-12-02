#pragma once

#include <atomic>
#include "RobotAudio.h"
#include "RobotTranscription.h"

// Bounded, nonblocking RFC6455 client used by both the worker and native tests.
class TranscriptionUpload
{
public:
  struct Io
  {
    virtual ~Io() = default;
    // Positive: copied bytes. -1: would block. -2: error. Read 0: EOF.
    virtual int write(const uint8_t* bytes, size_t count) = 0;
    virtual int read(uint8_t* bytes, size_t capacity) = 0;
    virtual uint32_t randomMask() = 0;
  };

  struct Session
  {
    std::atomic<bool> ready{false};     // Worker -> main, after audio.ready.
    std::atomic<bool> attached{false};  // Main -> worker, after mic + ring borrow.
    std::atomic<bool> cancelled{false}; // Main -> worker, including preparation.
  };

  TranscriptionUpload(RobotAudio& audio, const TranscriptionProtocol::Endpoint& endpoint,
      TranscriptionProtocol::VoiceMessageParser& parser, Session& session, const char* clientKey,
      const char* expectedAccept, uint32_t acceptedAt);
  void update(uint32_t now, Io& io);
  bool done() const { return complete; }
  RobotTranscription::Error error() const { return currentError; }
  bool hasAudioReply() const { return replyPcm; }

private:
  enum class Phase
  {
    UPGRADE,
    READY,
    STREAM,
    STOP,
    RESULT,
    CLOSING
  };
  RobotAudio& audio;
  TranscriptionProtocol::VoiceMessageParser& parser;
  Session& session;
  Phase phase = Phase::UPGRADE;
  char header[TranscriptionProtocol::kMaxHeaderBytes + 1] = {};
  size_t headerLength = 0;
  size_t headerLineBytes = 0;
  char accept[29] = {};
  uint8_t outgoing[RobotAudio::kFrameSamples * sizeof(int16_t) + 8];
  size_t outgoingLength = 0;
  size_t outgoingOffset = 0;
  uint8_t outgoingOpcode = 0;
  bool frameBorrowed = false;
  uint8_t frameHeader[10] = {};
  size_t frameHeaderLength = 0;
  size_t frameHeaderNeeded = 2;
  uint64_t payloadRemaining = 0;
  size_t controlLength = 0;
  uint8_t control[125];
  uint8_t pendingPong[125];
  size_t pongLength = 0;
  bool pongPending = false;
  bool frameFinal = false;
  uint8_t opcode = 0;
  uint8_t messageOpcode = 0; // Fragmented data message, independent of controls.
  bool dataStartedInResult = false;
  uint32_t lastTextProgress = 0;
  bool complete = false;
  bool resultData = false;
  bool replyProgress = false;
  bool replyPcm = false;
  bool assistantReceived = false;
  bool oddSample = false;
  uint8_t sampleByte = 0;
  bool readsPaused = false;
  uint32_t lastUpdateAt = 0;
  uint32_t lastReplyProgress = 0;
  size_t closeLength = 0;
  RobotTranscription::Error closingError = RobotTranscription::Error::NONE;
  uint32_t acceptedAt;
  uint32_t writeStartedAt = 0;
  bool writeClockStarted = false;
  uint32_t responseStartedAt = 0;
  uint32_t lastReadProgress = 0;
  RobotTranscription::Error currentError = RobotTranscription::Error::NONE;

  void finish(RobotTranscription::Error error);
  void beginClose(RobotTranscription::Error error, const uint8_t* payload, size_t count);
  bool upgraded();
  // True only after observing would-block. Budget exhaustion keeps stop deferred.
  bool receive(uint32_t now, Io& io, size_t& remainingBytes, unsigned& remainingReads);
  void receiveByte(uint8_t byte, uint32_t now);
  void endFrame(uint32_t now);
  void voiceEvent(uint32_t now);
  bool binaryPayload() const;
  bool cancelled() const;
  void sendFrame(uint8_t opcode, const uint8_t* payload, size_t count, uint32_t now, Io& io);
};
