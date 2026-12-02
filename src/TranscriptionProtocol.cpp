#include "TranscriptionProtocol.h"

#include <cstring>

namespace
{
  char lower(char value)
  {
    return value >= 'A' && value <= 'Z' ? value + ('a' - 'A') : value;
  }

  bool validUtf8(const char* text, size_t count)
  {
    size_t offset = 0;
    while (offset < count)
    {
      const auto first = static_cast<uint8_t>(text[offset++]);
      if (first < 0x80)
      {
        continue;
      }

      unsigned continuation;
      uint32_t code;
      uint32_t minimum;
      if (first >= 0xc2 && first <= 0xdf)
      {
        continuation = 1;
        code = first & 0x1f;
        minimum = 0x80;
      }
      else if (first >= 0xe0 && first <= 0xef)
      {
        continuation = 2;
        code = first & 0x0f;
        minimum = 0x800;
      }
      else if (first >= 0xf0 && first <= 0xf4)
      {
        continuation = 3;
        code = first & 0x07;
        minimum = 0x10000;
      }
      else
      {
        return false;
      }

      if (count - offset < continuation)
      {
        return false;
      }
      while (continuation--)
      {
        const auto next = static_cast<uint8_t>(text[offset++]);
        if ((next & 0xc0) != 0x80)
        {
          return false;
        }
        code = (code << 6) | (next & 0x3f);
      }
      if (code < minimum || code > 0x10ffff || (code >= 0xd800 && code <= 0xdfff))
      {
        return false;
      }
    }
    return true;
  }

  bool parseAddress(const char*& cursor, TranscriptionProtocol::Endpoint& parsed)
  {
    for (unsigned octet = 0; octet < 4; ++octet)
    {
      unsigned value = 0;
      unsigned digits = 0;
      while (*cursor >= '0' && *cursor <= '9')
      {
        value = value * 10 + (*cursor++ - '0');
        if (++digits > 3 || value > 255)
        {
          return false;
        }
      }
      if (!digits)
      {
        return false;
      }
      parsed.address[octet] = value;
      if (octet != 3 && *cursor++ != '.')
      {
        return false;
      }
    }
    if (*cursor == ':')
    {
      ++cursor;
      unsigned port = 0;
      unsigned digits = 0;
      while (*cursor >= '0' && *cursor <= '9')
      {
        port = port * 10 + (*cursor++ - '0');
        if (++digits > 5 || port > 65535)
        {
          return false;
        }
      }
      if (!digits || !port)
      {
        return false;
      }
      parsed.port = port;
    }
    return true;
  }

  // Validates every JSON value, including ignored metadata, without allocating.
  // Only root type/text fields affect the event; duplicate fields are ambiguous.
  class VoiceJsonReader
  {
  public:
    VoiceJsonReader(const char* bytes, size_t count) : bytes(bytes), count(count)
    {
    }

    TranscriptionProtocol::VoiceStatus parse(char* text, size_t& textBytes)
    {
      using TranscriptionProtocol::VoiceStatus;
      whitespace();
      if (!object(1, true))
      {
        return VoiceStatus::MALFORMED;
      }
      whitespace();
      if (offset != count || !haveType)
      {
        return VoiceStatus::MALFORMED;
      }
      if (typeBytes == 11 && std::memcmp(type, "audio.ready", 11) == 0)
      {
        return VoiceStatus::READY;
      }
      if (typeBytes == 5 && std::memcmp(type, "error", 5) == 0)
      {
        return VoiceStatus::GATEWAY_ERROR;
      }
      if (typeBytes == 13 && std::memcmp(type, "response.done", 13) == 0)
      {
        return VoiceStatus::RESPONSE_DONE;
      }
      const bool assistant = typeBytes == 20 && std::memcmp(type, "assistant.transcript", 20) == 0;
      if (!assistant && (typeBytes != 10 || std::memcmp(type, "transcript", 10) != 0))
      {
        return VoiceStatus::IGNORED;
      }
      if (!haveText || !textIsString)
      {
        return VoiceStatus::MALFORMED;
      }
      // Type may follow text. Decode only after the whole message is validated.
      offset = textOffset;
      if (!string(text, TranscriptionProtocol::kMaxTranscriptBytes, textBytes))
      {
        textBytes = 0;
        text[0] = '\0';
        return assistant ? VoiceStatus::ASSISTANT_TRANSCRIPT : VoiceStatus::TOO_LARGE;
      }
      text[textBytes] = '\0';
      return assistant ? VoiceStatus::ASSISTANT_TRANSCRIPT : VoiceStatus::TRANSCRIPT;
    }

  private:
    const char* bytes;
    size_t count;
    size_t offset = 0;
    char type[20] = {};
    size_t typeBytes = 0;
    size_t textOffset = 0;
    bool haveType = false;
    bool haveText = false;
    bool textIsString = false;

    void whitespace()
    {
      while (offset < count && (bytes[offset] == ' ' || bytes[offset] == '\t'
          || bytes[offset] == '\r' || bytes[offset] == '\n'))
      {
        ++offset;
      }
    }

    bool take(char expected)
    {
      if (offset == count || bytes[offset] != expected)
      {
        return false;
      }
      ++offset;
      return true;
    }

    bool hexCode(uint32_t& code)
    {
      code = 0;
      for (unsigned digit = 0; digit < 4; ++digit)
      {
        if (offset == count)
        {
          return false;
        }
        const char value = lower(bytes[offset++]);
        if (value >= '0' && value <= '9')
        {
          code = (code << 4) | (value - '0');
        }
        else if (value >= 'a' && value <= 'f')
        {
          code = (code << 4) | (value - 'a' + 10);
        }
        else
        {
          return false;
        }
      }
      return true;
    }

    bool string(char* output, size_t capacity, size_t& decoded, bool prefixOnly = false)
    {
      decoded = 0;
      if (!take('"'))
      {
        return false;
      }
      while (offset < count)
      {
        uint8_t value = static_cast<uint8_t>(bytes[offset++]);
        if (value == '"')
        {
          return true;
        }
        if (value < 0x20)
        {
          return false;
        }
        char encoded[4] = {static_cast<char>(value)};
        unsigned encodedBytes = 1;
        if (value == '\\')
        {
          if (offset == count)
          {
            return false;
          }
          value = bytes[offset++];
          switch (value)
          {
            case '"': case '\\': case '/': encoded[0] = value; break;
            case 'b': encoded[0] = '\b'; break;
            case 'f': encoded[0] = '\f'; break;
            case 'n': encoded[0] = '\n'; break;
            case 'r': encoded[0] = '\r'; break;
            case 't': encoded[0] = '\t'; break;
            case 'u':
            {
              uint32_t code;
              if (!hexCode(code))
              {
                return false;
              }
              if (code >= 0xd800 && code <= 0xdbff)
              {
                uint32_t low;
                if (!take('\\') || !take('u') || !hexCode(low)
                    || low < 0xdc00 || low > 0xdfff)
                {
                  return false;
                }
                code = 0x10000 + ((code - 0xd800) << 10) + low - 0xdc00;
              }
              else if (code >= 0xdc00 && code <= 0xdfff)
              {
                return false;
              }
              if (code < 0x80)
              {
                encoded[0] = code;
              }
              else if (code < 0x800)
              {
                encodedBytes = 2;
                encoded[0] = 0xc0 | (code >> 6);
                encoded[1] = 0x80 | (code & 0x3f);
              }
              else if (code < 0x10000)
              {
                encodedBytes = 3;
                encoded[0] = 0xe0 | (code >> 12);
                encoded[1] = 0x80 | ((code >> 6) & 0x3f);
                encoded[2] = 0x80 | (code & 0x3f);
              }
              else
              {
                encodedBytes = 4;
                encoded[0] = 0xf0 | (code >> 18);
                encoded[1] = 0x80 | ((code >> 12) & 0x3f);
                encoded[2] = 0x80 | ((code >> 6) & 0x3f);
                encoded[3] = 0x80 | (code & 0x3f);
              }
              break;
            }
            default: return false;
          }
        }
        for (unsigned index = 0; index < encodedBytes; ++index)
        {
          if (output)
          {
            if (decoded < capacity)
            {
              output[decoded] = encoded[index];
            }
            else if (!prefixOnly)
            {
              return false;
            }
          }
          ++decoded;
        }
      }
      return false;
    }

    bool object(unsigned depth, bool root = false)
    {
      if (depth > TranscriptionProtocol::kMaxVoiceJsonDepth || !take('{'))
      {
        return false;
      }
      whitespace();
      if (take('}'))
      {
        return true;
      }
      do
      {
        whitespace();
        char key[4] = {};
        size_t keyBytes;
        if (!string(key, sizeof(key), keyBytes, true))
        {
          return false;
        }
        whitespace();
        if (!take(':'))
        {
          return false;
        }
        whitespace();
        if (root && keyBytes == 4 && std::memcmp(key, "type", 4) == 0)
        {
          if (haveType || !string(type, sizeof(type), typeBytes, true))
          {
            return false;
          }
          haveType = true;
        }
        else if (root && keyBytes == 4 && std::memcmp(key, "text", 4) == 0)
        {
          if (haveText)
          {
            return false;
          }
          haveText = true;
          textOffset = offset;
          textIsString = offset < count && bytes[offset] == '"';
          if (!value(depth))
          {
            return false;
          }
        }
        else if (!value(depth))
        {
          return false;
        }
        whitespace();
        if (take('}'))
        {
          return true;
        }
      } while (take(','));
      return false;
    }

    bool array(unsigned depth)
    {
      if (depth > TranscriptionProtocol::kMaxVoiceJsonDepth || !take('['))
      {
        return false;
      }
      whitespace();
      if (take(']'))
      {
        return true;
      }
      do
      {
        whitespace();
        if (!value(depth))
        {
          return false;
        }
        whitespace();
        if (take(']'))
        {
          return true;
        }
      } while (take(','));
      return false;
    }

    bool digit() const
    {
      return offset < count && bytes[offset] >= '0' && bytes[offset] <= '9';
    }

    bool number()
    {
      take('-');
      if (!take('0'))
      {
        if (!digit() || bytes[offset] == '0')
        {
          return false;
        }
        while (digit())
        {
          ++offset;
        }
      }
      if (take('.'))
      {
        if (!digit())
        {
          return false;
        }
        while (digit())
        {
          ++offset;
        }
      }
      if (take('e') || take('E'))
      {
        if (!take('+'))
        {
          take('-');
        }
        if (!digit())
        {
          return false;
        }
        while (digit())
        {
          ++offset;
        }
      }
      return true;
    }

    bool value(unsigned depth)
    {
      if (offset == count)
      {
        return false;
      }
      switch (bytes[offset])
      {
        case '{': return object(depth + 1);
        case '[': return array(depth + 1);
        case '"':
        {
          size_t ignored;
          return string(nullptr, 0, ignored);
        }
        case 't': case 'f': case 'n':
        {
          const char* literal = bytes[offset] == 't' ? "true"
              : bytes[offset] == 'f' ? "false" : "null";
          const size_t length = std::strlen(literal);
          if (count - offset < length || std::memcmp(bytes + offset, literal, length) != 0)
          {
            return false;
          }
          offset += length;
          return true;
        }
        default: return number();
      }
    }
  };
}

namespace TranscriptionProtocol
{
  bool parseWebSocketUrl(const char* url, Endpoint& endpoint)
  {
    if (!url || std::strncmp(url, "ws://", 5) != 0)
    {
      return false;
    }
    const char* cursor = url + 5;
    Endpoint parsed;
    if (!parseAddress(cursor, parsed) || std::strcmp(cursor, kVoicePath) != 0)
    {
      return false;
    }
    endpoint = parsed;
    return true;
  }

  VoiceMessageParser::VoiceMessageParser(char* message, char* text)
      : message(message), text(text)
  {
    reset();
  }

  void VoiceMessageParser::reset(bool preserveText)
  {
    messageBytes = 0;
    if (!preserveText)
    {
      textBytes = 0;
      text[0] = '\0';
    }
    currentStatus = VoiceStatus::READING;
    optionalState = OptionalState::PREFIX;
    optionalPrefixBytes = 0;
    canonicalAssistant = discardedAssistant = invalidOptionalUtf8 = false;
    unicodeDigits = utf8Remaining = 0;
    unicodeValue = utf8Value = utf8Minimum = 0;
  }

  void VoiceMessageParser::optionalByte(uint8_t byte)
  {
    static constexpr char prefix[] = "{\"type\":\"assistant.transcript\",\"text\":\"";
    if (optionalState == OptionalState::PREFIX)
    {
      if (byte != static_cast<uint8_t>(prefix[optionalPrefixBytes]))
      {
        optionalState = OptionalState::INVALID;
      }
      else if (++optionalPrefixBytes == sizeof(prefix) - 1)
      {
        canonicalAssistant = true;
        optionalState = OptionalState::TEXT;
      }
      return;
    }
    if (!canonicalAssistant)
    {
      return;
    }
    // Validate all discarded raw UTF-8, including invalid continuation/scalars.
    if (utf8Remaining)
    {
      if ((byte & 0xc0) != 0x80)
      {
        invalidOptionalUtf8 = true;
      }
      utf8Value = (utf8Value << 6) | (byte & 63);
      if (--utf8Remaining == 0 && (utf8Value < utf8Minimum || utf8Value > 0x10ffff
          || (utf8Value >= 0xd800 && utf8Value <= 0xdfff)))
      {
        invalidOptionalUtf8 = true;
      }
    }
    else if (byte >= 0x80)
    {
      if (byte >= 0xc2 && byte <= 0xdf)
      {
        utf8Remaining = 1;
        utf8Value = byte & 31;
        utf8Minimum = 0x80;
      }
      else if (byte >= 0xe0 && byte <= 0xef)
      {
        utf8Remaining = 2;
        utf8Value = byte & 15;
        utf8Minimum = 0x800;
      }
      else if (byte >= 0xf0 && byte <= 0xf4)
      {
        utf8Remaining = 3;
        utf8Value = byte & 7;
        utf8Minimum = 0x10000;
      }
      else
      {
        invalidOptionalUtf8 = true;
      }
    }
    switch (optionalState)
    {
      case OptionalState::TEXT:
        if (byte == '"')
        {
          optionalState = OptionalState::AFTER_TEXT;
        }
        else if (byte == '\\')
        {
          optionalState = OptionalState::ESCAPE;
        }
        else if (byte < 32)
        {
          optionalState = OptionalState::INVALID;
        }
        break;
      case OptionalState::ESCAPE:
        if (byte == 'u')
        {
          optionalState = OptionalState::UNICODE;
          unicodeValue = unicodeDigits = 0;
        }
        else
        {
          optionalState = std::strchr("\"\\/bfnrt", byte) && byte
              ? OptionalState::TEXT : OptionalState::INVALID;
        }
        break;
      case OptionalState::LOW_SLASH:
        optionalState = byte == '\\' ? OptionalState::LOW_U : OptionalState::INVALID;
        break;
      case OptionalState::LOW_U:
        optionalState = byte == 'u' ? OptionalState::LOW_UNICODE : OptionalState::INVALID;
        unicodeValue = unicodeDigits = 0;
        break;
      case OptionalState::UNICODE:
      case OptionalState::LOW_UNICODE:
      {
        const uint8_t value = lower(byte);
        if (value >= '0' && value <= '9')
        {
          unicodeValue = (unicodeValue << 4) | (value - '0');
        }
        else if (value >= 'a' && value <= 'f')
        {
          unicodeValue = (unicodeValue << 4) | (value - 'a' + 10);
        }
        else
        {
          optionalState = OptionalState::INVALID;
          break;
        }
        if (++unicodeDigits == 4)
        {
          if (optionalState == OptionalState::LOW_UNICODE)
          {
            optionalState = unicodeValue >= 0xdc00 && unicodeValue <= 0xdfff
                ? OptionalState::TEXT : OptionalState::INVALID;
          }
          else if (unicodeValue >= 0xd800 && unicodeValue <= 0xdbff)
          {
            optionalState = OptionalState::LOW_SLASH;
          }
          else
          {
            optionalState = unicodeValue >= 0xdc00 && unicodeValue <= 0xdfff
                ? OptionalState::INVALID : OptionalState::TEXT;
          }
        }
        break;
      }
      case OptionalState::AFTER_TEXT:
      case OptionalState::AFTER_BRACE:
        if (byte == '}' && optionalState == OptionalState::AFTER_TEXT)
        {
          optionalState = OptionalState::AFTER_BRACE;
        }
        else if (byte != ' ' && byte != '\r' && byte != '\n' && byte != '\t')
        {
          optionalState = OptionalState::INVALID;
        }
        break;
      default:
        break;
    }
  }

  VoiceStatus VoiceMessageParser::feed(const uint8_t* bytes, size_t count, bool finalFragment)
  {
    if (currentStatus != VoiceStatus::READING)
    {
      return currentStatus;
    }
    if (count && !bytes)
    {
      return currentStatus = VoiceStatus::MALFORMED;
    }
    for (size_t i = 0; i < count; ++i)
    {
      optionalByte(bytes[i]);
      if (messageBytes < kMaxVoiceMessageBytes)
      {
        message[messageBytes++] = bytes[i];
      }
      else if (canonicalAssistant)
      {
        discardedAssistant = true;
      }
      else
      {
        return currentStatus = VoiceStatus::TOO_LARGE;
      }
    }
    if (finalFragment)
    {
      if (discardedAssistant)
      {
        textBytes = 0;
        text[0] = '\0';
        currentStatus = invalidOptionalUtf8 || utf8Remaining ? VoiceStatus::INVALID_UTF8
            : optionalState != OptionalState::AFTER_BRACE ? VoiceStatus::MALFORMED
            : VoiceStatus::ASSISTANT_TRANSCRIPT;
      }
      else if (!validUtf8(message, messageBytes))
      {
        currentStatus = VoiceStatus::INVALID_UTF8;
      }
      else
      {
        VoiceJsonReader reader(message, messageBytes);
        currentStatus = reader.parse(text, textBytes);
      }
    }
    return currentStatus;
  }

}
