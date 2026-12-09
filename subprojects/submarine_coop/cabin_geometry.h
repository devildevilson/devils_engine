#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

#include <glm/vec2.hpp>

#include "interior_station.h"

namespace submarine_coop::interior {

enum class part_kind : uint8_t { block, pin, wire };

// A still part of the equipment on a post, from scene/equipment.tavl, in fractions of the post's surface.
struct equipment_part {
  part_kind kind = part_kind::block;
  rect area{};
  glm::vec2 point{0};
  std::vector<glm::vec2> path;
  float depth = 0;
  float thickness = 0;
  float radius = 0;
  uint32_t paint = 0;
  int32_t fault_module = -1; // A breaker module whose fault changes the part: paint and maybe place.
  uint32_t fault_paint = 0;
  std::optional<rect> fault_area;
};

struct equipment_shape {
  std::vector<equipment_part> breaker;
  std::vector<equipment_part> optics;
};

// Installs the document for the process, like load_posts: once, and the same text again is no change.
const equipment_shape& load_equipment(std::string_view tavl, std::string_view source);
const equipment_shape& equipment_geometry();

}
