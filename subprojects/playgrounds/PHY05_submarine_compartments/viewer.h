#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>

namespace devils_engine::phy05 {

struct boat_layout;

struct viewer_options {
  uint32_t frames = 0;
  bool cutaway = false;
  bool section = false;
  bool validation = false;
  // Упасть куклой на первом шаге: для короткой проверки отрисовки звеньев.
  bool fall = false;
  std::optional<std::size_t> deck;
};

void run_viewer(const viewer_options& options, const boat_layout& layout);

}
