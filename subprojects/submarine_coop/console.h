#pragma once

#include <optional>
#include <vector>

#include "interior.h"

namespace submarine_coop::interior {

struct sonar_gesture {
  glm::dvec3 target;
  float course;
  uint32_t ticks = 0;
};

enum class slider : uint8_t { none, thrust, vertical };

// One player's hands on the focused screen. This state never leaves the player's client.
struct operator_state {
  glm::vec2 cursor{.5f};
  std::optional<sonar_gesture> plan_press;
  slider dragging = slider::none;
  double depth_drag_origin_y = 0;
};

// Turns one player's pointer into commands for the post in focus. The console knows the screen layout and
// reads the last published state; the simulation receives only commands. A Lua screen script takes over
// this role later.
class console {
public:
  // Call before the cabin step with the state that step starts from.
  void handle(const actor_input&, const cabin_state&, std::vector<command>& out);
  // Call after the cabin step. A new focus or optic view starts with a centred cursor and no gesture.
  void observe(const cabin_state&);
  const operator_state& hands() const noexcept { return hands_; }

private:
  void captain(const actor_input&, const cabin_state&, std::vector<command>& out);
  void drag(const cabin_state&, std::vector<command>& out) const;

  operator_state hands_;
  station_id focused_ = station_id::none;
  bool remote_ = false;
};

}
