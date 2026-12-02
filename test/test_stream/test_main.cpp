#include <unity.h>
#include <M5Unified.h>
#include <esp_heap_caps.h>
#include <algorithm>
#include <cstring>
#include <functional>
#include <string>
#include <vector>
#include "TranscriptionUpload.h"
#include "RobotStateMachine.h"

class RobotAudioTestAccess
{
public:
  static bool borrow(RobotAudio& audio)
  {
    return audio.borrowStream();
  }
  static void acknowledge(RobotAudio& audio)
  {
    audio.releaseStream();
  }
  static const int16_t* frame(RobotAudio& audio)
  {
    return audio.streamFrame();
  }
};

using Error = RobotTranscription::Error;
using AudioStatus = RobotAudio::Status;

const std::string upgrade =
    "HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n"
    "Connection: keep-alive, Upgrade\r\nSec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n\r\n";

std::string ws(const std::string& body, unsigned opcode = 1, bool final = true)
{
  std::string out;
  out.push_back((final ? 0x80 : 0) | opcode);
  if (body.size() < 126)
  {
    out.push_back(body.size());
  }
  else if (body.size() < 65536)
  {
    out.push_back(126);
    out.push_back(body.size() >> 8);
    out.push_back(body.size() & 255);
  }
  else
  {
    out.push_back(127);
    for (int shift = 56; shift >= 0; shift -= 8)
    {
      out.push_back(static_cast<uint64_t>(body.size()) >> shift);
    }
  }
  return out + body;
}

struct SocketFixture : TranscriptionUpload::Io
{
  std::string output;
  std::string incoming;
  size_t budget = SIZE_MAX;
  size_t maxWrite = SIZE_MAX;
  size_t maxRead = SIZE_MAX;
  unsigned readCalls = 0;
  size_t readBytes = 0;
  bool disconnected = false;
  bool writeFailed = false;
  std::function<void()> onWrite;
  std::function<void(int)> onRead;
  uint32_t randomMask() override
  {
    return 0x11223344;
  }
  int write(const uint8_t* bytes, size_t count) override
  {
    if (writeFailed)
    {
      return -2;
    }
    const size_t accepted = std::min(count, std::min(budget, maxWrite));
    if (!accepted)
    {
      return -1;
    }
    output.append(reinterpret_cast<const char*>(bytes), accepted);
    budget -= accepted;
    if (onWrite)
    {
      onWrite();
    }
    return accepted;
  }
  int read(uint8_t* bytes, size_t count) override
  {
    ++readCalls;
    TEST_ASSERT_GREATER_THAN(0, count);
    if (incoming.empty())
    {
      const int result = disconnected ? 0 : -1;
      if (onRead)
      {
        onRead(result);
      }
      return result;
    }
    const size_t received = std::min(count, std::min(incoming.size(), maxRead));
    std::memcpy(bytes, incoming.data(), received);
    incoming.erase(0, received);
    readBytes += received;
    if (onRead)
    {
      onRead(received);
    }
    return received;
  }
  void respond()
  {
    incoming = ws("{\"type\":\"transcript\",\"text\":\"hello\"}");
  }
};

struct Session
{
  RobotAudio audio;
  TranscriptionProtocol::Endpoint endpoint;
  char text[TranscriptionProtocol::kMaxTranscriptBytes + 1] = {};
  char json[TranscriptionProtocol::kMaxVoiceMessageBytes];
  TranscriptionProtocol::VoiceMessageParser parser{json, text};
  TranscriptionUpload::Session state;
  TranscriptionUpload upload{audio, endpoint, parser, state,
      "dGhlIHNhbXBsZSBub25jZQ==", "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=", fakeMillis()};
  SocketFixture socket;
  bool borrowed = false;

  void poll()
  {
    upload.update(fakeMillis(), socket);
  }
  void receive(const std::string& value)
  {
    socket.incoming += value;
    while (!socket.incoming.empty() && !upload.done())
    {
      poll();
    }
  }
  void prepare()
  {
    TEST_ASSERT_TRUE(audio.prepareQueuedPlayback());
    poll();
    TEST_ASSERT_FALSE(upload.done());
    TEST_ASSERT_NOT_EQUAL(SIZE_MAX, socket.output.find("GET /v1/voice HTTP/1.1\r\n"));
    TEST_ASSERT_FALSE(M5.Mic.running);
  }
  void attach()
  {
    TEST_ASSERT_TRUE(state.ready.load());
    TEST_ASSERT_TRUE(audio.startStreaming());
    TEST_ASSERT_TRUE(RobotAudioTestAccess::borrow(audio));
    borrowed = true;
    state.attached.store(true);
    poll();
  }
  void start()
  {
    prepare();
    receive(upgrade + ws("{\"type\":\"audio.ready\"}"));
    attach();
  }
  void frame(int16_t value, bool drain = true)
  {
    TEST_ASSERT_FALSE(M5.Mic.queued.empty());
    fakeMillis() += 20;
    M5.Mic.release(value);
    audio.update(fakeMillis());
    if (drain)
    {
      poll();
    }
  }
  void frames(unsigned count, int16_t value, bool drain = true)
  {
    for (unsigned i = 0; i < count; ++i)
    {
      frame(value, drain);
    }
  }
  void finishCapture()
  {
    frames(6, 1000);
    frames(150, 0);
  }
  void acknowledge()
  {
    // Model socket close/last-read acknowledgment; ring cannot restart earlier.
    if (borrowed)
    {
      RobotAudioTestAccess::acknowledge(audio);
    }
    borrowed = false;
    audio.releasePlaybackProducer();
    audio.stop();
  }
};

struct Message
{
  unsigned opcode;
  std::string body;
};
std::vector<Message> messages(const std::string& output)
{
  size_t cursor = output.find("\r\n\r\n");
  TEST_ASSERT_NOT_EQUAL(SIZE_MAX, cursor);
  cursor += 4;
  std::vector<Message> result;
  while (cursor < output.size())
  {
    TEST_ASSERT_TRUE(cursor + 6 <= output.size());
    TEST_ASSERT_TRUE(static_cast<uint8_t>(output[cursor]) & 0x80);
    const unsigned opcode = output[cursor++] & 15;
    TEST_ASSERT_TRUE(static_cast<uint8_t>(output[cursor]) & 0x80);
    size_t length = output[cursor++] & 127;
    if (length == 126)
    {
      length =
          (static_cast<uint8_t>(output[cursor]) << 8) | static_cast<uint8_t>(output[cursor + 1]);
      cursor += 2;
    }
    TEST_ASSERT_TRUE(cursor + 4 + length <= output.size());
    const size_t mask = cursor;
    cursor += 4;
    std::string body;
    for (size_t i = 0; i < length; ++i)
    {
      body.push_back(output[cursor + i] ^ output[mask + i % 4]);
    }
    cursor += length;
    result.push_back({opcode, body});
  }
  return result;
}

std::string decoded(const std::string& output, bool& stopped)
{
  std::string pcm;
  stopped = false;
  for (const auto& message : messages(output))
  {
    if (message.opcode == 2)
    {
      TEST_ASSERT_FALSE(stopped);
      TEST_ASSERT_EQUAL_UINT(640, message.body.size());
      pcm += message.body;
    }
    else if (message.opcode == 1)
    {
      TEST_ASSERT_FALSE(stopped);
      TEST_ASSERT_EQUAL_STRING(TranscriptionProtocol::kAudioStopMessage, message.body.c_str());
      stopped = true;
    }
  }
  return pcm;
}

void setUp()
{
  M5 = FakeM5{};
  fakeHeap() = FakeHeap{};
  fakeMillis() = 0;
}
void tearDown()
{
}
void assertError(Error expected, const TranscriptionUpload& upload)
{
  TEST_ASSERT_TRUE(upload.done());
  TEST_ASSERT_EQUAL_INT(static_cast<int>(expected), static_cast<int>(upload.error()));
}

void test_readiness_waits_without_microphone_and_total_deadline_rolls_over()
{
  for (uint32_t start : {0u, 0xFFFFF000u})
  {
    fakeMillis() = start;
    Session session;
    session.prepare();
    session.receive(upgrade);
    TEST_ASSERT_FALSE(session.state.ready.load());
    fakeMillis() = start + 9999;
    session.poll();
    TEST_ASSERT_FALSE(session.upload.done());
    TEST_ASSERT_FALSE(M5.Mic.running);
    session.socket.incoming = ws("{\"type\":\"audio.ready\"}");
    fakeMillis() = start + 10000;
    session.poll();
    assertError(Error::TIMED_OUT, session.upload);
    TEST_ASSERT_FALSE(session.state.ready.load());
    TEST_ASSERT_FALSE(session.socket.incoming.empty());
  }
}

void test_connect_time_counts_toward_ready_limit_without_consuming_header_write_budget()
{
  Session session; // Tap accepted at 0; TCP connects late but inside 10 seconds.
  fakeMillis() = 9000;
  session.prepare();
  session.receive(upgrade + ws("{\"type\":\"audio.ready\"}"));
  TEST_ASSERT_TRUE(session.state.ready.load());
  TEST_ASSERT_FALSE(session.upload.done());
  TEST_ASSERT_FALSE(M5.Mic.running);
}

void test_upgrade_and_ready_handle_every_split_and_bounded_headers()
{
  const auto response = upgrade + ws("{\"type\":\"audio.ready\"}");
  for (size_t split = 0; split <= response.size(); ++split)
  {
    Session session;
    session.prepare();
    session.receive(response.substr(0, split));
    session.receive(response.substr(split));
    TEST_ASSERT_FALSE(session.upload.done());
    TEST_ASSERT_TRUE(session.state.ready.load());
    TEST_ASSERT_FALSE(M5.Mic.running);
  }
  for (const auto& invalid : {std::string("HTTP/1.1 200 OK\r\n\r\n"),
           std::string("HTTP/1.1 101 OK\r\nX: ") + std::string(1100, 'x'),
           std::string("HTTP/1.1 101 OK\r\nUpgrade: websocket\r\nConnection: "
                       "Upgrade\r\nSec-WebSocket-Accept: wrong\r\n\r\n"),
           std::string("HTTP/1.1 101 OK\r\nUpgrade: websocket\r\nUpgrade: websocket\r\nConnection: "
                       "Upgrade\r\nSec-WebSocket-Accept: s3pPLMBiTxaQ9kYGzzhZRbK+xOo=\r\n\r\n")})
  {
    Session session;
    session.prepare();
    session.receive(invalid);
    assertError(Error::MALFORMED_RESPONSE, session.upload);
  }
}

void test_seventy_seconds_streams_ordered_frames_and_exact_tail_before_stop()
{
  Session session;
  session.start();
  std::string expected;
  for (unsigned i = 0; i < 3500; ++i)
  {
    const int16_t value = 300 + i % 20000;
    for (size_t n = 0; n < RobotAudio::kFrameSamples; ++n)
    {
      expected.push_back(value & 255);
      expected.push_back((value >> 8) & 255);
    }
    session.frame(value);
    TEST_ASSERT_FALSE(session.upload.done());
  }
  TEST_ASSERT_EQUAL_UINT(40960, fakeHeap().bytes);
  TEST_ASSERT_EQUAL_UINT(2, fakeHeap().allocations);
  session.frames(149, 0);
  M5.Mic.release(0);
  for (unsigned i = 0; i < 4; ++i)
  {
    M5.Mic.release(2000); // Unclassified driver tail.
  }
  M5.Mic.onEnd = [&]()
  {
    session.poll();
    bool stopped;
    decoded(session.socket.output, stopped);
    TEST_ASSERT_FALSE(stopped); // Join must finish before stop publication.
  };
  session.audio.update(fakeMillis());
  M5.Mic.onEnd = {};
  session.poll();
  expected.append(150 * 640, '\0');
  bool stopped;
  const auto pcm = decoded(session.socket.output, stopped);
  TEST_ASSERT_TRUE(stopped);
  TEST_ASSERT_EQUAL(expected.size(), pcm.size());
  TEST_ASSERT_EQUAL_MEMORY(expected.data(), pcm.data(), pcm.size());
  const auto size = session.socket.output.size();
  session.poll();
  TEST_ASSERT_EQUAL(size, session.socket.output.size()); // Stop once.
  session.socket.respond();
  session.receive("");
  session.poll();
  assertError(Error::NONE, session.upload);
  TEST_ASSERT_EQUAL_STRING("hello", session.text);
  session.acknowledge();
}

void test_partial_writes_preserve_ring_and_masking_does_not_modify_pcm()
{
  for (size_t prefix : {1u, 7u, 8u, 108u, 647u})
  {
    Session session;
    session.start();
    session.socket.budget = prefix;
    session.frame(1234);
    const int16_t* held = RobotAudioTestAccess::frame(session.audio);
    TEST_ASSERT_NOT_NULL(held);
    for (size_t i = 0; i < RobotAudio::kFrameSamples; ++i)
    {
      TEST_ASSERT_EQUAL_INT16(1234, held[i]);
    }
    session.frames(61, 2000, false);
    TEST_ASSERT_EQUAL_INT16(1234, held[0]);
    session.socket.budget = 648 - prefix;
    session.poll();
    TEST_ASSERT_NOT_EQUAL(held, RobotAudioTestAccess::frame(session.audio));
    session.frame(3000, false);
    TEST_ASSERT_EQUAL_PTR(held, M5.Mic.queued.back().data);
    session.audio.stop();
    TEST_ASSERT_FALSE(M5.Mic.running);
    TEST_ASSERT_FALSE(session.audio.startStreaming());
    session.poll();
    assertError(Error::CANCELLED, session.upload);
    session.acknowledge();
    TEST_ASSERT_TRUE(session.audio.startStreaming());
    session.audio.stop();
  }
}

void test_quiet_noise_and_capture_failures_cancel_without_stop_and_hold_ring()
{
  for (unsigned cycle = 0; cycle < 10; ++cycle)
  {
    Session session;
    session.start();
    if (cycle % 2)
    {
      session.frames(5, -32768);
    }
    session.frames(150, 0);
    assertError(Error::CANCELLED, session.upload);
    TEST_ASSERT_EQUAL_INT(
        static_cast<int>(AudioStatus::NO_SPEECH), static_cast<int>(session.audio.status()));
    bool stopped;
    decoded(session.socket.output, stopped);
    TEST_ASSERT_FALSE(stopped);
    TEST_ASSERT_FALSE(session.audio.startStreaming());
    session.acknowledge();
  }
  for (unsigned failure = 0; failure < 3; ++failure)
  {
    Session session;
    session.start();
    if (failure == 0)
    {
      session.frames(63, 1000, false);
    }
    else
    {
      if (failure == 1)
      {
        M5.Mic.failRecord = true;
      }
      else
      {
        M5.Mic.running = false;
      }
      if (failure == 1)
      {
        M5.Mic.release(1000);
      }
      session.audio.update(20);
    }
    TEST_ASSERT_EQUAL_INT(
        static_cast<int>(AudioStatus::FAILED), static_cast<int>(session.audio.status()));
    session.poll();
    assertError(Error::CANCELLED, session.upload);
    TEST_ASSERT_FALSE(session.audio.startStreaming());
    session.acknowledge();
    M5.Mic.failRecord = false;
  }
}

void test_delayed_onset_cumulative_activity_and_hangover_reset_across_rollover()
{
  fakeMillis() = 0xFFFFF000u;
  Session session;
  session.start();
  session.frames(149, 299); // Just below activity at the initial quiet limit.
  session.frames(3, 300);
  session.frames(149, 299);
  session.frames(3, -300); // Cumulative 120 ms activity and a fresh hangover.
  session.frames(149, 299);
  TEST_ASSERT_EQUAL_INT(
      static_cast<int>(AudioStatus::RECORDING), static_cast<int>(session.audio.status()));
  session.frames(1, 0);
  TEST_ASSERT_EQUAL_INT(
      static_cast<int>(AudioStatus::RECORDED), static_cast<int>(session.audio.status()));
  bool stopped;
  const auto pcm = decoded(session.socket.output, stopped);
  TEST_ASSERT_TRUE(stopped);
  TEST_ASSERT_EQUAL_UINT((149 + 3 + 149 + 3 + 150) * 640, pcm.size());
  session.socket.respond();
  session.poll();
  assertError(Error::NONE, session.upload);
  session.acknowledge();
}

void test_measured_room_noise_returns_no_speech_at_three_seconds()
{
  for (unsigned cycle = 0; cycle < 2; ++cycle)
  {
    Session session;
    session.start();
    for (unsigned frame = 0; frame < 149; ++frame)
    {
      session.frame(frame % 40 == 0 ? 253 : 170);
    }
    TEST_ASSERT_EQUAL_INT(
        static_cast<int>(AudioStatus::RECORDING), static_cast<int>(session.audio.status()));
    session.frame(253);
    TEST_ASSERT_EQUAL_INT(
        static_cast<int>(AudioStatus::NO_SPEECH), static_cast<int>(session.audio.status()));
    TEST_ASSERT_FALSE(M5.Mic.running);
    assertError(Error::CANCELLED, session.upload);
    bool stopped;
    decoded(session.socket.output, stopped);
    TEST_ASSERT_FALSE(stopped);
    TEST_ASSERT_EQUAL_UINT(0, session.parser.textLength());
    session.acknowledge();
  }
}

void test_measured_room_noise_after_speech_finishes_at_three_seconds()
{
  for (unsigned cycle = 0; cycle < 2; ++cycle)
  {
    Session session;
    session.start();
    session.frames(6, 600);
    for (unsigned frame = 0; frame < 149; ++frame)
    {
      session.frame(frame % 40 == 0 ? 253 : 170);
    }
    TEST_ASSERT_EQUAL_INT(
        static_cast<int>(AudioStatus::RECORDING), static_cast<int>(session.audio.status()));
    session.frame(253);
    TEST_ASSERT_EQUAL_INT(
        static_cast<int>(AudioStatus::RECORDED), static_cast<int>(session.audio.status()));
    TEST_ASSERT_FALSE(M5.Mic.running);
    bool stopped;
    const auto pcm = decoded(session.socket.output, stopped);
    TEST_ASSERT_TRUE(stopped);
    TEST_ASSERT_EQUAL_UINT(156 * 640, pcm.size());
    const auto sent = session.socket.output.size();
    session.poll();
    TEST_ASSERT_EQUAL(sent, session.socket.output.size());
    session.socket.respond();
    session.poll();
    assertError(Error::NONE, session.upload);
    TEST_ASSERT_EQUAL_STRING("hello", session.text);
    session.acknowledge();
  }
}

void test_fragmented_transcript_with_ping_and_embedded_nul_preserves_length()
{
  Session session;
  session.start();
  session.finishCapture();
  session.socket.maxRead = 1;
  session.receive(ws("{\"type\":\"trans", 1, false) + ws("probe", 9)
                  + ws("cript\",\"text\":\"hi\\u0000é\"}", 0));
  assertError(Error::NONE, session.upload);
  TEST_ASSERT_EQUAL_UINT(5, session.parser.textLength());
  const char expected[] = {'h', 'i', 0, char(0xc3), char(0xa9)};
  TEST_ASSERT_EQUAL_MEMORY(expected, session.text, sizeof(expected));
  const auto sent = messages(session.socket.output);
  TEST_ASSERT_EQUAL_UINT(8, sent.back().opcode);
  TEST_ASSERT_EQUAL_UINT(10, sent[sent.size() - 2].opcode);
  TEST_ASSERT_EQUAL_STRING("probe", sent[sent.size() - 2].body.c_str());
  session.acknowledge();
}

void test_early_transcript_begun_before_stop_is_rejected_even_if_completed_after()
{
  for (unsigned phase = 0; phase < 3; ++phase)
  {
    Session session;
    session.prepare();
    session.receive(upgrade);
    if (phase)
    {
      session.receive(ws("{\"type\":\"audio.ready\"}"));
      session.attach();
    }
    if (phase == 2)
    {
      session.frames(6, 1000);
      session.frames(149, 0);
      session.receive(ws("{\"type\":\"transcript\",", 1, false));
      session.frames(1, 0);
      session.receive(ws("\"text\":\"early\"}", 0));
    }
    else
    {
      session.receive(ws("{\"type\":\"transcript\",\"text\":\"early\"}"));
    }
    assertError(Error::MALFORMED_RESPONSE, session.upload);
    session.audio.stop();
    session.acknowledge();
  }
}

void test_transcript_header_started_before_stop_cannot_become_a_result()
{
  Session session;
  session.start();
  session.frames(6, 1000);
  session.frames(149, 0);
  const auto response = ws("{\"type\":\"transcript\",\"text\":\"early\"}");
  session.receive(response.substr(0, 1));
  session.frames(1, 0);
  session.receive(response.substr(1));
  assertError(Error::MALFORMED_RESPONSE, session.upload);
  session.acknowledge();
}

void test_gateway_error_eof_malformed_frames_and_fragment_aggregate_are_bounded()
{
  std::vector<std::pair<std::string, Error>> cases = {
      {ws("{\"type\":\"error\",\"message\":\"upstream failed\"}"), Error::GATEWAY_REJECTED},
      {ws("not json"), Error::MALFORMED_RESPONSE}, {ws("binary", 2), Error::MALFORMED_RESPONSE},
      {ws("continuation", 0), Error::MALFORMED_RESPONSE},
      {ws("ping", 9, false), Error::MALFORMED_RESPONSE},
      {std::string("\x81\x80", 2), Error::MALFORMED_RESPONSE},
      {std::string("\xc1\x00", 2), Error::MALFORMED_RESPONSE},
      {std::string("\x81\x7f\x80\x00\x00\x00\x00\x01\x00\x00", 10), Error::MALFORMED_RESPONSE},
      {std::string("\x81\x7e\x00\x01x", 5), Error::MALFORMED_RESPONSE},
      {ws("x", 8), Error::MALFORMED_RESPONSE},
      {ws(std::string(126, 'x'), 9), Error::MALFORMED_RESPONSE},
      {ws(std::string(7000, ' '), 1, false) + ws(std::string(7000, ' '), 0),
          Error::RESPONSE_TOO_LARGE}};
  for (const auto& item : cases)
  {
    Session session;
    session.start();
    session.socket.budget = 0;
    session.receive(item.first);
    assertError(item.second, session.upload);
    session.audio.stop();
    TEST_ASSERT_FALSE(session.audio.startStreaming());
    session.acknowledge();
  }
  Session session;
  session.start();
  session.socket.disconnected = true;
  session.poll();
  assertError(Error::IO_FAILED, session.upload);
  session.acknowledge();
}

void test_absolute_write_and_first_result_deadlines_win_over_trickle_or_late_data()
{
  for (uint32_t start : {0u, 0xFFFFE000u})
  {
    fakeMillis() = start;
    Session session;
    session.start();
    session.socket.budget = 1;
    session.frame(1000);
    const uint32_t began = fakeMillis();
    session.socket.budget = 1;
    session.upload.update(began + 4999, session.socket);
    TEST_ASSERT_FALSE(session.upload.done());
    session.upload.update(began + 5000, session.socket);
    assertError(Error::TIMED_OUT, session.upload);
    session.acknowledge();
  }
  for (uint32_t wait : {24999u, 25000u})
  {
    Session session;
    session.start();
    session.finishCapture();
    session.socket.respond();
    session.upload.update(fakeMillis() + wait, session.socket);
    assertError(wait == 25000 ? Error::TIMED_OUT : Error::NONE, session.upload);
    if (wait == 25000)
    {
      TEST_ASSERT_FALSE(session.socket.incoming.empty());
    }
    session.acknowledge();
  }
}

void test_fragment_stall_ping_does_not_extend_text_deadline_and_cancel_preparation()
{
  Session session;
  session.start();
  session.finishCapture();
  session.receive(ws("{\"type\":", 1, false));
  fakeMillis() += 4999;
  session.receive(ws("still here", 9));
  TEST_ASSERT_FALSE(session.upload.done());
  fakeMillis() += 1;
  session.socket.respond();
  session.poll();
  assertError(Error::TIMED_OUT, session.upload);
  session.acknowledge();
  Session preparation;
  preparation.prepare();
  preparation.state.cancelled.store(true);
  preparation.receive(upgrade + ws("{\"type\":\"audio.ready\"}"));
  assertError(Error::CANCELLED, preparation.upload);
  TEST_ASSERT_FALSE(preparation.state.ready.load());
  TEST_ASSERT_FALSE(M5.Mic.running);
}

void test_concurrent_cancellation_during_write_never_sends_stop_or_more_pcm()
{
  for (bool quietTail : {false, true})
  {
    Session session;
    session.start();
    session.frames(6, 1000);
    if (quietTail)
    {
      session.frames(149, 0);
    }
    session.socket.maxWrite = 1;
    session.socket.onWrite = [&]() { session.state.cancelled.store(true); };
    session.frame(quietTail ? 0 : 1000);
    assertError(Error::CANCELLED, session.upload);
    const size_t size = session.socket.output.size();
    session.poll();
    TEST_ASSERT_EQUAL(size, session.socket.output.size());
    TEST_ASSERT_NOT_NULL(RobotAudioTestAccess::frame(session.audio));
    session.audio.stop();
    TEST_ASSERT_FALSE(session.audio.startStreaming());
    session.acknowledge();
  }
}

void test_close_is_masked_bounded_and_preserves_accepted_transcript_on_write_failure()
{
  for (unsigned mode = 0; mode < 4; ++mode)
  {
    Session session;
    session.start();
    session.finishCapture();
    if (mode == 1)
    {
      session.socket.writeFailed = true;
    }
    if (mode >= 2)
    {
      session.socket.budget = mode == 2 ? 0 : 1;
    }
    session.socket.respond();
    session.poll();
    assertError(Error::NONE, session.upload);
    TEST_ASSERT_EQUAL_STRING("hello", session.text);
    if (!mode)
    {
      const auto sent = messages(session.socket.output);
      TEST_ASSERT_EQUAL_UINT(8, sent.back().opcode);
      TEST_ASSERT_EQUAL_STRING_LEN("\x03\xe8", sent.back().body.data(), 2);
    }
    session.acknowledge();
  }
  Session peer;
  peer.start();
  const auto payload = std::string("\x03\xe8"
                                   "bye",
      5);
  peer.receive(ws(payload, 8));
  assertError(Error::IO_FAILED, peer.upload);
  const auto sent = messages(peer.socket.output);
  TEST_ASSERT_EQUAL_UINT(8, sent.back().opcode);
  TEST_ASSERT_EQUAL_MEMORY(payload.data(), sent.back().body.data(), payload.size());
  peer.acknowledge();
}

void test_early_transcript_behind_receive_budget_is_drained_before_stop()
{
  Session session;
  session.start();
  session.frames(6, 1000);
  session.frames(149, 0);
  // 257 legal control bytes hide the text header beyond a 256-byte receive poll.
  session.socket.incoming = ws(std::string(125, 'a'), 10) + ws(std::string(125, 'b'), 10)
                            + ws("c", 10) + ws("{\"type\":\"transcript\",\"text\":\"early\"}");
  session.frame(0);
  bool stopped;
  decoded(session.socket.output, stopped);
  TEST_ASSERT_FALSE(stopped);
  while (!session.upload.done() && !session.socket.incoming.empty())
  {
    session.poll();
  }
  assertError(Error::MALFORMED_RESPONSE, session.upload);
  decoded(session.socket.output, stopped);
  TEST_ASSERT_FALSE(stopped);
  session.acknowledge();
}

void test_early_input_during_final_pcm_or_partial_stop_cannot_become_a_result()
{
  for (bool partialStop : {false, true})
  {
    Session session;
    session.start();
    session.frames(6, 1000);
    session.frames(149, 0);
    const auto early = ws(std::string(125, 'a'), 10) + ws(std::string(125, 'b'), 10) + ws("c", 10)
                       + ws("{\"type\":\"transcript\",\"text\":\"early\"}");
    bool injected = false;
    if (partialStop)
    {
      session.socket.budget = 649; // Complete the 648-byte PCM frame, then only 1 stop byte.
    }
    else
    {
      session.socket.onWrite = [&]()
      {
        if (!injected)
        {
          session.socket.incoming = early;
          injected = true;
        }
      };
    }
    session.frame(0);
    if (partialStop)
    {
      session.socket.incoming = early;
    }
    const size_t written = session.socket.output.size();
    for (unsigned i = 0; i < 32 && !session.upload.done(); ++i)
    {
      session.poll();
    }
    assertError(Error::MALFORMED_RESPONSE, session.upload);
    TEST_ASSERT_EQUAL_UINT(written, session.socket.output.size());
    session.acknowledge();
  }
}

void test_receive_budget_defers_stop_cooperatively_until_would_block()
{
  Session session;
  session.start();
  session.frames(6, 1000);
  session.frames(149, 0);
  const auto pong = ws(std::string(125, 'p'), 10);
  for (unsigned i = 0; i < 32; ++i)
  {
    session.socket.incoming += pong;
  }
  session.frame(0);
  TEST_ASSERT_FALSE(session.socket.incoming.empty()); // One poll stays bounded.
  bool stopped;
  decoded(session.socket.output, stopped);
  TEST_ASSERT_FALSE(stopped);
  for (unsigned poll = 0; poll < 128 && !session.socket.incoming.empty(); ++poll)
  {
    session.poll();
    TEST_ASSERT_FALSE(session.upload.done());
  }
  TEST_ASSERT_TRUE(session.socket.incoming.empty());
  session.poll(); // Observe would-block even if the last read used the whole budget.
  decoded(session.socket.output, stopped);
  TEST_ASSERT_TRUE(stopped);
  session.socket.respond();
  session.poll();
  assertError(Error::NONE, session.upload);
  session.acknowledge();
}

void test_ignored_event_keeps_original_first_result_deadline()
{
  for (uint32_t wait : {9000u, 24999u, 25000u})
  {
    Session session;
    session.start();
    session.finishCapture();
    const uint32_t stoppedAt = fakeMillis();
    fakeMillis() = stoppedAt + 100;
    session.receive(ws("{\"type\":\"future.event\"}"));
    TEST_ASSERT_FALSE(session.upload.done());
    session.socket.respond();
    fakeMillis() = stoppedAt + wait;
    session.poll();
    assertError(wait == 25000 ? Error::TIMED_OUT : Error::NONE, session.upload);
    session.acknowledge();
  }
}

void test_coalesced_pings_keep_latest_pending_pong_during_capture()
{
  for (bool partialPcm : {false, true})
  {
    Session session;
    session.start();
    if (partialPcm)
    {
      session.socket.budget = 11;
      session.frame(1000);
    }
    session.receive(ws("older", 9) + ws("latest", 9));
    TEST_ASSERT_FALSE(session.upload.done());
    TEST_ASSERT_EQUAL_INT(
        static_cast<int>(AudioStatus::RECORDING), static_cast<int>(session.audio.status()));
    session.socket.budget = SIZE_MAX;
    session.poll();
    const auto sent = messages(session.socket.output);
    TEST_ASSERT_EQUAL_UINT(partialPcm ? 2 : 1, sent.size());
    if (partialPcm)
    {
      TEST_ASSERT_EQUAL_UINT(2, sent[0].opcode);
      TEST_ASSERT_EQUAL_UINT(640, sent[0].body.size());
    }
    TEST_ASSERT_EQUAL_UINT(10, sent.back().opcode);
    TEST_ASSERT_EQUAL_STRING("latest", sent.back().body.c_str());
    session.frame(1000);
    TEST_ASSERT_FALSE(session.upload.done());
    session.audio.stop();
    session.poll();
    assertError(Error::CANCELLED, session.upload);
    session.acknowledge();
  }
}

void test_cancellation_from_pre_stop_read_blocks_stop_for_both_signals()
{
  for (bool audioCancellation : {false, true})
  {
    for (bool readable : {false, true})
    {
      Session session;
      session.start();
      session.frames(6, 1000);
      session.frames(149, 0);
      bool finalPcmWritten = false;
      bool delivered = false;
      session.socket.onWrite = [&]()
      {
        finalPcmWritten = true;
        if (readable)
        {
          session.socket.incoming = ws("{\"type\":\"future.event\"}");
        }
      };
      session.socket.onRead = [&](int result)
      {
        if (finalPcmWritten && !delivered && (!readable || result > 0))
        {
          delivered = true;
          if (audioCancellation)
          {
            session.audio.stop();
          }
          else
          {
            session.state.cancelled.store(true);
          }
        }
      };
      session.frame(0);
      TEST_ASSERT_TRUE(delivered);
      bool stopped;
      decoded(session.socket.output, stopped);
      TEST_ASSERT_FALSE(stopped);
      assertError(Error::CANCELLED, session.upload);
      TEST_ASSERT_FALSE(session.audio.startStreaming()); // Keep borrow until close acknowledgment.
      session.acknowledge();
    }
  }
}

void test_cancellation_during_partial_stop_read_prevents_all_remaining_bytes()
{
  for (bool audioCancellation : {false, true})
  {
    for (bool readable : {false, true})
    {
      Session session;
      session.start();
      session.frames(6, 1000);
      session.frames(149, 0);
      session.socket.budget = 649; // Final PCM plus only the first stop header byte.
      session.frame(0);
      const size_t written = session.socket.output.size();
      session.socket.budget = SIZE_MAX;
      unsigned reads = 0;
      bool delivered = false;
      session.socket.onRead = [&](int)
      {
        if (++reads == 1 && readable)
        {
          session.socket.incoming = ws("{\"type\":\"future.event\"}");
        }
        if (reads == 2)
        {
          delivered = true;
          if (audioCancellation)
          {
            session.audio.stop();
          }
          else
          {
            session.state.cancelled.store(true);
          }
        }
      };
      session.poll();
      TEST_ASSERT_TRUE(delivered);
      TEST_ASSERT_EQUAL_UINT(written, session.socket.output.size());
      assertError(Error::CANCELLED, session.upload);
      TEST_ASSERT_FALSE(session.audio.startStreaming());
      session.acknowledge();
    }
  }
}

void test_cancellation_from_read_wins_over_readable_early_transcript()
{
  Session session;
  session.start();
  session.frames(6, 1000);
  session.frames(149, 0);
  bool finalPcmWritten = false;
  session.socket.onWrite = [&]()
  {
    finalPcmWritten = true;
    session.socket.incoming = ws("{\"type\":\"transcript\",\"text\":\"early\"}");
  };
  session.socket.onRead = [&](int result)
  {
    if (finalPcmWritten && result > 0)
    {
      session.state.cancelled.store(true);
    }
  };
  session.frame(0);
  assertError(Error::CANCELLED, session.upload);
  bool stopped;
  decoded(session.socket.output, stopped);
  TEST_ASSERT_FALSE(stopped);
  session.acknowledge();
}

void test_reply_pcm_starts_before_terminal_event_and_keeps_assistant_text()
{
  Session session;
  session.start();
  session.finishCapture();
  const std::string pcm(RobotAudio::kPlaybackPrebufferBytes, '\x31');
  session.receive(ws(pcm, 2));
  TEST_ASSERT_FALSE(session.upload.done());
  session.audio.update(fakeMillis());
  TEST_ASSERT_EQUAL_INT(static_cast<int>(AudioStatus::PLAYING),
      static_cast<int>(session.audio.status()));
  session.receive(ws("{\"type\":\"assistant.transcript\",\"text\":\"reply\"}"));
  TEST_ASSERT_FALSE(session.upload.done());
  session.receive(ws("{\"type\":\"future.event\"}") + ws("{\"type\":\"response.done\"}"));
  assertError(Error::NONE, session.upload);
  TEST_ASSERT_EQUAL_UINT(5, session.parser.textLength());
  TEST_ASSERT_EQUAL_STRING("reply", session.text);
  session.acknowledge();
}

std::string replyPcm(size_t count, size_t offset = 0)
{
  std::string pcm;
  for (size_t i = 0; i < count; ++i)
  {
    pcm.push_back(((i + offset) * 71 + (i + offset) / 256) & 255);
  }
  return pcm;
}

void drainReply(Session& session)
{
  for (unsigned step = 0; step < 1000 && session.audio.status() != AudioStatus::COMPLETE; ++step)
  {
    while (!M5.Speaker.queued.empty())
    {
      M5.Speaker.release();
    }
    fakeMillis() += 43;
    session.audio.update(fakeMillis());
  }
  TEST_ASSERT_EQUAL_INT(static_cast<int>(AudioStatus::COMPLETE),
      static_cast<int>(session.audio.status()));
}

void assertPlayed(const std::string& expected)
{
  TEST_ASSERT_EQUAL_UINT(expected.size(), M5.Speaker.consumed.size() * sizeof(int16_t));
  TEST_ASSERT_EQUAL_MEMORY(expected.data(), M5.Speaker.consumed.data(), expected.size());
}

void test_seventy_second_reply_backpressures_large_binary_frames_and_resumes_exactly()
{
  Session session;
  session.start();
  session.finishCapture();
  const auto expected = replyPcm(70 * 48000);
  // A legal 64-bit frame length larger than the ring is consumed incrementally.
  session.socket.incoming = ws(expected, 2) + ws("{\"type\":\"response.done\"}");
  const auto started = fakeMillis();
  for (unsigned i = 0; i < 20; ++i)
  {
    const auto before = session.socket.readBytes;
    session.poll();
    TEST_ASSERT_LESS_OR_EQUAL_UINT(8192, session.socket.readBytes - before);
  }
  TEST_ASSERT_FALSE(session.upload.done());
  TEST_ASSERT_EQUAL_UINT(0, session.audio.playbackWritableBytes());
  const auto unread = session.socket.incoming.size();
  const auto calls = session.socket.readCalls;
  fakeMillis() += 6000; // Deliberate read pause does not run the network clock.
  session.poll();
  TEST_ASSERT_FALSE(session.upload.done());
  TEST_ASSERT_EQUAL_UINT(unread, session.socket.incoming.size());
  TEST_ASSERT_EQUAL_UINT(calls, session.socket.readCalls);
  session.audio.update(fakeMillis());
  TEST_ASSERT_EQUAL_INT(static_cast<int>(AudioStatus::PLAYING),
      static_cast<int>(session.audio.status()));
  // Consume one speaker block per 43 ms (>70 seconds total) with a 10 ms worker.
  uint32_t nextRelease = fakeMillis() + 43;
  for (unsigned i = 0; i < 20000 && !session.upload.done(); ++i)
  {
    fakeMillis() += 10;
    if (static_cast<int32_t>(fakeMillis() - nextRelease) >= 0 && !M5.Speaker.queued.empty())
    {
      M5.Speaker.release();
      nextRelease += 43;
    }
    session.audio.update(fakeMillis());
    session.poll();
  }
  assertError(Error::NONE, session.upload);
  TEST_ASSERT_TRUE(session.upload.hasAudioReply());
  TEST_ASSERT_GREATER_THAN_UINT32(70000, fakeMillis() - started);
  TEST_ASSERT_TRUE(session.socket.incoming.empty());
  TEST_ASSERT_EQUAL_UINT(2, fakeHeap().allocations);
  // Worker acknowledgment may precede the final speaker blocks and DMA tail.
  RobotAudioTestAccess::acknowledge(session.audio);
  session.borrowed = false;
  session.audio.releasePlaybackProducer();
  TEST_ASSERT_FALSE(session.audio.startStreaming());
  drainReply(session);
  assertPlayed(expected);
  session.acknowledge();
}

void test_variable_fragmented_binary_and_odd_samples_survive_each_socket_split()
{
  const auto expected = replyPcm(14366);
  const auto wire = ws(expected.substr(0, 1), 2, false) + ws("probe", 9)
      + ws(expected.substr(1, 6143), 0) + ws(expected.substr(6144, 1), 2)
      + ws(expected.substr(6145), 2) + ws("{\"type\":\"response.done\"}");
  for (size_t split : {size_t(1), size_t(2), size_t(3), size_t(7), size_t(1024)})
  {
    M5 = FakeM5{};
    Session session;
    session.start();
    session.finishCapture();
    session.socket.maxRead = split;
    session.receive(wire);
    assertError(Error::NONE, session.upload);
    TEST_ASSERT_EQUAL_UINT(0, session.parser.textLength()); // Text is optional.
    session.audio.update(fakeMillis());
    drainReply(session);
    assertPlayed(expected);
    session.acknowledge();
  }
}

void test_short_finished_reply_plays_and_invalid_empty_or_odd_done_is_rejected()
{
  for (size_t bytes : {size_t(0), size_t(1), size_t(2), size_t(127)})
  {
    M5 = FakeM5{};
    Session session;
    session.start();
    session.finishCapture();
    const auto pcm = replyPcm(bytes);
    session.receive(ws(pcm, 2) + ws("{\"type\":\"response.done\"}"));
    if (bytes == 2)
    {
      assertError(Error::NONE, session.upload);
      session.audio.update(fakeMillis());
      drainReply(session);
      assertPlayed(pcm);
    }
    else
    {
      assertError(Error::MALFORMED_RESPONSE, session.upload);
      session.audio.update(fakeMillis());
      TEST_ASSERT_FALSE(M5.Speaker.running);
    }
    session.acknowledge();
  }
}

void test_legacy_transcript_cannot_complete_after_any_pcm_byte()
{
  for (size_t split : {size_t(1), size_t(1024)})
  {
    for (size_t bytes : {size_t(0), size_t(1), size_t(2), size_t(3)})
    {
      M5 = FakeM5{};
      Session session;
      session.start();
      session.finishCapture();
      session.socket.maxRead = split;
      session.receive(ws(replyPcm(bytes), 2)
          + ws("{\"type\":\"transcript\",\"text\":\"legacy\"}"));
      assertError(bytes ? Error::MALFORMED_RESPONSE : Error::NONE, session.upload);
      session.audio.update(fakeMillis());
      TEST_ASSERT_FALSE(M5.Speaker.running);
      session.acknowledge();
    }
  }
}

void test_early_binary_and_done_boundaries_and_invalid_64_bit_lengths()
{
  for (unsigned mode = 0; mode < 6; ++mode)
  {
    Session session;
    session.start();
    if (mode >= 2)
    {
      session.finishCapture();
    }
    if (mode == 0)
    {
      session.receive(ws("\x01\x02", 2));
    }
    else if (mode == 1 || mode == 2)
    {
      session.receive(ws("{\"type\":\"response.done\"}"));
    }
    else if (mode == 3)
    {
      session.receive(std::string("\x82\x7f\x80\x00\x00\x00\x00\x01\x00\x00", 10));
    }
    else if (mode == 4)
    {
      session.receive(std::string("\x82\x7f\x00\x00\x00\x00\x00\x00\x00\x7f", 10));
    }
    else
    {
      session.receive(ws("a", 2, false) + ws("b", 2));
    }
    assertError(Error::MALFORMED_RESPONSE, session.upload);
    session.acknowledge();
  }
  Session boundary;
  boundary.start();
  boundary.frames(6, 1000);
  boundary.frames(149, 0);
  boundary.receive(std::string("\x82", 1));
  boundary.frames(1, 0);
  boundary.receive(std::string("\x02" "ab", 3));
  assertError(Error::MALFORMED_RESPONSE, boundary.upload);
  boundary.acknowledge();
}

void test_reply_network_stall_ignores_pings_and_events_and_handles_rollover()
{
  for (uint32_t start : {0u, 0xffffe000u})
  {
    fakeMillis() = start;
    Session session;
    session.start();
    session.finishCapture();
    session.receive(ws(replyPcm(RobotAudio::kPlaybackPrebufferBytes), 2));
    session.audio.update(fakeMillis());
    const uint32_t progress = fakeMillis();
    fakeMillis() = progress + 4999;
    session.receive(ws("ping", 9) + ws("{\"type\":\"unrelated\"}"));
    TEST_ASSERT_FALSE(session.upload.done());
    fakeMillis() = progress + 5000;
    session.socket.incoming = ws(replyPcm(2), 2);
    session.poll();
    assertError(Error::TIMED_OUT, session.upload);
    TEST_ASSERT_FALSE(session.socket.incoming.empty()); // Expiry wins over late bytes.
    session.audio.update(fakeMillis());
    TEST_ASSERT_FALSE(M5.Speaker.running);
    session.acknowledge();
  }
}

void test_error_or_eof_after_playback_starts_cancels_and_holds_storage_until_ack()
{
  for (bool eof : {false, true})
  {
    M5 = FakeM5{};
    Session session;
    session.start();
    session.finishCapture();
    session.receive(ws(replyPcm(RobotAudio::kPlaybackPrebufferBytes), 2));
    session.audio.update(fakeMillis());
    TEST_ASSERT_TRUE(M5.Speaker.running);
    if (eof)
    {
      session.socket.disconnected = true;
      session.poll();
    }
    else
    {
      session.receive(ws("{\"type\":\"error\"}"));
    }
    assertError(eof ? Error::IO_FAILED : Error::GATEWAY_REJECTED, session.upload);
    session.audio.update(fakeMillis());
    TEST_ASSERT_FALSE(M5.Speaker.running);
    TEST_ASSERT_FALSE(session.audio.prepareQueuedPlayback());
    TEST_ASSERT_FALSE(session.audio.startStreaming());
    session.acknowledge();
    TEST_ASSERT_TRUE(session.audio.prepareQueuedPlayback());
    session.audio.cancelQueuedPlayback();
    session.audio.releasePlaybackProducer();
    session.audio.stop();
  }
}

void test_result_receive_budget_has_throughput_margin_at_ten_ms_polling()
{
  Session session;
  session.start();
  session.finishCapture();
  session.socket.incoming = ws(replyPcm(12000), 2);
  const auto before = session.socket.readBytes;
  session.poll();
  TEST_ASSERT_GREATER_THAN_UINT(480, session.socket.readBytes - before);
  TEST_ASSERT_LESS_OR_EQUAL_UINT(8192, session.socket.readBytes - before);
  TEST_ASSERT_FALSE(session.socket.incoming.empty());
  session.audio.stop();
  session.poll();
  assertError(Error::CANCELLED, session.upload);
  session.acknowledge();
}

void test_timely_legacy_text_retains_partial_window_past_first_data_deadline()
{
  for (uint32_t start : {0u, 0xffff0000u})
  {
    fakeMillis() = start;
    Session session;
    session.start();
    session.finishCapture();
    const auto stopped = fakeMillis();
    fakeMillis() = stopped + 24999;
    session.receive(ws("{\"type\":\"trans", 1, false));
    fakeMillis() += 4999;
    session.receive(ws("cript\",\"text\":\"hello\"}", 0));
    assertError(Error::NONE, session.upload);
    TEST_ASSERT_EQUAL_STRING("hello", session.text);
    session.acknowledge();
  }
}

void test_oversized_optional_assistant_text_does_not_stop_pcm()
{
  Session session;
  session.start();
  session.finishCapture();
  session.receive(ws("{\"type\":\"assistant.transcript\",\"text\":\"" + std::string(70000, 'x') + "\"}"));
  TEST_ASSERT_FALSE(session.upload.done());
  session.receive(ws(replyPcm(2), 2) + ws("{\"type\":\"response.done\"}"));
  assertError(Error::NONE, session.upload);
  TEST_ASSERT_EQUAL_UINT(0, session.parser.textLength());
  session.audio.update(fakeMillis());
  drainReply(session);
  assertPlayed(replyPcm(2));
  session.acknowledge();
}

void test_coalesced_tiny_deltas_keep_receive_throughput_above_pcm_rate()
{
  Session session;
  session.start();
  session.finishCapture();
  for (unsigned i = 0; i < 1000; ++i)
  {
    session.socket.incoming += ws(replyPcm(2, i * 2), 2);
  }
  const auto before = session.audio.playbackWritableBytes();
  session.poll();
  TEST_ASSERT_GREATER_THAN_UINT(480, before - session.audio.playbackWritableBytes());
  TEST_ASSERT_FALSE(session.upload.done());
  session.audio.stop();
  session.poll();
  assertError(Error::CANCELLED, session.upload);
  session.acknowledge();
}

void test_reserved_read_handles_half_sample_and_headers_at_full_ring_boundary()
{
  Session session;
  session.start();
  session.finishCapture();
  const auto expected = replyPcm(RobotAudio::kPlaybackBytes);
  session.socket.incoming = ws(expected.substr(0, expected.size() - 2), 2)
      + ws(expected.substr(expected.size() - 2, 1), 2)
      + ws(expected.substr(expected.size() - 1), 2) + ws("{\"type\":\"response.done\"}");
  for (unsigned i = 0; i < 20 && session.audio.playbackWritableBytes(); ++i)
  {
    session.poll();
  }
  TEST_ASSERT_FALSE(session.upload.done());
  TEST_ASSERT_EQUAL_UINT(0, session.audio.playbackWritableBytes());
  const auto unread = session.socket.incoming.size();
  session.poll();
  TEST_ASSERT_EQUAL_UINT(unread, session.socket.incoming.size());
  session.audio.update(fakeMillis());
  for (unsigned i = 0; i < 100 && !session.upload.done(); ++i)
  {
    while (!M5.Speaker.queued.empty())
    {
      M5.Speaker.release();
    }
    fakeMillis() += 43;
    session.audio.update(fakeMillis());
    session.poll();
  }
  assertError(Error::NONE, session.upload);
  drainReply(session);
  assertPlayed(expected);
  session.acknowledge();
}

int main()
{
  UNITY_BEGIN();
  RUN_TEST(test_reserved_read_handles_half_sample_and_headers_at_full_ring_boundary);
  RUN_TEST(test_coalesced_tiny_deltas_keep_receive_throughput_above_pcm_rate);
  RUN_TEST(test_timely_legacy_text_retains_partial_window_past_first_data_deadline);
  RUN_TEST(test_oversized_optional_assistant_text_does_not_stop_pcm);
  RUN_TEST(test_seventy_second_reply_backpressures_large_binary_frames_and_resumes_exactly);
  RUN_TEST(test_variable_fragmented_binary_and_odd_samples_survive_each_socket_split);
  RUN_TEST(test_short_finished_reply_plays_and_invalid_empty_or_odd_done_is_rejected);
  RUN_TEST(test_legacy_transcript_cannot_complete_after_any_pcm_byte);
  RUN_TEST(test_early_binary_and_done_boundaries_and_invalid_64_bit_lengths);
  RUN_TEST(test_reply_network_stall_ignores_pings_and_events_and_handles_rollover);
  RUN_TEST(test_error_or_eof_after_playback_starts_cancels_and_holds_storage_until_ack);
  RUN_TEST(test_result_receive_budget_has_throughput_margin_at_ten_ms_polling);
  RUN_TEST(test_reply_pcm_starts_before_terminal_event_and_keeps_assistant_text);
  RUN_TEST(test_cancellation_from_pre_stop_read_blocks_stop_for_both_signals);
  RUN_TEST(test_cancellation_during_partial_stop_read_prevents_all_remaining_bytes);
  RUN_TEST(test_cancellation_from_read_wins_over_readable_early_transcript);
  RUN_TEST(test_early_transcript_behind_receive_budget_is_drained_before_stop);
  RUN_TEST(test_early_input_during_final_pcm_or_partial_stop_cannot_become_a_result);
  RUN_TEST(test_receive_budget_defers_stop_cooperatively_until_would_block);
  RUN_TEST(test_ignored_event_keeps_original_first_result_deadline);
  RUN_TEST(test_coalesced_pings_keep_latest_pending_pong_during_capture);
  RUN_TEST(test_close_is_masked_bounded_and_preserves_accepted_transcript_on_write_failure);
  RUN_TEST(test_concurrent_cancellation_during_write_never_sends_stop_or_more_pcm);
  RUN_TEST(test_readiness_waits_without_microphone_and_total_deadline_rolls_over);
  RUN_TEST(test_connect_time_counts_toward_ready_limit_without_consuming_header_write_budget);
  RUN_TEST(test_upgrade_and_ready_handle_every_split_and_bounded_headers);
  RUN_TEST(test_seventy_seconds_streams_ordered_frames_and_exact_tail_before_stop);
  RUN_TEST(test_partial_writes_preserve_ring_and_masking_does_not_modify_pcm);
  RUN_TEST(test_quiet_noise_and_capture_failures_cancel_without_stop_and_hold_ring);
  RUN_TEST(test_delayed_onset_cumulative_activity_and_hangover_reset_across_rollover);
  RUN_TEST(test_measured_room_noise_returns_no_speech_at_three_seconds);
  RUN_TEST(test_measured_room_noise_after_speech_finishes_at_three_seconds);
  RUN_TEST(test_fragmented_transcript_with_ping_and_embedded_nul_preserves_length);
  RUN_TEST(test_early_transcript_begun_before_stop_is_rejected_even_if_completed_after);
  RUN_TEST(test_transcript_header_started_before_stop_cannot_become_a_result);
  RUN_TEST(test_gateway_error_eof_malformed_frames_and_fragment_aggregate_are_bounded);
  RUN_TEST(test_absolute_write_and_first_result_deadlines_win_over_trickle_or_late_data);
  RUN_TEST(test_fragment_stall_ping_does_not_extend_text_deadline_and_cancel_preparation);
  return UNITY_END();
}
