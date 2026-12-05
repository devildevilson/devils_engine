#include "interior_demo.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

#include "devils_engine/utils/error.h"

namespace submarine_coop::interior {
namespace {

float approach(const float speed, const float target, const float acceleration) {
  const float limit = acceleration * tick_seconds;
  return speed + std::clamp(target - speed, -limit, limit);
}

}

void drive_mock::start_brake_trial() {
  if (phase_ == trial_phase::helm || phase_ == trial_phase::stopped) {
    steady_ticks_ = 0;
    phase_ = trial_phase::accelerating;
  }
}

cabin_motion drive_mock::step(const helm& command) {
  const cabin_motion before = motion_;
  auto& speed = motion_.forward_speed;
  switch (phase_) {
    case trial_phase::helm: {
      const float target = command.thrust * (command.thrust >= 0 ? 6.0f : 3.0f);
      speed = approach(speed, command.brake ? 0.0f : target, command.brake ? 6.0f : 1.65f);
      break;
    }
    case trial_phase::accelerating:
      speed = approach(speed, 4.0f, 1.65f);
      if (speed == 4.0f) phase_ = trial_phase::steady;
      break;
    case trial_phase::steady:
      if (++steady_ticks_ == 120) phase_ = trial_phase::braking;
      break;
    case trial_phase::braking:
      speed = approach(speed, 0.0f, 24.0f);
      if (speed == 0.0f) phase_ = trial_phase::stopped;
      break;
    case trial_phase::stopped: break;
  }
  const bool manual = phase_ == trial_phase::helm;
  motion_.vertical_speed = approach(motion_.vertical_speed, manual && !command.brake ? command.vertical_thrust * 2.5f : 0,
                                    command.brake ? 6.0f : 1.1f);
  motion_.yaw_rate = approach(motion_.yaw_rate, manual && !command.brake ? command.rudder * .64f : 0, 1.6f);
  if (manual && (!command.powered || command.coast) && !command.brake) {
    const float drag = 1 - coasting_drag * tick_seconds;
    speed = before.forward_speed * drag;
    motion_.vertical_speed = before.vertical_speed * drag;
    if (!command.powered) motion_.yaw_rate = before.yaw_rate * (1 - .85f * tick_seconds);
  }
  motion_.heading = std::remainder(motion_.heading + motion_.yaw_rate * tick_seconds, 2 * std::numbers::pi_v<float>);
  const glm::vec3 forward{std::cos(motion_.heading), 0, std::sin(motion_.heading)};
  const glm::vec3 old_forward{std::cos(before.heading), 0, std::sin(before.heading)};
  const glm::vec3 starboard{-forward.z, 0, forward.x};
  const glm::vec3 velocity = forward * speed + glm::vec3(0, motion_.vertical_speed, 0);
  const glm::vec3 change = velocity - old_forward * before.forward_speed - glm::vec3(0, before.vertical_speed, 0);
  motion_.position += glm::dvec3(velocity * tick_seconds);
  motion_.linear_delta_velocity = {glm::dot(change, forward), change.y, glm::dot(change, starboard)};
  return motion_;
}

std::string_view phase_label(const trial_phase phase) {
  switch (phase) {
    case trial_phase::helm: return "helm";
    case trial_phase::accelerating: return "test: accelerating";
    case trial_phase::steady: return "test: steady";
    case trial_phase::braking: return "test: braking";
    case trial_phase::stopped: return "test: stopped";
  }
  devils_engine::utils::error{}("submarine_coop interior: unknown trial phase {}", int(phase));
}

void local_crew::step(const actor_input& input, const cabin_motion& motion) {
  commands_.clear();
  desk_.handle(input, room_->state(), commands_);
  room_->step(input, commands_, motion);
  desk_.observe(room_->state());
}

void local_crew::reset(cabin& room) {
  room_ = &room;
  desk_ = {};
}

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
  const auto& thrust = layout::thrust;
  ++panel_ticks_;
  if ((panel_ticks_ > 110 && panel_ticks_ < 110 + layout::course_hold_ticks) ||
      (panel_ticks_ > 185 && panel_ticks_ < 185 + layout::course_hold_ticks)) return {.primary_held = true};
  switch (panel_ticks_) {
    case 16: return point_at(hands, layout::sonar_plan.point({.64f, .45f}));
    case 25: return point_at(hands, thrust.point({.875f, .5f}));
    case 110:
    case 185: {
      auto action = point_at(hands, course_point(state, panel_ticks_ == 110 ? -.30f : .32f));
      action.primary_held = true;
      return action;
    }
    case 214: return point_at(hands, layout::sonar_profile.point({.3f, .53f}));
    case 245: return point_at(hands, {layout::depth_track.centre().x, layout::manual_lift_y(.54f)});
    case 308: return point_at(hands, {layout::depth_track.centre().x, layout::manual_lift_y(0)});
    case 420: return point_at(hands, layout::reset_thrust.centre());
    default: return {};
  }
}

actor_input repair_replay::next(const cabin_state& state, const operator_state& hands) {
  const glm::vec2 destination{-2.62f, .92f};
  if (!arrived_) {
    arrived_ = glm::distance(glm::vec2(state.crew.feet.x, state.crew.feet.z), destination) < .085f;
    return walk_to(state, destination);
  }
  if (ticks_ == 0 && state.crew.focused == station_id::none) {
    return look_at(state, station_surface(station_id::breaker).point(glm::vec2(.5f)), true);
  }
  switch (++ticks_) {
    case 65: return point_at(hands, layout::modules[0].centre(), true);
    case 159: return point_at(hands, layout::modules[1].centre(), true);
    case 253: return point_at(hands, layout::modules[2].centre());
    case 307: return point_at(hands, layout::modules[2].centre(), true);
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
