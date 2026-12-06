#include "captain_screen.h"

#include <algorithm>
#include <cmath>

#include "interior_station.h"

namespace submarine_coop::interior {
namespace {

constexpr auto at = station_id::captain;

void send(std::vector<command>& out, const verb what, const int32_t index = 0, const glm::dvec3 value = glm::dvec3(0)) {
  out.push_back({at, what, index, value});
}

void send_value(std::vector<command>& out, const verb what, const double value) {
  send(out, what, 0, glm::dvec3(value, 0, 0));
}

float lever(const float value) { return std::abs(value) < .025f ? 0.0f : std::clamp(value, -1.0f, 1.0f); }

template <size_t N>
int hit(const std::array<rect, N>& areas, const glm::vec2 point) {
  for (size_t i = 0; i < N; ++i) {
    if (areas[i].contains(point)) return int(i);
  }
  return -1;
}

// A lever sends its setpoint only when the value changes.
void drag(const glm::vec2 cursor, const cabin_state& state, const captain_operator& hands, std::vector<command>& out) {
  const auto& panel = layout::console();
  const auto& helm = state.ship.helm;
  if (hands.dragging == slider::thrust) {
    const float thrust = lever(2 * panel.thrust.local(cursor).x - 1);
    if (thrust != helm.thrust) send_value(out, verb::set_thrust, thrust);
  }
  if (hands.dragging != slider::vertical) return;
  const auto track = panel.depth_track;
  const float y = std::clamp(cursor.y, track.y, track.y + track.h);
  if (helm.automatic()) {
    // The depth reference of the gesture start keeps the target still while the boat moves.
    const double depth = hands.depth_drag_origin_y + sonar_height_offset(y, state.ship.sonar.range());
    if (depth != helm.target_position.y) send_value(out, verb::set_depth, depth);
  } else {
    const float neutral = layout::manual_lift_y(0);
    const float span = y < neutral ? neutral - track.y : track.y + track.h - neutral;
    const float vertical = lever((neutral - y) / span);
    if (vertical != helm.vertical) send_value(out, verb::set_vertical, vertical);
  }
}

}

void captain_input(const screen_event& event, const cabin_state& state, captain_operator& hands,
                   std::vector<command>& out) {
  const auto& panel = layout::console();
  const auto& helm = state.ship.helm;
  const auto& sonar = state.ship.sonar;
  const auto& motion = state.motion;
  const bool powered = state.ship.power.engines;
  const float range = sonar.range();
  const auto cursor = event.cursor;
  auto& press = hands.plan_press;
  if (event.primary) {
    press.reset();
    hands.dragging = slider::none;
    if (panel.reset_thrust.contains(cursor)) {
      send(out, verb::heave_to);
    } else if (panel.auto_switch.contains(cursor)) {
      send(out, verb::toggle_auto);
    } else if (powered && panel.depth_control.contains(cursor)) {
      hands.dragging = slider::vertical;
      hands.depth_drag_origin_y = motion.position.y;
    } else if (powered && !helm.automatic() && panel.thrust.contains(cursor)) {
      hands.dragging = slider::thrust;
    }
    drag(cursor, state, hands, out);

    if (panel.sonar_switch.contains(cursor)) {
      send(out, verb::toggle_sonar);
    } else if (panel.forward_scope.contains(cursor)) {
      send(out, verb::optics_open, 0);
    } else if (sonar_opening(sonar_view::plan).contains(cursor)) {
      press = sonar_gesture{sonar_position(sonar_view::plan, cursor, motion, range), sonar_course(cursor, motion, range)};
    } else if (sonar_opening(sonar_view::profile).contains(cursor)) {
      send_value(out, verb::mark_depth, sonar_position(sonar_view::profile, cursor, motion, range).y);
    } else if (panel.radio_target.contains(cursor) && state.ship.radio.mark) {
      send(out, verb::take_radio_mark);
    } else if (panel.cruise.contains(cursor) && helm.automatic() && powered) {
      send(out, verb::cruise);
    } else if (const int scale = hit(panel.range_buttons, cursor); scale >= 0) {
      send(out, verb::sonar_scale, scale);
    }
    if (panel.port_mark.contains(cursor)) send(out, verb::dock_port);
    if (panel.dock.contains(cursor)) send(out, verb::dock_toggle);
  } else if (hands.dragging != slider::none) {
    drag(cursor, state, hands, out);
  }
  if (press) {
    if (!sonar_opening(sonar_view::plan).contains(cursor)) {
      press.reset();
    } else if (event.primary_held) {
      ++press->ticks;
    } else {
      if (press->ticks < panel.course_hold_ticks) send(out, verb::mark_plan, 0, press->target);
      else send_value(out, verb::set_course, press->course);
      press.reset();
    }
  }
  if (!event.primary_held) hands.dragging = slider::none;
}

std::optional<float> captain_preview(const glm::vec2 cursor, const cabin_state& state, const captain_operator& hands) {
  if (!sonar_opening(sonar_view::plan).contains(cursor)) return std::nullopt;
  return hands.plan_press ? hands.plan_press->course : sonar_course(cursor, state.motion, state.ship.sonar.range());
}

bool captain_course_ready(const captain_operator& hands) {
  return hands.plan_press && hands.plan_press->ticks >= layout::console().course_hold_ticks;
}

}
