#include <unity.h>
#include <cstring>
#include <string>
#include "TranscriptionProtocol.h"

using namespace TranscriptionProtocol;

void setUp()
{
}

void tearDown()
{
}

ParseStatus parse(const std::string& response, char* text, size_t split = 1)
{
  ResponseParser parser(text);
  for (size_t offset = 0; offset < response.size(); offset += split)
  {
    const size_t count = response.size() - offset < split ? response.size() - offset : split;
    parser.feed(reinterpret_cast<const uint8_t*>(response.data() + offset), count);
  }
  return parser.status();
}

std::string response(const std::string& text)
{
  return "HTTP/1.1 200 OK\r\nContent-Type: text/plain; charset=utf-8\r\nContent-Length: "
      + std::to_string(text.size()) + "\r\n\r\n" + text;
}

void test_numeric_http_url_only()
{
  Endpoint endpoint;
  TEST_ASSERT_TRUE(parseBaseUrl("http://192.168.1.23:3000/", endpoint));
  const uint8_t expected[] = {192, 168, 1, 23};
  TEST_ASSERT_EQUAL_UINT8_ARRAY(expected, endpoint.address, 4);
  TEST_ASSERT_EQUAL_UINT16(3000, endpoint.port);
  TEST_ASSERT_TRUE(parseBaseUrl("http://10.0.0.5", endpoint));
  TEST_ASSERT_EQUAL_UINT16(80, endpoint.port);

  const char* invalid[] = {
    "", "https://10.0.0.5", "http://localhost:3000", "http://1.2.3.256",
    "http://1.2.3", "http://1.2.3.4:0", "http://1.2.3.4:65536",
    "http://1.2.3.4:999999999999999999", "http://user@1.2.3.4",
    "http://1.2.3.4/v1", "http://1.2.3.4?x=1", "http://[::1]",
    "http://1.2.3.4:", "http://1.2.3.4//", "http://1.2.3.4\r\nX: y"
  };
  for (const auto* url : invalid)
  {
    TEST_ASSERT_FALSE_MESSAGE(parseBaseUrl(url, endpoint), url);
  }
}

void test_fragmented_utf8_and_empty_success()
{
  char text[kMaxTranscriptBytes + 1];
  const std::string multilingual = "Hello, mundo \xE6\x97\xA5\xF0\x9F\x8C\x8F";
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ParseStatus::COMPLETE),
      static_cast<int>(parse(response(multilingual), text)));
  TEST_ASSERT_EQUAL_MEMORY(multilingual.data(), text, multilingual.size());
  TEST_ASSERT_EQUAL_CHAR('\0', text[multilingual.size()]);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ParseStatus::COMPLETE),
      static_cast<int>(parse(response(""), text, 256)));
}

void test_exact_body_length_including_nul_and_maximum()
{
  char text[kMaxTranscriptBytes + 1];
  const std::string body("a\0b", 3);
  const auto wire = response(body);
  ResponseParser parser(text);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ParseStatus::COMPLETE),
      static_cast<int>(parser.feed(reinterpret_cast<const uint8_t*>(wire.data()), wire.size())));
  TEST_ASSERT_EQUAL_UINT(3, parser.textLength());
  TEST_ASSERT_EQUAL_MEMORY(body.data(), text, 3);
  const std::string maximum(kMaxTranscriptBytes, 'x');
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ParseStatus::COMPLETE),
      static_cast<int>(parse(response(maximum), text, 67)));
  TEST_ASSERT_EQUAL_CHAR('\0', text[kMaxTranscriptBytes]);
}

void test_incomplete_body_waits_and_http_errors_do_not_follow_redirects()
{
  char text[kMaxTranscriptBytes + 1];
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ParseStatus::READING),
      static_cast<int>(parse("HTTP/1.1 200 OK\r\nContent-Type: text/plain; charset=utf-8\r\nContent-Length: 2\r\n\r\nx", text)));
  for (unsigned code : {302u, 400u, 413u, 415u, 503u, 502u, 504u})
  {
    ResponseParser parser(text);
    const std::string wire = "HTTP/1.1 " + std::to_string(code) + " Error\r\n";
    TEST_ASSERT_EQUAL_INT(static_cast<int>(ParseStatus::HTTP_ERROR),
        static_cast<int>(parser.feed(reinterpret_cast<const uint8_t*>(wire.data()), wire.size())));
    TEST_ASSERT_EQUAL_UINT(code, parser.httpStatus());
  }
}

void test_rejects_ambiguous_framing_and_media()
{
  char text[kMaxTranscriptBytes + 1];
  const char* invalid[] = {
    "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n",
    "HTTP/1.1 200 OK\r\nContent-Type: text/plain; charset=utf-8\r\n\r\n",
    "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: 0\r\n\r\n",
    "HTTP/1.1 200 OK\r\nContent-Type: text/plain; charset=utf-8\r\nContent-Length: 0\r\nContent-Length: 0\r\n\r\n",
    "HTTP/1.1 200 OK\r\nContent-Type: text/plain; charset=utf-8\r\nContent-Length: 0\r\nTransfer-Encoding: chunked\r\n\r\n",
    "HTTP/1.1 200 OK\r\nContent-Type: text/plain; charset=utf-8\r\nContent-Length: 0\r\nContent-Encoding: gzip\r\n\r\n",
    "HTTP/1.1 200 OK\r\nContent-Type: text/plain; charset=utf-8\r\nContent-Length: -1\r\n\r\n",
    "HTTP/1.1 200 OK\r\nContent-Type: text/plain; charset=utf-8\r\nContent-Length: 1, 1\r\n\r\n",
    "HTTP/1.1 2000 OK\r\n", "HTTP/2 200 OK\r\n", "HTTP/1.1 200 OK\n",
    "HTTP/1.1 200 OK\r\n folded: header\r\n",
    "HTTP/1.1 200 OK\r\nBad Header: value\r\n"
  };
  for (const auto* wire : invalid)
  {
    TEST_ASSERT_EQUAL_INT_MESSAGE(static_cast<int>(ParseStatus::MALFORMED),
        static_cast<int>(parse(wire, text)), wire);
  }
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ParseStatus::MALFORMED),
      static_cast<int>(parse(response("x") + "extra", text, 512)));
}

void test_header_and_response_storage_are_bounded()
{
  struct Guarded
  {
    char text[kMaxTranscriptBytes + 1];
    uint8_t guard[4] = {0x12, 0x34, 0xab, 0xcd};
  } storage;
  const uint8_t expectedGuard[] = {0x12, 0x34, 0xab, 0xcd};
  const std::string tooLarge = "HTTP/1.1 200 OK\r\nContent-Length: 2049\r\n";
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ParseStatus::TOO_LARGE),
      static_cast<int>(parse(tooLarge, storage.text)));
  TEST_ASSERT_EQUAL_UINT8_ARRAY(expectedGuard, storage.guard, 4);
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ParseStatus::TOO_LARGE),
      static_cast<int>(parse("HTTP/1.1 200 OK\r\nX: " + std::string(kMaxLineBytes, 'a'), storage.text)));
  std::string headers = "HTTP/1.1 200 OK\r\n";
  for (unsigned i = 0; i < 200; ++i)
  {
    headers += "X: a\r\n";
  }
  TEST_ASSERT_EQUAL_INT(static_cast<int>(ParseStatus::TOO_LARGE),
      static_cast<int>(parse(headers, storage.text)));
  TEST_ASSERT_EQUAL_UINT8_ARRAY(expectedGuard, storage.guard, 4);
}

void test_rejects_invalid_utf8_instead_of_truncating()
{
  char text[kMaxTranscriptBytes + 1];
  const std::string invalid[] = {
    std::string("\x80", 1), std::string("\xc0\xaf", 2), std::string("\xe0\x80\xaf", 3),
    std::string("\xed\xa0\x80", 3), std::string("\xf4\x90\x80\x80", 4),
    std::string("\xf5\x80\x80\x80", 4), std::string("\xe6\x97", 2), std::string("\xc2x", 2)
  };
  for (const auto& body : invalid)
  {
    TEST_ASSERT_EQUAL_INT(static_cast<int>(ParseStatus::INVALID_UTF8),
        static_cast<int>(parse(response(body), text)));
  }
}

struct VoiceStorage
{
  uint8_t before = 0x7b;
  char message[kMaxVoiceMessageBytes];
  uint8_t middle = 0x4c;
  char text[kMaxTranscriptBytes + 1];
  uint8_t after = 0xd9;

  void checkGuards() const
  {
    TEST_ASSERT_EQUAL_HEX8(0x7b, before);
    TEST_ASSERT_EQUAL_HEX8(0x4c, middle);
    TEST_ASSERT_EQUAL_HEX8(0xd9, after);
  }
};

VoiceStatus voiceParse(const std::string& wire, VoiceMessageParser& parser, size_t split = 1)
{
  if (wire.empty())
  {
    return parser.feed(nullptr, 0, true);
  }
  for (size_t offset = 0; offset < wire.size(); offset += split)
  {
    const size_t count = wire.size() - offset < split ? wire.size() - offset : split;
    parser.feed(reinterpret_cast<const uint8_t*>(wire.data() + offset), count,
        offset + count == wire.size());
  }
  return parser.status();
}

void assertVoiceStatus(VoiceStatus expected, VoiceStatus actual)
{
  TEST_ASSERT_EQUAL_INT(static_cast<int>(expected), static_cast<int>(actual));
}

void test_voice_endpoint_requires_numeric_ipv4_and_exact_path()
{
  Endpoint endpoint;
  TEST_ASSERT_TRUE(parseWebSocketUrl("ws://192.168.1.23:3000/v1/voice", endpoint));
  const uint8_t expected[] = {192, 168, 1, 23};
  TEST_ASSERT_EQUAL_UINT8_ARRAY(expected, endpoint.address, 4);
  TEST_ASSERT_EQUAL_UINT16(3000, endpoint.port);
  TEST_ASSERT_TRUE(parseWebSocketUrl("ws://10.0.0.5/v1/voice", endpoint));
  TEST_ASSERT_EQUAL_UINT16(80, endpoint.port);
  TEST_ASSERT_TRUE(parseWebSocketUrl("ws://255.255.255.255:65535/v1/voice", endpoint));

  const char* invalid[] = {
    nullptr, "", "wss://1.2.3.4/v1/voice", "http://1.2.3.4/v1/voice",
    "ws://localhost/v1/voice", "ws://user@1.2.3.4/v1/voice", "ws://[::1]/v1/voice",
    "ws://1.2.3.256/v1/voice", "ws://1.2.3/v1/voice", "ws://1.2.3.4:0/v1/voice",
    "ws://1.2.3.4:65536/v1/voice", "ws://1.2.3.4:999999999999/v1/voice",
    "ws://1.2.3.4:/v1/voice", "ws://1.2.3.4", "ws://1.2.3.4/",
    "ws://1.2.3.4/v1/voice/", "ws://1.2.3.4/v1/voice?x=1",
    "ws://1.2.3.4/v1/voice#x", "ws://1.2.3.4/v1/%76oice",
    "ws://1.2.3.4/v1/voice\r\nX: y"
  };
  const Endpoint unchanged = endpoint;
  for (const auto* url : invalid)
  {
    TEST_ASSERT_FALSE(parseWebSocketUrl(url, endpoint));
    TEST_ASSERT_EQUAL_UINT8_ARRAY(unchanged.address, endpoint.address, 4);
    TEST_ASSERT_EQUAL_UINT16(unchanged.port, endpoint.port);
  }
  TEST_ASSERT_EQUAL_STRING("/v1/voice", kVoicePath);
  TEST_ASSERT_EQUAL_STRING("{\"type\":\"audio.stop\"}", kAudioStopMessage);
}

void test_voice_readiness_error_and_unknown_events()
{
  VoiceStorage storage;
  VoiceMessageParser parser(storage.message, storage.text);
  assertVoiceStatus(VoiceStatus::READY, voiceParse("{\"type\":\"audio.ready\"}", parser));
  TEST_ASSERT_EQUAL_UINT(0, parser.textLength());
  parser.reset();
  assertVoiceStatus(VoiceStatus::GATEWAY_ERROR,
      voiceParse("{\"type\":\"error\",\"message\":\"upstream failed\",\"code\":503}", parser));
  parser.reset();
  assertVoiceStatus(VoiceStatus::IGNORED,
      voiceParse("{\"type\":\"future.event\",\"metadata\":[true,false,null,-12.5e+2,{\"x\":1}]}", parser));
  TEST_ASSERT_EQUAL_UINT(0, parser.textLength());
  storage.checkGuards();
}

void test_voice_fragmentation_escaping_unicode_and_explicit_nul_length()
{
  VoiceStorage storage;
  VoiceMessageParser parser(storage.message, storage.text);
  const std::string wire = " \r\n{\"text\":\"quote: \\\" slash: \\/ backslash: \\\\ \\b\\f\\n\\r\\t "
      "\\u0000 \\u65e5 \\ud83c\\udf0f raw: \xc3\xb1\",\"t\\u0079pe\":\"transcript\"}\t";
  const std::string expected = std::string("quote: \" slash: / backslash: \\ \b\f\n\r\t ")
      + std::string("\0", 1) + " \xe6\x97\xa5 \xf0\x9f\x8c\x8f raw: \xc3\xb1";
  for (size_t split = 1; split <= wire.size(); ++split)
  {
    parser.reset();
    assertVoiceStatus(VoiceStatus::TRANSCRIPT, voiceParse(wire, parser, split));
    TEST_ASSERT_EQUAL_UINT(wire.size(), parser.messageLength());
    TEST_ASSERT_EQUAL_UINT(expected.size(), parser.textLength());
    TEST_ASSERT_EQUAL_MEMORY(expected.data(), storage.text, expected.size());
    TEST_ASSERT_EQUAL_CHAR('\0', storage.text[expected.size()]);
    storage.checkGuards();
  }
}

void test_voice_waits_for_final_fragment_and_reset_removes_prior_text()
{
  VoiceStorage storage;
  VoiceMessageParser parser(storage.message, storage.text);
  const std::string wire = "{\"type\":\"transcript\",\"text\":\"old\"}";
  assertVoiceStatus(VoiceStatus::READING,
      parser.feed(reinterpret_cast<const uint8_t*>(wire.data()), wire.size(), false));
  TEST_ASSERT_EQUAL_UINT(0, parser.textLength());
  assertVoiceStatus(VoiceStatus::TRANSCRIPT, parser.feed(nullptr, 0, true));
  TEST_ASSERT_EQUAL_STRING("old", storage.text);
  parser.reset();
  TEST_ASSERT_EQUAL_UINT(0, parser.textLength());
  TEST_ASSERT_EQUAL_UINT(0, parser.messageLength());
  TEST_ASSERT_EQUAL_STRING("", storage.text);
  assertVoiceStatus(VoiceStatus::TRANSCRIPT,
      voiceParse("{\"type\":\"transcript\",\"text\":\"\"}", parser));
  TEST_ASSERT_EQUAL_UINT(0, parser.textLength());
  parser.reset();
  assertVoiceStatus(VoiceStatus::MALFORMED, parser.feed(nullptr, 0, true));
  storage.checkGuards();
}

void test_voice_maximum_decoded_transcript_and_json_escape_expansion()
{
  VoiceStorage storage;
  VoiceMessageParser parser(storage.message, storage.text);
  const std::string prefix = "{\"type\":\"transcript\",\"text\":\"";
  const std::string maximum(kMaxTranscriptBytes, 'x');
  assertVoiceStatus(VoiceStatus::TRANSCRIPT,
      voiceParse(prefix + maximum + "\"}", parser, 67));
  TEST_ASSERT_EQUAL_UINT(kMaxTranscriptBytes, parser.textLength());
  TEST_ASSERT_EQUAL_MEMORY(maximum.data(), storage.text, maximum.size());
  TEST_ASSERT_EQUAL_CHAR('\0', storage.text[kMaxTranscriptBytes]);
  parser.reset();
  std::string escaped;
  for (size_t i = 0; i < kMaxTranscriptBytes; ++i)
  {
    escaped += "\\u0078";
  }
  assertVoiceStatus(VoiceStatus::TRANSCRIPT,
      voiceParse(prefix + escaped + "\"}", parser, 31));
  TEST_ASSERT_EQUAL_UINT(kMaxTranscriptBytes, parser.textLength());
  TEST_ASSERT_EQUAL_MEMORY(maximum.data(), storage.text, maximum.size());
  parser.reset();
  std::string multibyte;
  for (size_t i = 0; i < kMaxTranscriptBytes / 4; ++i)
  {
    multibyte += "\\ud83c\\udf0f";
  }
  assertVoiceStatus(VoiceStatus::TRANSCRIPT,
      voiceParse(prefix + multibyte + "\"}", parser, 13));
  TEST_ASSERT_EQUAL_UINT(kMaxTranscriptBytes, parser.textLength());
  storage.checkGuards();
}

void test_voice_both_decoded_and_fragment_aggregate_limits()
{
  VoiceStorage storage;
  VoiceMessageParser parser(storage.message, storage.text);
  assertVoiceStatus(VoiceStatus::TOO_LARGE,
      voiceParse("{\"type\":\"transcript\",\"text\":\""
          + std::string(kMaxTranscriptBytes + 1, 'x') + "\"}", parser, 17));
  TEST_ASSERT_EQUAL_UINT(0, parser.textLength());
  TEST_ASSERT_EQUAL_STRING("", storage.text);
  parser.reset();
  const std::string event = "{\"type\":\"audio.ready\"}";
  const std::string maximum = event + std::string(kMaxVoiceMessageBytes - event.size(), ' ');
  assertVoiceStatus(VoiceStatus::READY, voiceParse(maximum, parser, 43));
  TEST_ASSERT_EQUAL_UINT(kMaxVoiceMessageBytes, parser.messageLength());
  parser.reset();
  assertVoiceStatus(VoiceStatus::TOO_LARGE, voiceParse(maximum + " ", parser, 43));
  TEST_ASSERT_LESS_OR_EQUAL_UINT(kMaxVoiceMessageBytes, parser.messageLength());
  parser.reset();
  assertVoiceStatus(VoiceStatus::TOO_LARGE,
      parser.feed(reinterpret_cast<const uint8_t*>(maximum.data()), maximum.size() + 1, false));
  TEST_ASSERT_EQUAL_UINT(0, parser.messageLength());
  parser.reset();
  assertVoiceStatus(VoiceStatus::MALFORMED, parser.feed(nullptr, 1, true));
  storage.checkGuards();
}

void test_voice_rejects_malformed_json_and_ambiguous_events()
{
  VoiceStorage storage;
  VoiceMessageParser parser(storage.message, storage.text);
  const std::string invalid[] = {
    "", "null", "[]", "{}", "{\"text\":\"x\"}", "{\"type\":null}",
    "{\"type\":\"transcript\"}", "{\"type\":\"transcript\",\"text\":null}",
    "{\"type\":\"transcript\",\"text\":1}", "{\"type\":\"audio.ready\",}",
    "{\"type\":\"audio.ready\"}{}", "{\"type\":\"audio.ready\"}x",
    "{\"type\":\"audio.ready\",\"type\":\"transcript\",\"text\":\"x\"}",
    "{\"type\":\"transcript\",\"text\":\"a\",\"te\\u0078t\":\"b\"}",
    "{\"type\":\"transcript\",\"text\":\"\\x41\"}",
    "{\"type\":\"transcript\",\"text\":\"\\u123\"}",
    "{\"type\":\"transcript\",\"text\":\"\\ud800\"}",
    "{\"type\":\"transcript\",\"text\":\"\\udc00\"}",
    "{\"type\":\"transcript\",\"text\":\"\\ud800\\u0041\"}",
    "{\"type\":\"transcript\",\"text\":\"\\ud800\\ud800\"}",
    "{\"type\":\"transcript\",\"text\":\"raw\nnewline\"}",
    std::string("{\"type\":\"transcript\",\"text\":\"a") + std::string("\0", 1) + "b\"}",
    "{\"type\":\"future\",\"x\":[1,]}", "{\"type\":\"future\",\"x\":01}",
    "{\"type\":\"future\",\"x\":1.}", "{\"type\":\"future\",\"x\":1e}",
    "{\"type\":\"future\",\"x\":NaN}", "{\"type\":\"future\",\"x\":TRUE}",
    "{\"type\":\"future\",\"x\":{\"bad\":\"\\ud800\"}}"
  };
  for (const auto& wire : invalid)
  {
    parser.reset();
    assertVoiceStatus(VoiceStatus::MALFORMED, voiceParse(wire, parser));
    TEST_ASSERT_EQUAL_UINT(0, parser.textLength());
    TEST_ASSERT_EQUAL_STRING("", storage.text);
    storage.checkGuards();
  }
}

void test_voice_rejects_invalid_utf8_in_any_json_string()
{
  VoiceStorage storage;
  VoiceMessageParser parser(storage.message, storage.text);
  const std::string invalid[] = {
    std::string("\x80", 1), std::string("\xc0\xaf", 2), std::string("\xe0\x80\xaf", 3),
    std::string("\xed\xa0\x80", 3), std::string("\xf4\x90\x80\x80", 4),
    std::string("\xf5\x80\x80\x80", 4), std::string("\xe6\x97", 2), std::string("\xc2x", 2)
  };
  for (const auto& bytes : invalid)
  {
    for (const auto* prefix : {"{\"type\":\"transcript\",\"text\":\"", "{\"type\":\"future\",\"ignored\":\""})
    {
      parser.reset();
      assertVoiceStatus(VoiceStatus::INVALID_UTF8, voiceParse(prefix + bytes + "\"}", parser));
      TEST_ASSERT_EQUAL_UINT(0, parser.textLength());
      storage.checkGuards();
    }
  }
}

void test_voice_bounds_unknown_event_nesting_and_does_not_parse_a_second_message()
{
  VoiceStorage storage;
  VoiceMessageParser parser(storage.message, storage.text);
  const std::string prefix = "{\"type\":\"future\",\"data\":";
  assertVoiceStatus(VoiceStatus::IGNORED,
      voiceParse(prefix + std::string(kMaxVoiceJsonDepth - 1, '[') + "0"
          + std::string(kMaxVoiceJsonDepth - 1, ']') + "}", parser));
  parser.reset();
  assertVoiceStatus(VoiceStatus::MALFORMED,
      voiceParse(prefix + std::string(kMaxVoiceJsonDepth, '[') + "0"
          + std::string(kMaxVoiceJsonDepth, ']') + "}", parser));
  parser.reset();
  assertVoiceStatus(VoiceStatus::READY, voiceParse("{\"type\":\"audio.ready\"}", parser));
  assertVoiceStatus(VoiceStatus::READY,
      voiceParse("{\"type\":\"transcript\",\"text\":\"stale\"}", parser));
  TEST_ASSERT_EQUAL_UINT(0, parser.textLength());
  storage.checkGuards();
}

int main(int, char**)
{
  UNITY_BEGIN();
  RUN_TEST(test_numeric_http_url_only);
  RUN_TEST(test_fragmented_utf8_and_empty_success);
  RUN_TEST(test_exact_body_length_including_nul_and_maximum);
  RUN_TEST(test_incomplete_body_waits_and_http_errors_do_not_follow_redirects);
  RUN_TEST(test_rejects_ambiguous_framing_and_media);
  RUN_TEST(test_header_and_response_storage_are_bounded);
  RUN_TEST(test_rejects_invalid_utf8_instead_of_truncating);
  RUN_TEST(test_voice_endpoint_requires_numeric_ipv4_and_exact_path);
  RUN_TEST(test_voice_readiness_error_and_unknown_events);
  RUN_TEST(test_voice_fragmentation_escaping_unicode_and_explicit_nul_length);
  RUN_TEST(test_voice_waits_for_final_fragment_and_reset_removes_prior_text);
  RUN_TEST(test_voice_maximum_decoded_transcript_and_json_escape_expansion);
  RUN_TEST(test_voice_both_decoded_and_fragment_aggregate_limits);
  RUN_TEST(test_voice_rejects_malformed_json_and_ambiguous_events);
  RUN_TEST(test_voice_rejects_invalid_utf8_in_any_json_string);
  RUN_TEST(test_voice_bounds_unknown_event_nesting_and_does_not_parse_a_second_message);
  return UNITY_END();
}
