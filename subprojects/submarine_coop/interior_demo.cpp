#include "interior_demo.h"

#include <algorithm>
#include <array>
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

glm::vec2 course_point(const cabin_state& state, const float heading) {
  const auto target = state.motion.position + 6.0 * glm::dvec3(std::cos(heading), 0, std::sin(heading));
  return sonar_point(sonar_view::plan, target, state.motion, state.ship.sonar.range());
}

actor_input panel_replay::next(const cabin_state& state, const operator_state& hands) {
  const static std::array<glm::vec2, 3> path{{{1.10f, 0}, {1.10f, -.91f}, {2.20f, -.93f}}};
  if (waypoint_ < path.size()) {
    const auto destination = path[waypoint_];
    if (glm::distance(glm::vec2(state.crew.feet.x, state.crew.feet.z), destination) < .085f) ++waypoint_;
    return walk_to(state, destination);
  }
  if (panel_ticks_ == 0 && state.crew.focused == station_id::none) {
    return look_at(state, station_surface(station_id::captain).point(glm::vec2(.5f)), true);
  }
  const auto& thrust = layout::console().thrust;
  ++panel_ticks_;
  if ((panel_ticks_ > 110 && panel_ticks_ < 110 + layout::console().course_hold_ticks) ||
      (panel_ticks_ > 185 && panel_ticks_ < 185 + layout::console().course_hold_ticks)) return {.primary_held = true};
  switch (panel_ticks_) {
    case 16: return point_at(hands, layout::console().sonar_plan.point({.64f, .45f}));
    case 25: return point_at(hands, thrust.point({.875f, .5f}));
    case 110:
    case 185: {
      auto action = point_at(hands, course_point(state, panel_ticks_ == 110 ? -.30f : .32f));
      action.primary_held = true;
      return action;
    }
    case 214: return point_at(hands, layout::console().sonar_profile.point({.3f, .53f}));
    case 245: return point_at(hands, {layout::console().depth_track.centre().x, layout::manual_lift_y(.54f)});
    case 308: return point_at(hands, {layout::console().depth_track.centre().x, layout::manual_lift_y(0)});
    case 420: return point_at(hands, layout::console().reset_thrust.centre());
    default: return {};
  }
}

actor_input optic_replay::next(const cabin_state& state, const operator_state& hands) {
  const static std::array<glm::vec2, 3> path{{{.95f, 0}, {.95f, .82f}, {1.58f, .82f}}};
  if (waypoint_ < path.size()) {
    const auto destination = path[waypoint_];
    if (glm::distance(glm::vec2(state.crew.feet.x, state.crew.feet.z), destination) < .085f) ++waypoint_;
    return walk_to(state, destination);
  }
  if (ticks_ == 0 && state.crew.focused == station_id::none)
    return look_at(state, station_surface(station_id::optics).point(glm::vec2(.5f)), true);
  switch (++ticks_) {
    case 90: return point_at(hands, layout::scope.centre());
    case 125: return point_at(hands, layout::optic_light.centre());
    default:
      if (ticks_ > 145 && ticks_ < 205) return {.turn_delta = .008f, .aim_held = true};
      return {};
  }
}

}
