#pragma once

#include <array>
#include <cstdint>
#include <optional>
#include <string_view>
#include <vector>

#include <glm/vec2.hpp>

#include "fixture.h"
#include "interior_station.h"

namespace submarine_coop::interior {

// The airlock on the starboard side, from scene/room.tavl.
struct airlock_shape {
  float x = 0; // Centre of the hatch along the hull.
  float seam = 0; // The plane where the boat's flange meets the station hatch.
  float half_width = 0;
  float transfer = 0; // The band on both sides of the seam where the actor changes worlds.
  fixture shutter;
  fixture handle; // Its centre is an offset from the shutter's centre.
  fixture approach_floor;
  fixture station_floor;
  std::array<fixture, 4> flange;
  std::array<fixture, 3> station_frame;
};

// The still furniture of the cabin, from scene/room.tavl.
struct room_shape {
  std::vector<fixture> fixtures; // Collide in the cabin world.
  std::vector<fixture> lamps; // Only seen; hidden in the overview with the ceiling.
  std::vector<fixture> trim; // Only seen.
  std::vector<fixture> seams; // Floor seams of the stand.
  airlock_shape airlock;
};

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

// Install the documents for the process, like load_posts: once, and the same text again is no change.
const room_shape& load_room(std::string_view tavl, std::string_view source);
const equipment_shape& load_equipment(std::string_view tavl, std::string_view source);
const room_shape& room_geometry();
const equipment_shape& equipment_geometry();
inline const airlock_shape& airlock_geometry() { return room_geometry().airlock; }

}
