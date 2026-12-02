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
  TEST_ASSERT_LESS_OR_EQUAL_UINT(kMaxVoiceMessageBytes, parser.messageLength());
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

void test_assistant_transcript_decodes_optional_reply_text()
{
  VoiceStorage storage;
  VoiceMessageParser parser(storage.message, storage.text);
  voiceParse("{\"type\":\"assistant.transcript\",\"text\":\"reply\"}", parser);
  TEST_ASSERT_EQUAL_UINT(5, parser.textLength());
  TEST_ASSERT_EQUAL_STRING("reply", storage.text);
  storage.checkGuards();
}

void test_reply_events_preserve_optional_text_and_validate_its_boundaries()
{
  VoiceStorage storage;
  VoiceMessageParser parser(storage.message, storage.text);
  const auto maximum = std::string(kMaxTranscriptBytes, 'x');
  assertVoiceStatus(VoiceStatus::ASSISTANT_TRANSCRIPT,
      voiceParse("{\"text\":\"" + maximum + "\",\"type\":\"assistant.transcript\"}", parser));
  parser.reset(true);
  assertVoiceStatus(VoiceStatus::IGNORED, voiceParse("{\"type\":\"future\"}", parser));
  TEST_ASSERT_EQUAL_UINT(kMaxTranscriptBytes, parser.textLength());
  parser.reset(true);
  assertVoiceStatus(VoiceStatus::RESPONSE_DONE, voiceParse("{\"type\":\"response.done\"}", parser));
  TEST_ASSERT_EQUAL_UINT(kMaxTranscriptBytes, parser.textLength());
  TEST_ASSERT_EQUAL_MEMORY(maximum.data(), storage.text, maximum.size());
  parser.reset();
  TEST_ASSERT_EQUAL_UINT(0, parser.textLength());
  assertVoiceStatus(VoiceStatus::ASSISTANT_TRANSCRIPT,
      voiceParse("{\"type\":\"assistant.transcript\",\"text\":\"" + maximum + "x\"}", parser));
  TEST_ASSERT_EQUAL_UINT(0, parser.textLength());
  for (const auto* json : {"{\"type\":\"assistant.transcript\"}",
      "{\"type\":\"assistant.transcript\",\"text\":1}",
      "{\"type\":\"response.done\",\"type\":\"response.done\"}"})
  {
    parser.reset();
    assertVoiceStatus(VoiceStatus::MALFORMED, voiceParse(json, parser));
  }
  storage.checkGuards();
}

void test_overlong_optional_assistant_text_does_not_limit_audio_reply()
{
  VoiceStorage storage;
  VoiceMessageParser parser(storage.message, storage.text);
  for (size_t length : {kMaxTranscriptBytes + 1, kMaxVoiceMessageBytes * 2, size_t(70000)})
  {
    parser.reset();
    assertVoiceStatus(VoiceStatus::ASSISTANT_TRANSCRIPT,
        voiceParse("{\"type\":\"assistant.transcript\",\"text\":\"" + std::string(length, 'x') + "\"}", parser, 127));
    TEST_ASSERT_EQUAL_UINT(0, parser.textLength());
    storage.checkGuards();
  }
}

void test_discarded_assistant_text_still_validates_utf8_escapes_and_terminal_json()
{
  VoiceStorage storage;
  VoiceMessageParser parser(storage.message, storage.text);
  const std::string prefix = "{\"type\":\"assistant.transcript\",\"text\":\"" + std::string(kMaxVoiceMessageBytes, 'x');
  for (const auto& tail : {std::string("\\ud83c\\udf0f é\\u0000\\n\"} "),
      std::string("\\\"\\\\\\/\\b\\f\\r\\t\"}")})
  {
    parser.reset();
    assertVoiceStatus(VoiceStatus::ASSISTANT_TRANSCRIPT, voiceParse(prefix + tail, parser));
    TEST_ASSERT_EQUAL_UINT(0, parser.textLength());
    TEST_ASSERT_EQUAL_UINT(kMaxVoiceMessageBytes, parser.messageLength());
    storage.checkGuards();
  }
  for (const auto& tail : {std::string("\\q\"}"), std::string("\\ud800x\"}"),
      std::string("\\udc00\"}"), std::string("\\ud800\\u0001\"}"), std::string("\\u00xz\"}"),
      std::string("\n\"}"), std::string("\"}garbage"), std::string("\""), std::string("\",\"text\":\"duplicate\"}")})
  {
    parser.reset();
    assertVoiceStatus(VoiceStatus::MALFORMED, voiceParse(prefix + tail, parser));
    storage.checkGuards();
  }
  for (const auto& tail : {std::string("\x80\"}"), std::string("\xc0\x80\"}"),
      std::string("\xed\xa0\x80\"}"), std::string("\xf4\x90\x80\x80\"}"), std::string("\xc3\"}")})
  {
    parser.reset();
    assertVoiceStatus(VoiceStatus::INVALID_UTF8, voiceParse(prefix + tail, parser));
    storage.checkGuards();
  }
}

int main(int, char**)
{
  UNITY_BEGIN();
  RUN_TEST(test_discarded_assistant_text_still_validates_utf8_escapes_and_terminal_json);
  RUN_TEST(test_overlong_optional_assistant_text_does_not_limit_audio_reply);
  RUN_TEST(test_reply_events_preserve_optional_text_and_validate_its_boundaries);
  RUN_TEST(test_assistant_transcript_decodes_optional_reply_text);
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
