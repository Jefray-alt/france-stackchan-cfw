#include "TranscriptionProtocol.h"

#include <cstring>

namespace
{
  char lower(char value)
  {
    return value >= 'A' && value <= 'Z' ? value + ('a' - 'A') : value;
  }

  bool equalIgnoringCase(const char* left, const char* right)
  {
    while (*left && *right && lower(*left) == lower(*right))
    {
      ++left;
      ++right;
    }
    return *left == *right;
  }

  bool isToken(char value)
  {
    return (value >= 'a' && value <= 'z') || (value >= 'A' && value <= 'Z')
        || (value >= '0' && value <= '9')
        || (value != '\0' && std::strchr("!#$%&'*+-.^_`|~", value));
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
      if (typeBytes != 10 || std::memcmp(type, "transcript", 10) != 0)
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
        return VoiceStatus::TOO_LARGE;
      }
      text[textBytes] = '\0';
      return VoiceStatus::TRANSCRIPT;
    }

  private:
    const char* bytes;
    size_t count;
    size_t offset = 0;
    char type[11] = {};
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

  void VoiceMessageParser::reset()
  {
    messageBytes = 0;
    textBytes = 0;
    text[0] = '\0';
    currentStatus = VoiceStatus::READING;
  }

  VoiceStatus VoiceMessageParser::feed(const uint8_t* bytes, size_t count, bool finalFragment)
  {
    if (currentStatus != VoiceStatus::READING)
    {
      return currentStatus;
    }
    if (count > kMaxVoiceMessageBytes - messageBytes)
    {
      return currentStatus = VoiceStatus::TOO_LARGE;
    }
    if (count && !bytes)
    {
      return currentStatus = VoiceStatus::MALFORMED;
    }
    if (count)
    {
      std::memcpy(message + messageBytes, bytes, count);
      messageBytes += count;
    }
    if (finalFragment)
    {
      if (!validUtf8(message, messageBytes))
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

  bool parseBaseUrl(const char* url, Endpoint& endpoint)
  {
    if (!url || std::strncmp(url, "http://", 7) != 0)
    {
      return false;
    }
    const char* cursor = url + 7;
    Endpoint parsed;
    if (!parseAddress(cursor, parsed))
    {
      return false;
    }
    if (*cursor == '/')
    {
      ++cursor;
    }
    if (*cursor)
    {
      return false;
    }
    endpoint = parsed;
    return true;
  }

  ResponseParser::ResponseParser(char* text) : text(text)
  {
    text[0] = '\0';
  }

  ParseStatus ResponseParser::feed(const uint8_t* bytes, size_t count)
  {
    for (size_t offset = 0; offset < count; ++offset)
    {
      if (currentStatus != ParseStatus::READING)
      {
        // Never parse error payloads, redirects or additional responses.
        if (currentStatus == ParseStatus::COMPLETE)
        {
          currentStatus = ParseStatus::MALFORMED;
        }
        break;
      }
      const uint8_t byte = bytes[offset];
      if (inBody)
      {
        text[bodyBytes++] = byte;
        text[bodyBytes] = '\0';
        if (bodyBytes == contentLength)
        {
          currentStatus = validUtf8(text, bodyBytes)
              ? ParseStatus::COMPLETE : ParseStatus::INVALID_UTF8;
        }
        continue;
      }
      if (++headerBytes > kMaxHeaderBytes)
      {
        currentStatus = ParseStatus::TOO_LARGE;
      }
      else if (sawCr)
      {
        if (byte != '\n')
        {
          currentStatus = ParseStatus::MALFORMED;
        }
        else
        {
          line[lineBytes] = '\0';
          finishLine();
          lineBytes = 0;
          sawCr = false;
        }
      }
      else if (byte == '\r')
      {
        sawCr = true;
      }
      else if ((byte < 0x20 && byte != '\t') || byte >= 0x7f)
      {
        currentStatus = ParseStatus::MALFORMED;
      }
      else if (lineBytes == kMaxLineBytes)
      {
        currentStatus = ParseStatus::TOO_LARGE;
      }
      else
      {
        line[lineBytes++] = byte;
      }
    }
    return currentStatus;
  }

  void ResponseParser::finishLine()
  {
    if (!statusCode)
    {
      if (lineBytes < 12 || (std::strncmp(line, "HTTP/1.1 ", 9) != 0
          && std::strncmp(line, "HTTP/1.0 ", 9) != 0)
          || line[9] < '1' || line[9] > '5'
          || line[10] < '0' || line[10] > '9'
          || line[11] < '0' || line[11] > '9'
          || (lineBytes > 12 && line[12] != ' '))
      {
        currentStatus = ParseStatus::MALFORMED;
        return;
      }
      statusCode = (line[9] - '0') * 100 + (line[10] - '0') * 10 + line[11] - '0';
      if (statusCode != 200)
      {
        currentStatus = ParseStatus::HTTP_ERROR;
      }
      return;
    }
    if (!lineBytes)
    {
      if (!haveLength || !haveType)
      {
        currentStatus = ParseStatus::MALFORMED;
      }
      else
      {
        inBody = true;
        if (!contentLength)
        {
          currentStatus = ParseStatus::COMPLETE;
        }
      }
      return;
    }

    char* colon = std::strchr(line, ':');
    if (!colon || colon == line)
    {
      currentStatus = ParseStatus::MALFORMED;
      return;
    }
    for (char* cursor = line; cursor != colon; ++cursor)
    {
      if (!isToken(*cursor))
      {
        currentStatus = ParseStatus::MALFORMED;
        return;
      }
    }
    *colon = '\0';
    char* value = colon + 1;
    while (*value == ' ' || *value == '\t')
    {
      ++value;
    }
    char* end = line + lineBytes;
    while (end > value && (end[-1] == ' ' || end[-1] == '\t'))
    {
      --end;
    }
    *end = '\0';

    if (equalIgnoringCase(line, "content-length"))
    {
      if (haveLength || !*value)
      {
        currentStatus = ParseStatus::MALFORMED;
        return;
      }
      for (const char* cursor = value; *cursor; ++cursor)
      {
        if (*cursor < '0' || *cursor > '9')
        {
          currentStatus = ParseStatus::MALFORMED;
          return;
        }
        contentLength = contentLength * 10 + (*cursor - '0');
        if (contentLength > kMaxTranscriptBytes)
        {
          currentStatus = ParseStatus::TOO_LARGE;
          return;
        }
      }
      haveLength = true;
    }
    else if (equalIgnoringCase(line, "content-type"))
    {
      if (haveType || (!equalIgnoringCase(value, "text/plain; charset=utf-8")
          && !equalIgnoringCase(value, "text/plain;charset=utf-8")))
      {
        currentStatus = ParseStatus::MALFORMED;
        return;
      }
      haveType = true;
    }
    else if (equalIgnoringCase(line, "transfer-encoding")
        || equalIgnoringCase(line, "content-encoding"))
    {
      currentStatus = ParseStatus::MALFORMED;
    }
  }
}
