#include "RobotWakeWord.h"

#include "RobotAudio.h"
#include <esp_partition.h>
#include <esp_wn_models.h>
#include <model_path.h>

#include <algorithm>
#include <cstring>
#include <new>

namespace
{
  constexpr char kPhrase[] = "Hi StackChan";
  constexpr char kModel[] = "wn9_histackchan_tts3";
  constexpr char kPartition[] = "model";

  uint32_t readUint32(const uint8_t* bytes)
  {
    return uint32_t(bytes[0]) | (uint32_t(bytes[1]) << 8)
        | (uint32_t(bytes[2]) << 16) | (uint32_t(bytes[3]) << 24);
  }

  bool hasModelImage()
  {
    const auto* partition = esp_partition_find_first(
        ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, kPartition);
    constexpr size_t kNameBytes = 32;
    constexpr size_t kFileEntryBytes = kNameBytes + 2 * sizeof(uint32_t);
    constexpr size_t kPrefixBytes = sizeof(uint32_t) + kNameBytes + sizeof(uint32_t);
    constexpr const char* kFiles[] = {"wn9_index", "wn9_data", "_MODEL_INFO_"};
    uint8_t header[kPrefixBytes + 3 * kFileEntryBytes];

    // The SDK trusts the packed file table. Reject erased storage, a different
    // image and file ranges outside this partition before asking it to map.
    if (!partition || esp_partition_read(partition, 0, header, sizeof(header)) != ESP_OK
        || readUint32(header) != 1
        || std::strncmp(reinterpret_cast<const char*>(header + 4), kModel, kNameBytes) != 0
        || readUint32(header + 4 + kNameBytes) != 3)
    {
      return false;
    }

    size_t end = sizeof(header);
    for (size_t i = 0; i < 3; ++i)
    {
      const auto* entry = header + kPrefixBytes + i * kFileEntryBytes;
      const size_t offset = readUint32(entry + kNameBytes);
      const size_t size = readUint32(entry + kNameBytes + sizeof(uint32_t));
      if (std::strncmp(reinterpret_cast<const char*>(entry), kFiles[i], kNameBytes) != 0
          || offset < end || offset > partition->size || size == 0
          || size > partition->size - offset)
      {
        return false;
      }
      end = offset + size;
    }
    return true;
  }
}

struct RobotWakeWord::Engine
{
  srmodel_list_t* models = nullptr;
  const esp_wn_iface_t* iface = nullptr;
  model_iface_data_t* model = nullptr;
  std::unique_ptr<int16_t[]> chunk;
  size_t capacity = 0;
  size_t filled = 0;
  bool hasHistory = false;

  ~Engine()
  {
    if (model)
    {
      iface->destroy(model);
    }
    if (models)
    {
      esp_srmodel_deinit(models);
    }
  }
};

RobotWakeWord::RobotWakeWord() = default;
RobotWakeWord::~RobotWakeWord() = default;

RobotWakeWord::Status RobotWakeWord::begin(const char* phrase)
{
  engine.reset();
  if (!phrase || !*phrase)
  {
    return Status::NOT_REQUESTED;
  }
  if (std::strcmp(phrase, kPhrase) != 0)
  {
    return Status::UNSUPPORTED_PHRASE;
  }
  if (!hasModelImage())
  {
    return Status::MODEL_UNAVAILABLE;
  }

  std::unique_ptr<Engine> next(new (std::nothrow) Engine);
  if (!next)
  {
    return Status::MODEL_UNAVAILABLE;
  }
  next->models = esp_srmodel_init(kPartition);
  if (!next->models || next->models->num != 1
      || std::strcmp(next->models->model_name[0], kModel) != 0)
  {
    return Status::MODEL_UNAVAILABLE;
  }
  next->iface = esp_wn_handle_from_name(kModel);
  if (next->iface)
  {
    next->model = next->iface->create(kModel, DET_MODE_90);
  }
  if (!next->model)
  {
    return Status::MODEL_INCOMPATIBLE;
  }

  const int samples = next->iface->get_samp_chunksize(next->model);
  if (samples <= 0 || next->iface->get_channel_num(next->model) != 1
      || next->iface->get_samp_rate(next->model) != static_cast<int>(RobotAudio::kSampleRate))
  {
    return Status::MODEL_INCOMPATIBLE;
  }
  next->capacity = samples;
  next->chunk.reset(new (std::nothrow) int16_t[next->capacity]);
  if (!next->chunk)
  {
    return Status::MODEL_UNAVAILABLE;
  }
  engine = std::move(next);
  return Status::READY;
}

bool RobotWakeWord::detect(const int16_t* samples, size_t count)
{
  if (!engine)
  {
    return false;
  }

  auto& active = *engine;
  bool matched = false;
  while (count > 0)
  {
    const size_t copied = std::min(count, active.capacity - active.filled);
    std::copy_n(samples, copied, active.chunk.get() + active.filled);
    active.filled += copied;
    count -= copied;
    samples += copied;
    if (active.filled == active.capacity)
    {
      active.hasHistory = true;
      if (active.iface->detect(active.model, active.chunk.get()) == WAKENET_DETECTED)
      {
        matched = true;
      }
      active.filled = 0;
    }
  }
  return matched;
}

bool RobotWakeWord::reset()
{
  if (!engine)
  {
    return false;
  }

  engine->filled = 0;
  if (!engine->hasHistory)
  {
    return true;
  }

  // This ESP32-S3 WakeNet9 SDK's clean() walks nine convolution queue
  // pointers even though create() allocates six. Recreate the detector on
  // rearm, keeping the flash model mapped and retaining the PCM buffer.
  engine->iface->destroy(engine->model);
  engine->model = engine->iface->create(kModel, DET_MODE_90);
  if (!engine->model)
  {
    engine.reset();
    return false;
  }
  engine->hasHistory = false;
  return true;
}
