#pragma once

#include <vector>

#include "console.h"

namespace submarine_coop::interior {

actor_input walk_to(const cabin_state&, glm::vec2 destination_xz);
actor_input look_at(const cabin_state&, glm::vec3 destination, bool use = false);
actor_input point_at(const operator_state&, glm::vec2 uv, bool repair = false);
glm::vec2 course_point(const cabin_state&, float heading);

class panel_replay {
public:
  actor_input next(const cabin_state&, const operator_state&);

private:
  size_t waypoint_ = 0;
  uint32_t panel_ticks_ = 0;
};

class optic_replay {
public:
  actor_input next(const cabin_state&, const operator_state&);

private:
  size_t waypoint_ = 0;
  uint32_t ticks_ = 0;
};

}
