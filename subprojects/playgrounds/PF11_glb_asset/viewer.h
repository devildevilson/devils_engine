#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace devils_engine::pf11 {

struct model;

struct view_options {
  uint32_t clip = 0;
  uint32_t frames = 0;
  std::optional<float> fixed_time;
  std::string dump;
  std::string title;
  bool validation = false;
};

int run_viewer(const model& asset, const view_options& options);

} // namespace devils_engine::pf11
