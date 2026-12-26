#pragma once

#include <array>
#include <cstdint>
#include <cstring>

namespace WakeNetFixture
{
  struct State
  {
    bool present = true;
    std::array<uint8_t, 160> header{};
    unsigned loads = 0;
    unsigned unloads = 0;
    unsigned creates = 0;
    unsigned destroys = 0;
    unsigned resets = 0;
    unsigned detections = 0;
    int chunkSize = 512;
    int sampleRate = 16000;
    int channels = 1;
    bool match = false;
    bool failCreate = false;
    std::array<int16_t, 512> lastChunk{};
  };

  inline State& state()
  {
    static State fixture;
    return fixture;
  }

  inline void installModel()
  {
    auto& header = state().header;
    header.fill(0);
    header[0] = 1;
    std::memcpy(header.data() + 4, "wn9_histackchan_tts3", 20);
    header[36] = 3;
    const char* names[] = {"wn9_index", "wn9_data", "_MODEL_INFO_"};
    for (size_t i = 0; i < 3; ++i)
    {
      const size_t entry = 40 + 40 * i;
      std::strcpy(reinterpret_cast<char*>(header.data() + entry), names[i]);
      header[entry + 32] = 160 + i;
      header[entry + 36] = 1;
    }
  }
}

struct esp_partition_t { size_t size = 0x50000; };
constexpr int ESP_PARTITION_TYPE_DATA = 1;
constexpr int ESP_PARTITION_SUBTYPE_ANY = 255;
constexpr int ESP_OK = 0;

inline const esp_partition_t* esp_partition_find_first(int, int, const char*)
{
  static const esp_partition_t partition;
  return WakeNetFixture::state().present ? &partition : nullptr;
}

inline int esp_partition_read(const esp_partition_t*, size_t offset, void* out, size_t size)
{
  const auto& header = WakeNetFixture::state().header;
  if (offset > header.size() || size > header.size() - offset)
  {
    return -1;
  }
  std::memcpy(out, header.data() + offset, size);
  return ESP_OK;
}
