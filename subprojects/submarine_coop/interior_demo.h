#pragma once

#include <vector>

#include "console.h"

namespace submarine_coop::interior {

actor_input walk_to(const cabin_state&, glm::vec2 destination_xz);
actor_input look_at(const cabin_state&, glm::vec3 destination, bool use = false);
actor_input point_at(const operator_state&, glm::vec2 uv, bool repair = false);

}
