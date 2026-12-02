#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <vector>

inline uint32_t& fakeMillis() { static uint32_t now = 0; return now; }
inline uint32_t millis() { return fakeMillis(); }

// Native-only driver boundary: model the two request slots and delayed release.
struct FakeMic
{
  struct Config {};
  struct Request { int16_t* data; size_t count; };
  std::deque<Request> queued;
  void* context = nullptr;
  void (*callback)(void*, void*, size_t) = nullptr;
  bool running = false;
  bool failBegin = false;
  bool failRecord = false;
  unsigned endCalls = 0;
  std::function<void()> onEnd;
  std::function<void()> onBegin;

  Config config() const { return {}; }
  void config(Config) {}
  bool begin()
  {
    if (onBegin) onBegin();
    return running = !failBegin;
  }
  bool isRunning() const { return running; }
  size_t isRecording() const { return queued.size(); }
  void setBufferReleaseCallback(void* args, void (*func)(void*, void*, size_t))
  {
    context = args;
    callback = func;
  }
  bool record(int16_t* data, size_t count, uint32_t, bool)
  {
    if (failRecord || !running || queued.size() >= 2) return false;
    queued.push_back({data, count});
    return true;
  }
  Request release(int16_t amplitude, bool notify = true)
  {
    const Request request = queued.front();
    queued.pop_front();
    std::fill(request.data, request.data + request.count, amplitude);
    if (notify && callback) callback(context, request.data, request.count);
    return request;
  }
  void end()
  {
    endCalls++;
    if (onEnd) onEnd();
    running = false;
    queued.clear();
  }
};

struct FakeSpeaker
{
  struct Config
  {
    uint32_t sample_rate = 16000;
    size_t dma_buf_count = 8;
    size_t dma_buf_len = 128;
    uint8_t magnification = 16;
  };
  struct Request
  {
    const int16_t* data;
    size_t count;
    uint32_t rate;
    bool stereo;
    uint32_t repeat;
    uint8_t channel;
    uint8_t masterVolume;
    uint8_t channelVolume;
  };
  bool running = false;
  bool failBegin = false;
  bool failPlay = false;
  size_t playedSamples = 0;
  unsigned endCalls = 0;
  uint8_t masterVolume = 0;
  uint8_t channelVolume = 0;
  Config settings;
  std::deque<Request> queued;
  std::vector<int16_t> consumed;
  void* context = nullptr;
  void (*callback)(void*, const void*, uint8_t) = nullptr;
  std::function<void()> onEnd;
  Config config() const { return settings; }
  void config(Config value) { settings = value; }
  bool begin() { return running = !failBegin; }
  bool isRunning() const { return running; }
  size_t isPlaying(uint8_t) const { return queued.size(); }
  void setVolume(uint8_t value) { masterVolume = value; }
  void setAllChannelVolume(uint8_t value) { channelVolume = value; }
  void setChannelVolume(uint8_t, uint8_t value) { channelVolume = value; }
  void setBufferReleaseCallback(void* args, void (*func)(void*, const void*, uint8_t))
  {
    context = args;
    callback = func;
  }
  bool playRaw(const int16_t* data, size_t count, uint32_t rate, bool stereo,
      uint32_t repeat, uint8_t channel, bool stop)
  {
    if (failPlay || !running || stop || queued.size() >= 2) return false;
    const Request request{data, count, rate, stereo, repeat, channel, masterVolume, channelVolume};
    queued.push_back(request);
    playedSamples = count;
    return true;
  }
  Request release(bool notify = true)
  {
    const Request request = queued.front();
    queued.pop_front();
    consumed.insert(consumed.end(), request.data, request.data + request.count);
    if (notify && callback) callback(context, request.data, request.channel);
    return request;
  }
  void end()
  {
    ++endCalls;
    if (onEnd) onEnd();
    running = false;
    queued.clear();
  }
};

struct FakeTouch
{
  bool pressed = false;
  struct Detail
  {
    bool pressed;
    bool wasPressed() const { return pressed; }
  };
  Detail getDetail()
  {
    const Detail detail{pressed};
    pressed = false;
    return detail;
  }
};

struct FakeM5
{
  FakeTouch Touch;
  FakeMic Mic;
  FakeSpeaker Speaker;
};

inline FakeM5& fakeM5()
{
  static FakeM5 hardware;
  return hardware;
}
#define M5 fakeM5()
