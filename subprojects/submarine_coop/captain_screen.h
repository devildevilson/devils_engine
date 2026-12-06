#pragma once

#include <cstdint>
#include <optional>
#include <vector>

#include "interior.h"
#include "screen_scripts.h"

namespace submarine_coop::interior {

// A press on the sonar plan: a short press marks the target, a held one sets the course.
struct sonar_gesture {
  glm::dvec3 target;
  float course;
  uint32_t ticks = 0;
};

enum class slider : uint8_t { none, thrust, vertical };

// The captain's gesture in progress. It is the operator table of the captain's screen: created on focus,
// dropped on leaving, never sent anywhere. The cursor belongs to the host.
struct captain_operator {
  std::optional<sonar_gesture> plan_press;
  slider dragging = slider::none;
  double depth_drag_origin_y = 0;
};

// The captain's console in the shape of a screen script's input(event, view, operator, cmd): one tick of the
// focused player's hands becomes commands of the captain's post. It reads only the event, the published state
// and its operator.
void captain_input(const screen_event&, const cabin_state&, captain_operator&, std::vector<command>& out);

// What the operator's screen shows of the gesture. The preview is the course of the press in progress or the
// course under the cursor; there is none while the cursor is off the plan. The course is ready once the press has
// been held long enough for release to set it.
std::optional<float> captain_preview(glm::vec2 cursor, const cabin_state&, const captain_operator&);
bool captain_course_ready(const captain_operator&);

}
