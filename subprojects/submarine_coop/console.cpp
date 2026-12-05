#include "console.h"

#include <algorithm>
#include <cmath>

namespace submarine_coop::interior {
namespace {

void send(std::vector<command>& out, const station_id at, const verb what, const int32_t index = 0,
          const glm::dvec3 value = glm::dvec3(0)) {
  out.push_back({at, what, index, value});
}

void send_value(std::vector<command>& out, const station_id at, const verb what, const double value) {
  send(out, at, what, 0, glm::dvec3(value, 0, 0));
}

float lever(const float value) { return std::abs(value) < .025f ? 0.0f : std::clamp(value, -1.0f, 1.0f); }

template <size_t N>
int hit(const std::array<rect, N>& areas, const glm::vec2 point) {
  for (size_t i = 0; i < N; ++i) {
    if (areas[i].contains(point)) return int(i);
  }
  return -1;
}

}

void console::handle(const actor_input& input, const cabin_state& state, std::vector<command>& out) {
  const auto& crew = state.crew;
  const auto at = crew.focused;
  if (at == station_id::none || input.leave) return;
  auto& cursor = hands_.cursor;
  const bool optic_aim = crew.remote && input.aim_held;
  if (optic_aim) {
    const auto& optics = state.ship.optics;
    const auto target = glm::clamp(optics.aim_target[optics.device()] + glm::vec2(input.turn_delta, input.pitch_delta),
                                   -optic_aim_limit, optic_aim_limit);
    send(out, at, verb::optics_aim, 0, glm::dvec3(target.x, target.y, 0));
  } else {
    cursor = glm::clamp(cursor + input.cursor_delta, glm::vec2(.007f), glm::vec2(.993f));
  }
  if (crew.remote) {
    if (input.optic_back) {
      send(out, at, verb::optics_close);
    } else if (input.primary && !optic_aim) {
      if (layout::optic_light.contains(cursor)) send(out, at, verb::optics_light);
      if (layout::optic_back.contains(cursor)) send(out, at, verb::optics_close);
    }
    return;
  }
  switch (at) {
    case station_id::captain: captain(input, state, out); break;
    case station_id::engineering:
      if (input.primary && layout::engine_switch.contains(cursor)) send(out, at, verb::toggle_power);
      break;
    case station_id::breaker:
      if (input.repair || input.primary) {
        if (const int module = hit(layout::modules, cursor); module >= 0)
          send(out, at, input.repair ? verb::repair : verb::extinguish, module);
      }
      break;
    case station_id::status:
      if (!input.primary) break;
      if (cursor.y < .22f) send(out, at, verb::status_filter);
      if (const int row = hit(layout::status_rows, cursor); row >= 0) send(out, at, verb::status_select, row);
      break;
    case station_id::radio:
      if (!input.primary) break;
      if (const int row = hit(layout::status_rows, cursor); row >= 0) send(out, at, verb::radio_select, row);
      if (cursor.y > .86f) send(out, at, verb::radio_send);
      break;
    case station_id::locker:
      if (!input.primary) break;
      if (const int row = hit(layout::status_rows, cursor); row >= 0 && row < 2) send(out, at, verb::locker_select, row);
      if (layout::take.contains(cursor)) send(out, at, verb::locker_take);
      if (layout::return_item.contains(cursor)) send(out, at, verb::locker_put);
      break;
    case station_id::optics:
      if (!input.primary) break;
      if (layout::scope.contains(cursor)) send(out, at, verb::optics_open, 0);
      else if (layout::turret.contains(cursor)) send(out, at, verb::optics_open, 1);
      break;
    default: break;
  }
}

void console::captain(const actor_input& input, const cabin_state& state, std::vector<command>& out) {
  constexpr auto at = station_id::captain;
  const auto& helm = state.ship.helm;
  const auto& sonar = state.ship.sonar;
  const auto& motion = state.motion;
  const bool powered = state.ship.power.engines;
  const float range = sonar.range();
  const auto cursor = hands_.cursor;
  auto& press = hands_.plan_press;
  if (input.primary) {
    press.reset();
    hands_.dragging = slider::none;
    if (layout::reset_thrust.contains(cursor)) {
      send(out, at, verb::heave_to);
    } else if (layout::auto_switch.contains(cursor)) {
      send(out, at, verb::toggle_auto);
    } else if (powered && layout::depth_control.contains(cursor)) {
      hands_.dragging = slider::vertical;
      hands_.depth_drag_origin_y = motion.position.y;
    } else if (powered && !helm.automatic() && layout::thrust.contains(cursor)) {
      hands_.dragging = slider::thrust;
    }
    drag(state, out);

    if (layout::sonar_switch.contains(cursor)) {
      send(out, at, verb::toggle_sonar);
    } else if (layout::forward_scope.contains(cursor)) {
      send(out, at, verb::optics_open, 0);
    } else if (sonar_opening(sonar_view::plan).contains(cursor)) {
      press = sonar_gesture{sonar_position(sonar_view::plan, cursor, motion, range), sonar_course(cursor, motion, range)};
    } else if (sonar_opening(sonar_view::profile).contains(cursor)) {
      send_value(out, at, verb::mark_depth, sonar_position(sonar_view::profile, cursor, motion, range).y);
    } else if (layout::radio_target.contains(cursor) && state.ship.radio.mark) {
      send(out, at, verb::take_radio_mark);
    } else if (layout::cruise.contains(cursor) && helm.automatic() && powered) {
      send(out, at, verb::cruise);
    } else if (const int scale = hit(layout::range_buttons, cursor); scale >= 0) {
      send(out, at, verb::sonar_scale, scale);
    }
    if (layout::port_mark.contains(cursor)) send(out, at, verb::dock_port);
    if (layout::dock.contains(cursor)) send(out, at, verb::dock_toggle);
  } else if (hands_.dragging != slider::none) {
    drag(state, out);
  }
  if (press) {
    if (!sonar_opening(sonar_view::plan).contains(cursor)) {
      press.reset();
    } else if (input.primary_held) {
      ++press->ticks;
    } else {
      if (press->ticks < layout::course_hold_ticks) send(out, at, verb::mark_plan, 0, press->target);
      else send_value(out, at, verb::set_course, press->course);
      press.reset();
    }
  }
  if (!input.primary_held) hands_.dragging = slider::none;
}

// A lever sends its setpoint only when the value changes.
void console::drag(const cabin_state& state, std::vector<command>& out) const {
  constexpr auto at = station_id::captain;
  const auto& helm = state.ship.helm;
  const auto cursor = hands_.cursor;
  if (hands_.dragging == slider::thrust) {
    const float thrust = lever(2 * layout::thrust.local(cursor).x - 1);
    if (thrust != helm.thrust) send_value(out, at, verb::set_thrust, thrust);
  }
  if (hands_.dragging != slider::vertical) return;
  const auto track = layout::depth_track;
  const float y = std::clamp(cursor.y, track.y, track.y + track.h);
  if (helm.automatic()) {
    // The depth reference of the gesture start keeps the target still while the boat moves.
    const double depth = hands_.depth_drag_origin_y + sonar_height_offset(y, state.ship.sonar.range());
    if (depth != helm.target_position.y) send_value(out, at, verb::set_depth, depth);
  } else {
    const float neutral = layout::manual_lift_y(0);
    const float span = y < neutral ? neutral - track.y : track.y + track.h - neutral;
    const float vertical = lever((neutral - y) / span);
    if (vertical != helm.vertical) send_value(out, at, verb::set_vertical, vertical);
  }
}

void console::observe(const cabin_state& state) {
  if (state.crew.focused == focused_ && state.crew.remote == remote_) return;
  focused_ = state.crew.focused;
  remote_ = state.crew.remote;
  hands_ = {};
}

}
