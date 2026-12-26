#pragma once

#include "esp_partition.h"

struct srmodel_list_t
{
  int num;
  char** model_name;
};

inline srmodel_list_t* esp_srmodel_init(const char*)
{
  ++WakeNetFixture::state().loads;
  static char name[] = "wn9_histackchan_tts3";
  static char* names[] = {name};
  static srmodel_list_t models{1, names};
  return &models;
}

inline void esp_srmodel_deinit(srmodel_list_t*)
{
  ++WakeNetFixture::state().unloads;
}
