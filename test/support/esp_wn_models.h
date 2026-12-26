#pragma once

#include <algorithm>
#include "esp_partition.h"

struct model_iface_data_t {};
enum det_mode_t { DET_MODE_90 };
enum wakenet_state_t { WAKENET_NO_DETECT = 0, WAKENET_DETECTED = 1 };

struct esp_wn_iface_t
{
  model_iface_data_t* (*create)(const void*, det_mode_t);
  int (*get_samp_chunksize)(model_iface_data_t*);
  int (*get_samp_rate)(model_iface_data_t*);
  int (*get_channel_num)(model_iface_data_t*);
  wakenet_state_t (*detect)(model_iface_data_t*, int16_t*);
  void (*clean)(model_iface_data_t*);
  void (*destroy)(model_iface_data_t*);
};

inline const esp_wn_iface_t* esp_wn_handle_from_name(const char*)
{
  using WakeNetFixture::state;
  static const esp_wn_iface_t iface{
    [](const void*, det_mode_t) -> model_iface_data_t* {
      static model_iface_data_t data;
      ++state().creates;
      return state().failCreate ? nullptr : &data;
    },
    [](model_iface_data_t*) { return state().chunkSize; },
    [](model_iface_data_t*) { return state().sampleRate; },
    [](model_iface_data_t*) { return state().channels; },
    [](model_iface_data_t*, int16_t* samples) {
      auto& fixture = state();
      ++fixture.detections;
      std::copy_n(samples, std::min(fixture.lastChunk.size(),
          static_cast<size_t>(fixture.chunkSize)), fixture.lastChunk.begin());
      const bool matched = fixture.match;
      fixture.match = false;
      return matched ? WAKENET_DETECTED : WAKENET_NO_DETECT;
    },
    [](model_iface_data_t*) { ++state().resets; },
    [](model_iface_data_t*) { ++state().destroys; }
  };
  return &iface;
}
