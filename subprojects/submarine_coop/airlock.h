#pragma once

#include <array>
#include <cstdint>

#include <glm/vec3.hpp>

namespace submarine_coop {

struct fixture {
  glm::vec3 centre;
  glm::vec3 half;
  uint32_t paint;
  bool ceiling = false;
};

namespace airlock {

// Cabin coordinates. The starboard flange mates with the plane of the station hatch.
inline constexpr float x = -3.46f;
inline constexpr float seam = 2.12f;
inline constexpr float half_width = .76f;
inline constexpr float height = 2.15f;
inline constexpr float transfer = .16f;
inline const fixture shutter{{x, height / 2, 1.83f}, {half_width, height / 2, .065f}, 0x47616a};
inline const std::array flange{
  fixture{{x, -.12f, 2.01f}, {half_width, .12f, .11f}, 0xa7844d},
  fixture{{x - half_width - .12f, height / 2, 2.01f}, {.12f, height / 2, .11f}, 0xa7844d},
  fixture{{x + half_width + .12f, height / 2, 2.01f}, {.12f, height / 2, .11f}, 0xa7844d},
  fixture{{x, height + .12f, 2.01f}, {half_width + .24f, .12f, .11f}, 0xa7844d},
};
// The two owners both have a little track beyond the handoff plane. Each gets
// the opposite floor segment that the actor still needs while crossing the seam.
inline const fixture approach_floor{{x, -.12f, 1.82f}, {half_width, .12f, .30f}, 0x576b67};
inline const fixture station_floor{{x, -.12f, seam + .31f}, {half_width, .12f, .31f}, 0x576b67};
inline const std::array station_frame{
  fixture{{x - 1.20f, 1.39f, seam + .10f}, {.44f, 1.45f, .10f}, 0x786143},
  fixture{{x + 1.20f, 1.39f, seam + .10f}, {.44f, 1.45f, .10f}, 0x786143},
  fixture{{x, 2.48f, seam + .10f}, {half_width, .33f, .10f}, 0x786143},
};

}
}
