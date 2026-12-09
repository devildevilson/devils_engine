#include "ship.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

#include <glm/geometric.hpp>

namespace submarine_coop::interior {
namespace {

constexpr float pi = std::numbers::pi_v<float>;

const std::array contacts{
  preview_contact{"DOCK", {17, -64, -11}}, preview_contact{"BEACON", {22, -57, 10}},
  preview_contact{"ECHO", {-13, -70, 18}}
};

float turn_command(const float course, const cabin_motion& motion) {
  const float difference = std::remainder(course - motion.heading, 2 * pi);
  return std::clamp(2.4f * difference - .72f * motion.yaw_rate, -1.0f, 1.0f);
}

bool finite(const glm::dvec3 value) {
  return std::isfinite(value.x) && std::isfinite(value.y) && std::isfinite(value.z);
}

bool lever(const double value) { return std::isfinite(value) && std::abs(value) <= 1; }


// While a crew member looks through an optic, the screen of the post only operates that optic.
bool remote_verb(const verb what) {
  return what == verb::set_optics_light || what == verb::optics_aim || what == verb::optics_close;
}

void mark_plan(sonar_system& sonar, const glm::dvec3 position, const cabin_motion& motion) {
  sonar.mark = navigation_mark{position, "POINT"};
  if (!sonar.target_y) sonar.target_y = position.y;
  if (!motion.preview_contacts) return;
  float nearest = sonar.range() * .035f;
  for (const auto& contact : contacts) {
    const float distance = float(std::hypot(contact.position.x - position.x, contact.position.z - position.z));
    if (distance >= nearest) continue;
    sonar.mark = navigation_mark{contact.position, std::string(contact.name)};
    nearest = distance;
  }
}

command_result begin_work(const ship_view ship, const crew_view crew, const int32_t module, const work_kind kind) {
  if (crew.work.kind != work_kind::none || module < 0 || size_t(module) >= ship.breaker.condition.size())
    return command_result::refused;
  const auto current = ship.breaker.condition[size_t(module)];
  if (current == fault::fixed || (kind == work_kind::extinguish) != (current == fault::burning))
    return command_result::refused;
  crew.work = {kind, module, 0};
  return command_result::applied;
}

float approach(const float value, const float target, const float step) {
  return value + std::clamp(target - value, -step, step);
}

}

namespace {
constexpr std::array<std::pair<station_id, std::string_view>, 9> station_names{{
  {station_id::captain, "captain"}, {station_id::breaker, "breaker"}, {station_id::status, "status"},
  {station_id::rail, "rail"}, {station_id::radio, "radio"}, {station_id::locker, "locker"},
  {station_id::optics, "optics"}, {station_id::engineering, "engineering"}, {station_id::airlock, "airlock"}}};

using enum verb_argument;
// Index ranges of the verbs: the sizes of the equipment they address.
constexpr auto breaker_modules = uint32_t(std::tuple_size_v<decltype(breaker_box::condition)>);
constexpr auto locker_slots = uint32_t(std::tuple_size_v<decltype(locker_system::stock)>);
constexpr auto optic_devices = uint32_t(std::tuple_size_v<decltype(optics_system::light)>);
static_assert(std::tuple_size_v<decltype(crew_state::pockets)> == locker_slots);
static_assert(std::tuple_size_v<decltype(optics_system::aim)> == optic_devices);
// Indexed by verb. Index ranges follow the equipment of ship_state; apply checks them again.
const std::array<verb_schema, size_t(last_verb) + 1> verbs{{
  {"heave_to"}, {"set_auto", flag}, {"set_thrust", number, 0, 1}, {"set_vertical", number, 0, 1},
  {"set_depth", number}, {"set_course", number}, {"cruise"},
  {"set_sonar", flag}, {"sonar_scale", index, uint32_t(sonar_ranges.size())}, {"mark_plan", point, 3},
  {"mark_depth", number}, {"take_radio_mark"},
  {"set_engines", flag},
  {"repair", index, breaker_modules}, {"extinguish", index, breaker_modules},
  {"set_status_filter", flag}, {"status_select", index, breaker_modules},
  {"radio_select", index, uint32_t(contacts.size())}, {"radio_send"},
  {"locker_select", index, locker_slots}, {"locker_take"}, {"locker_put"},
  {"optics_open", index, optic_devices}, {"set_optics_light", flag}, {"optics_aim", point, 2}, {"optics_close"},
  {"dock_port"}, {"set_berth", flag},
  {"wear_suit", index, max_suits}, {"take_off_suit"},
}};
}

std::string_view station_name(const station_id id) {
  for (const auto& [station, name] : station_names) {
    if (station == id) return name;
  }
  return "none";
}

std::optional<station_id> station_by_name(const std::string_view name) {
  for (const auto& [station, key] : station_names) {
    if (key == name) return station;
  }
  return std::nullopt;
}

const verb_schema& schema_of(const verb what) { return verbs.at(size_t(what)); }

std::optional<verb> verb_by_name(const std::string_view name) {
  for (size_t i = 0; i < verbs.size(); ++i) {
    if (verbs[i].name == name) return verb(i);
  }
  return std::nullopt;
}

bool allowed(const station_id at, const verb what) {
  switch (what) {
    case verb::heave_to: case verb::set_auto: case verb::set_thrust: case verb::set_vertical: case verb::set_depth:
    case verb::set_course: case verb::cruise: case verb::set_sonar: case verb::sonar_scale: case verb::mark_plan:
    case verb::mark_depth: case verb::take_radio_mark: case verb::dock_port: case verb::set_berth:
      return at == station_id::captain;
    case verb::set_engines: return at == station_id::engineering;
    case verb::repair: case verb::extinguish: return at == station_id::breaker;
    case verb::set_status_filter: case verb::status_select: return at == station_id::status;
    case verb::radio_select: case verb::radio_send: return at == station_id::radio;
    case verb::locker_select: case verb::locker_take: case verb::locker_put: case verb::wear_suit:
    case verb::take_off_suit:
      return at == station_id::locker;
    case verb::optics_open: case verb::set_optics_light: case verb::optics_aim: case verb::optics_close:
      return at == station_id::optics || at == station_id::captain;
  }
  return false;
}


std::span<const preview_contact> preview_contacts() { return contacts; }

glm::vec3 cabin_motion::frame_delta(const glm::vec3 point, const glm::vec3 relative_velocity) const {
  const auto arm = point - hull_centre;
  const auto centrifugal = glm::cross(angular_velocity, glm::cross(angular_velocity, arm));
  const auto coriolis = 2.0f * glm::cross(angular_velocity, relative_velocity);
  return linear_delta_velocity + glm::cross(angular_delta_velocity, arm) +
         (centrifugal + coriolis) * tick_seconds;
}

std::optional<glm::dvec3> sonar_system::destination() const {
  if (!mark || !target_y) return std::nullopt;
  return glm::dvec3(mark->position.x, *target_y, mark->position.z);
}

void heave_to(helm_system& helm, const cabin_motion& motion) {
  helm.mode = helm_mode::manual;
  helm.target_position = motion.position;
  helm.course = motion.heading;
  helm.thrust = helm.vertical = 0;
}

void set_auto(helm_system& helm, const cabin_motion& motion, const bool engage) {
  if (engage == helm.automatic()) return;
  heave_to(helm, motion);
  if (engage) helm.mode = helm_mode::holding;
}

void cruise_to(helm_system& helm, const glm::dvec3 destination, const cabin_motion& motion) {
  helm.target_position = destination;
  helm.thrust = helm.vertical = 0;
  helm.course = motion.heading;
  helm.mode = helm_mode::cruising;
}

float ordered_course(const helm_system& helm, const cabin_motion& motion) {
  const auto delta = glm::vec3(helm.target_position - motion.position);
  if (!helm.automatic() || std::hypot(delta.x, delta.z) <= .08f) return helm.course;
  const float bearing = std::atan2(delta.z, delta.x);
  return std::abs(std::remainder(bearing - motion.heading, 2 * pi)) > pi / 2 ? bearing + pi : bearing;
}

helm steer(const helm_system& helm, const power_system& power, const cabin_motion& motion) {
  if (!power.driving()) return {.powered = false};
  const float rudder = turn_command(ordered_course(helm, motion), motion);
  if (!helm.automatic())
    return {.thrust = helm.thrust, .rudder = rudder, .vertical_thrust = helm.vertical,
            .coast = helm.thrust == 0 && helm.vertical == 0};

  const auto displacement = glm::vec3(helm.target_position - motion.position);
  const float horizontal = std::hypot(displacement.x, displacement.z);
  const float limit = helm.mode == helm_mode::holding ? .8f : 1.8f;
  const float target_speed = horizontal > .08f ? std::min(limit, .8f * horizontal) *
    std::cos(std::atan2(displacement.z, displacement.x) - motion.heading) : 0.0f;
  const float position_thrust = std::clamp((target_speed - .25f * motion.forward_speed) *
                                          (target_speed >= 0 ? 1.0f / 6 : 1.0f / 3), -.30f, .30f);
  const float depth_thrust = std::clamp(.42f * displacement.y - .52f * motion.vertical_speed, -.40f, .40f);
  return {position_thrust, rudder, depth_thrust};
}

void arrive(helm_system& helm, const cabin_motion& motion) {
  if (helm.mode == helm_mode::cruising && glm::distance(motion.position, helm.target_position) < .19f &&
      std::abs(motion.forward_speed) < .17f && std::abs(motion.vertical_speed) < .12f) {
    helm.course = motion.heading;
    helm.mode = helm_mode::holding;
  }
}

command_result apply(const ship_view ship, const crew_view crew, const command& order, const cabin_motion& motion) {
  if (order.station != crew.focused || !allowed(order.station, order.what) || crew.remote != remote_verb(order.what))
    return command_result::refused;
  auto& helm = ship.helm;
  const auto value = order.value;
  const auto index = order.index;
  const bool on = index != 0;
  if (schema_of(order.what).argument == verb_argument::flag && index != 0 && index != 1) return command_result::refused;
  constexpr auto applied = command_result::applied;
  constexpr auto refused = command_result::refused;
  switch (order.what) {
    case verb::heave_to: heave_to(helm, motion); return applied;
    case verb::set_auto: set_auto(helm, motion, on); return applied;
    case verb::set_thrust:
      if (!ship.power.driving() || helm.automatic() || !lever(value.x)) return refused;
      helm.thrust = float(value.x);
      return applied;
    case verb::set_vertical:
      if (!ship.power.driving() || helm.automatic() || !lever(value.x)) return refused;
      helm.vertical = float(value.x);
      return applied;
    case verb::set_depth:
      if (!ship.power.driving() || !helm.automatic() || !std::isfinite(value.x)) return refused;
      helm.target_position.y = value.x;
      return applied;
    case verb::set_course:
      if (!std::isfinite(value.x)) return refused;
      // Wrapped in double: a finite course past the float range would turn into inf and NaN in the rudder.
      helm.course = float(std::remainder(value.x, 2 * std::numbers::pi));
      if (helm.mode == helm_mode::cruising) {
        helm.mode = helm_mode::holding;
        helm.target_position = motion.position;
      }
      return applied;
    case verb::cruise: {
      const auto destination = ship.sonar.destination();
      if (!helm.automatic() || !ship.power.driving() || !destination) return refused;
      cruise_to(helm, *destination, motion);
      return applied;
    }
    case verb::set_sonar: ship.sonar.active = on; return applied;
    case verb::sonar_scale:
      if (index < 0 || size_t(index) >= sonar_ranges.size()) return refused;
      ship.sonar.scale = size_t(index);
      return applied;
    case verb::mark_plan:
      if (!finite(value)) return refused;
      mark_plan(ship.sonar, value, motion);
      return applied;
    case verb::mark_depth:
      if (!std::isfinite(value.x)) return refused;
      ship.sonar.target_y = value.x;
      return applied;
    case verb::take_radio_mark:
      if (!ship.radio.mark) return refused;
      ship.sonar.mark = ship.radio.mark;
      ship.sonar.target_y = ship.radio.mark->position.y;
      return applied;
    case verb::set_engines:
      if (ship.power.driving() && !on) heave_to(helm, motion);
      ship.power.engines = on;
      return applied;
    case verb::repair: return begin_work(ship, crew, index, work_kind::repair);
    case verb::extinguish: return begin_work(ship, crew, index, work_kind::extinguish);
    case verb::set_status_filter: ship.status.faults_only = on; return applied;
    case verb::status_select:
      if (index < 0 || size_t(index) >= ship.breaker.condition.size() ||
          (ship.status.faults_only && ship.breaker.condition[size_t(index)] == fault::fixed)) return refused;
      ship.status.module = index;
      return applied;
    case verb::radio_select:
      if (!motion.preview_contacts || index < 0 || size_t(index) >= contacts.size()) return refused;
      ship.radio.selected = size_t(index);
      return applied;
    case verb::radio_send: {
      if (!motion.preview_contacts) return refused;
      const auto& contact = contacts[ship.radio.selected];
      ship.radio.mark = navigation_mark{contact.position, std::string(contact.name)};
      return applied;
    }
    case verb::locker_select:
      if (index < 0 || size_t(index) >= ship.locker.stock.size()) return refused;
      ship.locker.slot = size_t(index);
      return applied;
    case verb::locker_take: {
      auto& stock = ship.locker.stock[ship.locker.slot];
      if (stock == 0) return refused;
      --stock;
      ++crew.pockets[ship.locker.slot];
      return applied;
    }
    case verb::locker_put: {
      auto& carried = crew.pockets[ship.locker.slot];
      if (carried == 0) return refused;
      --carried;
      ++ship.locker.stock[ship.locker.slot];
      return applied;
    }
    case verb::optics_open:
      // The captain's console reaches only the bow periscope.
      if (!ship.power.reactor || index < 0 || index > 1 || (order.station == station_id::captain && index != 0))
        return refused;
      ship.optics.periscope = index == 0;
      crew.remote = true;
      return applied;
    case verb::set_optics_light:
      if (on && !ship.power.reactor) return refused;
      ship.optics.light[ship.optics.device()] = on;
      return applied;
    case verb::optics_aim:
      if (!finite(value)) return refused;
      ship.optics.aim_target[ship.optics.device()] =
        glm::clamp(glm::vec2(value), -optic_aim_limit, optic_aim_limit);
      return applied;
    case verb::optics_close: crew.remote = false; return applied;
    case verb::dock_port: case verb::set_berth: return command_result::outside;
    case verb::wear_suit:
      if (index < 0 || uint32_t(index) >= crew.suits) return refused;
      crew.suit = uint8_t(index);
      return applied;
    case verb::take_off_suit:
      if (!crew.suit) return refused;
      crew.suit.reset();
      return applied;
  }
  return refused;
}

void switch_reactor(const ship_view ship, const bool on, const cabin_motion& motion) {
  if (ship.power.reactor == on) return;
  if (!on) {
    if (ship.power.driving()) heave_to(ship.helm, motion);
    ship.optics.light = {};
  }
  ship.power.reactor = on;
}

void advance(const ship_view ship) {
  auto& optics = ship.optics;
  for (size_t i = 0; i < optics.aim.size(); ++i) {
    optics.aim[i].x = approach(optics.aim[i].x, optics.aim_target[i].x, optic_turn_per_tick);
    optics.aim[i].y = approach(optics.aim[i].y, optics.aim_target[i].y, optic_turn_per_tick);
  }
}

void advance_work(const ship_view ship, const crew_view crew) {
  auto& work = crew.work;
  if (work.kind == work_kind::none) return;
  if (++work.age < (work.kind == work_kind::repair ? repair_ticks : extinguish_ticks)) return;
  ship.breaker.condition[size_t(work.module)] = work.kind == work_kind::repair ? fault::fixed : fault::burnt;
  cancel_work(crew.work);
}

void cancel_work(crew_work& work) { work = {}; }

}
