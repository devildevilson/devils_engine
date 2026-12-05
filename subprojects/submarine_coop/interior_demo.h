#pragma once

#include <vector>

#include "console.h"

namespace submarine_coop::interior {

enum class trial_phase { helm, accelerating, steady, braking, stopped };

class drive_mock {
public:
  cabin_motion step(const helm& command);
  void start_brake_trial();
  void displace(glm::vec3 metres) { motion_.position += metres; }
  trial_phase phase() const noexcept { return phase_; }

private:
  cabin_motion motion_{.position = glm::vec3(0, -62, 0)};
  trial_phase phase_ = trial_phase::helm;
  uint32_t steady_ticks_ = 0;
};

std::string_view phase_label(trial_phase phase);

// The single local player of a stand: the console turns the pointer into commands and the cabin applies them.
class local_crew {
public:
  explicit local_crew(cabin& room) : room_(&room) {}
  void step(const actor_input&, const cabin_motion& = {});
  void reset(cabin& room);
  const operator_state& hands() const noexcept { return desk_.hands(); }
  const cabin_state& state() const noexcept { return room_->state(); }

private:
  cabin* room_;
  console desk_;
  std::vector<command> commands_;
};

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

class repair_replay {
public:
  actor_input next(const cabin_state&, const operator_state&);

private:
  bool arrived_ = false;
  uint32_t ticks_ = 0;
};

class optic_replay {
public:
  actor_input next(const cabin_state&, const operator_state&);

private:
  size_t waypoint_ = 0;
  uint32_t ticks_ = 0;
};

}
