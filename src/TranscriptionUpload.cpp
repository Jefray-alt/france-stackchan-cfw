#include "TranscriptionUpload.h"

#include <cstdio>
#include <cstring>

namespace
{
  using Error = RobotTranscription::Error;
  using VoiceStatus = TranscriptionProtocol::VoiceStatus;

  char lower(char value)
  {
    return value >= 'A' && value <= 'Z' ? value + ('a' - 'A') : value;
  }

  bool equal(const char* left, const char* right)
  {
    while (*left && *right && lower(*left) == lower(*right))
    {
      ++left;
      ++right;
    }
    return *left == *right;
  }

  bool token(char* value, const char* wanted)
  {
    while (*value)
    {
      char* end = std::strchr(value, ',');
      if (end)
      {
        *end = '\0';
      }
      while (*value == ' ' || *value == '\t')
      {
        ++value;
      }
      char* tail = value + std::strlen(value);
      while (tail > value && (tail[-1] == ' ' || tail[-1] == '\t'))
      {
        *--tail = '\0';
      }
      if (equal(value, wanted))
      {
        return true;
      }
      if (!end)
      {
        break;
      }
      value = end + 1;
    }
    return false;
  }

  bool validClose(const uint8_t* bytes, size_t count)
  {
    if (count == 1)
    {
      return false;
    }
    if (!count)
    {
      return true;
    }
    const unsigned code = (bytes[0] << 8) | bytes[1];
    if (code < 1000 || code >= 5000 || code == 1004 || code == 1005 || code == 1006 || code == 1015
        || (code >= 1016 && code < 3000))
    {
      return false;
    }
    // A close reason is UTF-8, with the same scalar restrictions as JSON text.
    unsigned remaining = 0;
    uint32_t scalar = 0;
    uint32_t minimum = 0;
    for (size_t i = 2; i < count; ++i)
    {
      const uint8_t value = bytes[i];
      if (remaining)
      {
        if ((value & 0xc0) != 0x80)
        {
          return false;
        }
        scalar = (scalar << 6) | (value & 0x3f);
        if (--remaining == 0
            && (scalar < minimum || scalar > 0x10ffff || (scalar >= 0xd800 && scalar <= 0xdfff)))
        {
          return false;
        }
      }
      else if (value >= 0x80)
      {
        if (value >= 0xc2 && value <= 0xdf)
        {
          remaining = 1;
          scalar = value & 31;
          minimum = 0x80;
        }
        else if (value >= 0xe0 && value <= 0xef)
        {
          remaining = 2;
          scalar = value & 15;
          minimum = 0x800;
        }
        else if (value >= 0xf0 && value <= 0xf4)
        {
          remaining = 3;
          scalar = value & 7;
          minimum = 0x10000;
        }
        else
        {
          return false;
        }
      }
    }
    return remaining == 0;
  }
} // namespace

TranscriptionUpload::TranscriptionUpload(RobotAudio& audio,
    const TranscriptionProtocol::Endpoint& endpoint,
    TranscriptionProtocol::VoiceMessageParser& parser, Session& session, const char* clientKey,
    const char* expectedAccept, uint32_t acceptedAt)
    : audio(audio), parser(parser), session(session), acceptedAt(acceptedAt)
{
  const auto* ip = endpoint.address;
  const int count = std::snprintf(header, sizeof(header),
      "GET /v1/voice HTTP/1.1\r\nHost: %u.%u.%u.%u:%u\r\n"
      "Upgrade: websocket\r\nConnection: Upgrade\r\n"
      "Sec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\n\r\n",
      ip[0], ip[1], ip[2], ip[3], endpoint.port, clientKey);
  if (count <= 0 || static_cast<size_t>(count) >= sizeof(outgoing)
      || std::strlen(expectedAccept) != 28)
  {
    finish(Error::IO_FAILED);
    return;
  }
  std::memcpy(accept, expectedAccept, 29);
  std::memcpy(outgoing, header, count);
  outgoingLength = count;
  writeStartedAt = acceptedAt;
}

void TranscriptionUpload::finish(Error error)
{
  currentError = error;
  complete = true;
}

void TranscriptionUpload::beginClose(Error error, const uint8_t* payload, size_t count)
{
  // Never interleave control bytes into an already partially emitted frame.
  if (outgoingLength && outgoingOffset)
  {
    finish(error);
    return;
  }
  std::memmove(control, payload, count);
  closeLength = count;
  closingError = error;
  outgoingLength = outgoingOffset = 0;
  phase = Phase::CLOSING;
}

bool TranscriptionUpload::upgraded()
{
  // Parse in-place only after the complete bounded header has arrived.
  char* line = header;
  char* end = std::strstr(line, "\r\n");
  if (!end)
  {
    return false;
  }
  *end = '\0';
  if (std::strncmp(line, "HTTP/1.1 101", 12) != 0 || (line[12] != ' ' && line[12] != '\0'))
  {
    return false;
  }
  bool upgrade = false, connection = false, accepted = false;
  for (line = end + 2; *line; line = end + 2)
  {
    end = std::strstr(line, "\r\n");
    if (!end || static_cast<size_t>(end - line) > TranscriptionProtocol::kMaxLineBytes)
    {
      return false;
    }
    if (end == line)
    {
      break;
    }
    *end = '\0';
    char* colon = std::strchr(line, ':');
    if (!colon || colon == line)
    {
      return false;
    }
    for (char* name = line; name < colon; ++name)
    {
      const unsigned char value = *name;
      if (!((value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z')
              || (value >= '0' && value <= '9') || std::strchr("!#$%&'*+-.^_`|~", value)))
      {
        return false;
      }
    }
    *colon++ = '\0';
    while (*colon == ' ' || *colon == '\t')
    {
      ++colon;
    }
    char* tail = colon + std::strlen(colon);
    while (tail > colon && (tail[-1] == ' ' || tail[-1] == '\t'))
    {
      *--tail = '\0';
    }
    if (equal(line, "upgrade"))
    {
      if (upgrade || !equal(colon, "websocket"))
      {
        return false;
      }
      upgrade = true;
    }
    else if (equal(line, "connection"))
    {
      if (connection || !token(colon, "upgrade"))
      {
        return false;
      }
      connection = true;
    }
    else if (equal(line, "sec-websocket-accept"))
    {
      if (accepted || std::strcmp(colon, accept) != 0)
      {
        return false;
      }
      accepted = true;
    }
    else if (equal(line, "sec-websocket-extensions") || equal(line, "sec-websocket-protocol"))
    {
      return false; // No extensions/subprotocol were requested.
    }
  }
  return upgrade && connection && accepted;
}

void TranscriptionUpload::voiceEvent(uint32_t now)
{
  switch (parser.status())
  {
    case VoiceStatus::READY:
      if (phase != Phase::READY)
      {
        finish(Error::MALFORMED_RESPONSE);
        break;
      }
      phase = Phase::STREAM;
      session.ready.store(true, std::memory_order_release);
      break;
    case VoiceStatus::TRANSCRIPT:
      if (phase == Phase::RESULT && textStartedInResult)
      {
        const uint8_t normal[] = {0x03, 0xe8}; // Normal closure, RFC6455 code 1000.
        beginClose(Error::NONE, normal, sizeof(normal));
      }
      else
      {
        finish(Error::MALFORMED_RESPONSE);
      }
      break;
    case VoiceStatus::GATEWAY_ERROR:
      finish(Error::GATEWAY_REJECTED);
      break;
    case VoiceStatus::TOO_LARGE:
      finish(Error::RESPONSE_TOO_LARGE);
      break;
    case VoiceStatus::INVALID_UTF8:
      finish(Error::INVALID_UTF8);
      break;
    case VoiceStatus::MALFORMED:
      finish(Error::MALFORMED_RESPONSE);
      break;
    case VoiceStatus::IGNORED:
      if (phase == Phase::RESULT)
      {
        // An unrelated complete event is not first transcript data. Restore the
        // original stop-based deadline without granting another 25 seconds.
        resultData = false;
        if (static_cast<uint32_t>(now - responseStartedAt) >= 25000)
        {
          finish(Error::TIMED_OUT);
        }
      }
      break;
    default:
      break;
  }
}

void TranscriptionUpload::endFrame(uint32_t now)
{
  if (opcode == 1 || opcode == 0)
  {
    if (frameFinal)
    {
      parser.feed(nullptr, 0, true);
      fragmented = false;
      voiceEvent(now);
    }
  }
  else if (opcode == 9)
  {
    // RFC6455 permits replying only to the most recently processed pending ping.
    // Keep one bounded payload while any partially written frame finishes.
    std::memcpy(pendingPong, control, controlLength);
    pongLength = controlLength;
    pongPending = true;
  }
  else if (opcode == 8)
  {
    if (validClose(control, controlLength))
    {
      beginClose(Error::IO_FAILED, control, controlLength);
    }
    else
    {
      finish(Error::MALFORMED_RESPONSE);
    }
  }
  frameHeaderLength = 0;
  frameHeaderNeeded = 2;
}

void TranscriptionUpload::receiveByte(uint8_t byte, uint32_t now)
{
  if (phase == Phase::UPGRADE)
  {
    if (outgoingLength || headerLength >= TranscriptionProtocol::kMaxHeaderBytes || byte == 0
        || (byte < 32 && byte != '\r' && byte != '\n' && byte != '\t'))
    {
      finish(Error::MALFORMED_RESPONSE);
      return;
    }
    if ((byte == '\n' && (!headerLength || header[headerLength - 1] != '\r'))
        || (headerLength && header[headerLength - 1] == '\r' && byte != '\n')
        || (byte != '\r' && byte != '\n'
            && ++headerLineBytes > TranscriptionProtocol::kMaxLineBytes))
    {
      finish(Error::MALFORMED_RESPONSE);
      return;
    }
    if (byte == '\n')
    {
      headerLineBytes = 0;
    }
    header[headerLength++] = byte;
    header[headerLength] = '\0';
    if (headerLength >= 4 && std::memcmp(header + headerLength - 4, "\r\n\r\n", 4) == 0)
    {
      if (!upgraded())
      {
        finish(Error::MALFORMED_RESPONSE);
        return;
      }
      phase = Phase::READY;
    }
    return;
  }

  lastReadProgress = now;
  if (frameHeaderLength < frameHeaderNeeded)
  {
    if (frameHeaderLength == 0 && (byte & 15) == 1)
    {
      // Latch arrival phase at the first header byte, even when a length byte
      // arrives only after the final outbound stop frame has completed.
      textStartedInResult = phase == Phase::RESULT;
    }
    frameHeader[frameHeaderLength++] = byte;
    if (frameHeaderLength == 2)
    {
      frameFinal = (frameHeader[0] & 0x80) != 0;
      opcode = frameHeader[0] & 15;
      const unsigned size = frameHeader[1] & 127;
      if ((frameHeader[0] & 0x70) || (frameHeader[1] & 0x80) || size == 127
          || (opcode != 0 && opcode != 1 && opcode != 8 && opcode != 9 && opcode != 10)
          || (opcode >= 8 && (!frameFinal || size > 125)) || (opcode == 0 && !fragmented)
          || (opcode == 1 && fragmented))
      {
        finish(Error::MALFORMED_RESPONSE);
        return;
      }
      if (opcode == 1)
      {
        parser.reset();
        lastTextProgress = now;
        fragmented = !frameFinal;
      }
      frameHeaderNeeded = size == 126 ? 4 : 2;
      if (frameHeaderNeeded == 2)
      {
        payloadRemaining = size;
      }
      controlLength = 0;
    }
    if (frameHeaderLength == frameHeaderNeeded)
    {
      if (frameHeaderNeeded == 4)
      {
        payloadRemaining = (frameHeader[2] << 8) | frameHeader[3];
        if (payloadRemaining < 126)
        {
          finish(Error::MALFORMED_RESPONSE);
          return;
        }
      }
      if (payloadRemaining > TranscriptionProtocol::kMaxVoiceMessageBytes)
      {
        finish(Error::RESPONSE_TOO_LARGE);
        return;
      }
      if (!payloadRemaining)
      {
        endFrame(now);
      }
    }
    return;
  }
  if (opcode <= 1)
  {
    lastTextProgress = now;
    if (phase == Phase::RESULT && textStartedInResult)
    {
      resultData = true;
    }
    const auto status = parser.feed(&byte, 1, false);
    if (status != VoiceStatus::READING)
    {
      voiceEvent(now);
    }
  }
  else
  {
    control[controlLength++] = byte;
  }
  if (--payloadRemaining == 0 && !complete)
  {
    endFrame(now);
  }
}

bool TranscriptionUpload::receive(
    uint32_t now, Io& io, size_t& remainingBytes, unsigned& remainingReads)
{
  uint8_t incoming[256];
  while (remainingBytes && remainingReads && !complete && phase != Phase::CLOSING)
  {
    const size_t capacity = remainingBytes < sizeof(incoming) ? remainingBytes : sizeof(incoming);
    const int count = io.read(incoming, capacity);
    // Cancellation delivered during a read wins over its returned bytes/EOF.
    if (session.cancelled.load(std::memory_order_acquire)
        || (session.attached.load(std::memory_order_acquire)
            && audio.streamStatus() == RobotAudio::StreamStatus::CANCELLED))
    {
      finish(Error::CANCELLED);
      return false;
    }
    --remainingReads;
    if (count > 0 && static_cast<size_t>(count) <= capacity)
    {
      remainingBytes -= count;
      for (int i = 0; i < count && !complete && phase != Phase::CLOSING; ++i)
      {
        receiveByte(incoming[i], now);
      }
    }
    else if (count == -1)
    {
      return true;
    }
    else
    {
      finish(Error::IO_FAILED);
    }
  }
  return false;
}

void TranscriptionUpload::sendFrame(
    uint8_t type, const uint8_t* payload, size_t count, uint32_t now, Io& io)
{
  outgoingOpcode = type;
  outgoing[0] = 0x80 | type;
  size_t start = 2;
  if (count < 126)
  {
    outgoing[1] = 0x80 | count;
  }
  else
  {
    outgoing[1] = 0x80 | 126;
    outgoing[2] = count >> 8;
    outgoing[3] = count & 255;
    start = 4;
  }
  const uint32_t mask = io.randomMask();
  for (unsigned i = 0; i < 4; ++i)
  {
    outgoing[start + i] = mask >> (8 * i);
  }
  for (size_t i = 0; i < count; ++i)
  {
    outgoing[start + 4 + i] = payload[i] ^ outgoing[start + (i % 4)];
  }
  outgoingLength = start + 4 + count;
  outgoingOffset = 0;
  writeStartedAt = now;
}

void TranscriptionUpload::update(uint32_t now, Io& io)
{
  if (complete)
  {
    return;
  }
  if (session.cancelled.load(std::memory_order_acquire)
      || (session.attached.load(std::memory_order_acquire)
          && audio.streamStatus() == RobotAudio::StreamStatus::CANCELLED))
  {
    finish(phase == Phase::CLOSING ? closingError : Error::CANCELLED);
    return;
  }
  if (!writeClockStarted)
  {
    // TCP connection time belongs only to the total preparation deadline.
    writeStartedAt = now;
    writeClockStarted = true;
  }
  if (((phase == Phase::UPGRADE || phase == Phase::READY)
          && static_cast<uint32_t>(now - acceptedAt) >= 10000)
      || (outgoingLength && static_cast<uint32_t>(now - writeStartedAt) >= 5000)
      || (frameHeaderLength && static_cast<uint32_t>(now - lastReadProgress) >= 5000)
      || (fragmented && static_cast<uint32_t>(now - lastTextProgress) >= 5000)
      || (phase == Phase::RESULT
          && static_cast<uint32_t>(now - (resultData ? lastTextProgress : responseStartedAt))
                 >= (resultData ? 5000u : 25000u)))
  {
    finish(phase == Phase::CLOSING ? closingError : Error::TIMED_OUT);
    return;
  }
  // Share one finite receive budget across the initial read and the stop gate.
  // A full budget never proves that all already-readable input was observed.
  size_t receiveBytes = 256;
  unsigned receiveCalls = 16;
  if (phase != Phase::CLOSING)
  {
    receive(now, io, receiveBytes, receiveCalls);
    if (complete)
    {
      return;
    }
  }
  // A fixed poll budget keeps this adapter cooperative, even on a fast socket.
  for (unsigned step = 0; step < 16 && !complete; ++step)
  {
    if (session.cancelled.load(std::memory_order_acquire)
        || (session.attached.load(std::memory_order_acquire)
            && audio.streamStatus() == RobotAudio::StreamStatus::CANCELLED))
    {
      finish(phase == Phase::CLOSING ? closingError : Error::CANCELLED);
      return;
    }
    if (!outgoingLength)
    {
      if (phase == Phase::CLOSING)
      {
        sendFrame(8, control, closeLength, now, io);
      }
      else if (pongPending)
      {
        sendFrame(10, pendingPong, pongLength, now, io);
        pongPending = false;
      }
      else if (phase == Phase::STREAM && session.attached.load(std::memory_order_acquire))
      {
        const int16_t* frame = audio.streamFrame();
        if (frame)
        {
          frameBorrowed = true;
          sendFrame(2, reinterpret_cast<const uint8_t*>(frame),
              RobotAudio::kFrameSamples * sizeof(int16_t), now, io);
        }
        else if (audio.streamStatus() == RobotAudio::StreamStatus::FINISHED)
        {
          if (!audio.streamDrained())
          {
            continue;
          }
          // Finish queued inbound events before constructing stop. If this poll
          // exhausted its budget, keep STREAM and resume draining next poll.
          if (!receive(now, io, receiveBytes, receiveCalls))
          {
            if (phase == Phase::CLOSING && !complete)
            {
              continue;
            }
            return;
          }
          phase = Phase::STOP;
          sendFrame(1, reinterpret_cast<const uint8_t*>(TranscriptionProtocol::kAudioStopMessage),
              sizeof(TranscriptionProtocol::kAudioStopMessage) - 1, now, io);
        }
        else
        {
          return;
        }
      }
      else
      {
        return;
      }
    }
    if (phase == Phase::STOP && !receive(now, io, receiveBytes, receiveCalls))
    {
      if (phase == Phase::CLOSING && !complete)
      {
        continue;
      }
      return;
    }
    // Reads and masking may have yielded to main-task cancellation. Recheck at
    // the write boundary, including every partial audio.stop retry after drain.
    if (session.cancelled.load(std::memory_order_acquire)
        || (session.attached.load(std::memory_order_acquire)
            && audio.streamStatus() == RobotAudio::StreamStatus::CANCELLED))
    {
      finish(phase == Phase::CLOSING ? closingError : Error::CANCELLED);
      return;
    }
    const int count = io.write(outgoing + outgoingOffset, outgoingLength - outgoingOffset);
    if (count == -1 || count == 0)
    {
      if (phase == Phase::CLOSING)
      {
        finish(closingError); // Best effort only; never delay a valid result.
      }
      return;
    }
    if (count < 0 || static_cast<size_t>(count) > outgoingLength - outgoingOffset)
    {
      finish(phase == Phase::CLOSING ? closingError : Error::IO_FAILED);
      return;
    }
    outgoingOffset += count;
    // Absolute segment deadline deliberately does not reset on trickle writes.
    if (outgoingOffset != outgoingLength)
    {
      continue;
    }
    outgoingLength = outgoingOffset = 0;
    if (phase == Phase::CLOSING)
    {
      finish(closingError); // No wait for a peer close/ack, even on success.
      return;
    }
    if (frameBorrowed)
    {
      audio.releaseStreamFrame();
      frameBorrowed = false;
    }
    if (phase == Phase::STOP && outgoingOpcode == 1)
    {
      phase = Phase::RESULT;
      responseStartedAt = now;
      lastReadProgress = now;
      return;
    }
  }
  if (phase == Phase::CLOSING)
  {
    finish(closingError);
  }
}
