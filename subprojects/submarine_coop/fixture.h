#pragma once

#include <cstdint>

#include <glm/vec3.hpp>

namespace submarine_coop {

// A box of the cabin or of the airlock frame in cabin coordinates (+X bow, +Y up, +Z starboard, metres).
struct fixture {
  glm::vec3 centre{0};
  glm::vec3 half{0};
  uint32_t paint = 0;
  bool ceiling = false; // Hidden in the overview from above.
};

}
