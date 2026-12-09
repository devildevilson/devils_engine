#include "interior_demo.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace submarine_coop::interior {

actor_input walk_to(const cabin_state& state, const glm::vec2 destination_xz) {
  const auto& crew = state.crew;
  const auto delta = destination_xz - glm::vec2(crew.feet.x, crew.feet.z);
  const auto axis = delta / std::max(.28f, glm::length(delta));
  const float x = std::cos(crew.heading);
  const float z = std::sin(crew.heading);
  return {.forward = x * axis.x + z * axis.y, .right = x * axis.y - z * axis.x};
}

actor_input look_at(const cabin_state& state, const glm::vec3 destination, const bool use) {
  const auto& crew = state.crew;
  const auto delta = destination - crew.eye;
  const float heading = std::atan2(delta.z, delta.x);
  const float pitch = std::atan2(delta.y, std::hypot(delta.x, delta.z));
  return {.turn_delta = std::remainder(heading - crew.heading, 2 * std::numbers::pi_v<float>),
          .pitch_delta = pitch - crew.pitch, .use = use};
}

actor_input point_at(const operator_state& hands, const glm::vec2 uv, const bool repair) {
  return {.cursor_delta = uv - hands.cursor, .primary = !repair, .repair = repair};
}

}
