#include "voyage.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

#include "interior_demo.h"
#include "runtime.h"

namespace submarine_coop {
namespace {
constexpr float cargo_friction = .32f;

glm::dvec3 point(const devils_engine::originator::const_field_accessor& field, const size_t row) {
  return {field.get(row, 0), field.get(row, 1), field.get(row, 2)};
}
}

std::optional<outpost_dock> local_outpost(gn09_next::runtime& world, const uint64_t seed) {
  const std::array sectors{glm::ivec2(0, 0), glm::ivec2(1, 0), glm::ivec2(-1, 0), glm::ivec2(0, 1), glm::ivec2(0, -1),
                           glm::ivec2(1, 1), glm::ivec2(1, -1), glm::ivec2(-1, 1), glm::ivec2(-1, -1)};
  for (const auto sector : sectors) {
    const auto station = world.chain().get("outpost", seed, gn09_next::key(sector.x, sector.y));
    if (station->field("station_meta", "pose").get(0) != 0) continue;
    const double c = station->field("station_meta", "yaw_c").get(0);
    const double s = station->field("station_meta", "yaw_s").get(0);
    const glm::dvec3 forward{c, 0, s}, normal{-s, 0, c};
    auto seam = point(station->field("station_meta", "hatch"), 0);
    const auto centre = point(station->field("station_rooms", "centre"), 0);
    const auto half = point(station->field("station_rooms", "half"), 0);
    // The GN09 shell centres a half-metre slab on the room boundary.
    seam.y = centre.y - half.y + .25;
    const auto& air = interior::airlock_geometry();
    const auto mate = seam - forward * double(air.x) - normal * double(air.seam) - glm::dvec3(cabin_origin);
    outpost_dock result{{{{}, mate}, heading_of(forward)}, mate - normal * .9,
                        point(station->field("station_meta", "beacon"), 0)};
    chunks::rebase(result.mate.position, chunk_span);
    return result;
  }
  return std::nullopt;
}

launch_site dock_approach(const outpost_dock& dock) {
  const auto forward = heading_direction(double(dock.mate.heading));
  launch_site result{{{}, dock.approach - forward * .8}, dock.mate.heading - .20f};
  chunks::rebase(result.position, chunk_span);
  return result;
}

interior::cabin_motion cabin_sample(const hull_state& before, const hull_state& after) {
  const auto to_cabin = glm::conjugate(after.rotation);
  const auto velocity = to_cabin * after.linear_velocity;
  const auto forward = after.rotation * glm::vec3(1, 0, 0);
  return {
    .forward_speed = velocity.x,
    .linear_delta_velocity = to_cabin * (after.linear_velocity - before.linear_velocity),
    .position = chunks::absolute_position(after.position, chunk_span),
    .vertical_speed = after.linear_velocity.y,
    .heading = heading_of(forward),
    .yaw_rate = heading_rate(after.angular_velocity),
    .angular_velocity = to_cabin * after.angular_velocity,
    .angular_delta_velocity = to_cabin * (after.angular_velocity - before.angular_velocity),
    .hull_centre = -cabin_origin,
    .preview_contacts = false
  };
}

voyage::voyage(const devils_engine::kinesis::runtime& physics, gn09_next::runtime& world, const interior::cabin_sources& sources, const uint64_t seed,
               const launch_site& start, const chunks::chunk_window window, std::optional<outpost_dock> dock)
    : boat_entity(ecs.gen_entityid()), boat(physics, world, seed, start, window),
      room(physics, ecs, boat_entity, cabin_sample(boat.hull(), boat.hull()), cargo_friction),
      desk(sources.scripted()),
      beacon_(dock ? dock->beacon : chunks::absolute_position(start.position, chunk_span) + glm::dvec3(6, 3, 8)),
      dock_(std::move(dock)) {}

glm::dvec3 voyage::to_world(const glm::vec3 point) const {
  const auto& hull = boat.hull();
  return chunks::absolute_position(hull.position, chunk_span) + glm::dvec3(hull.rotation * (point + cabin_origin));
}

glm::vec3 voyage::to_cabin(const glm::dvec3 point) const {
  const auto& hull = boat.hull();
  return glm::conjugate(hull.rotation) * glm::vec3(point - chunks::absolute_position(hull.position, chunk_span)) - cabin_origin;
}

void voyage::tick(const interior::actor_input& input) {
  using namespace interior;
  const auto before = boat.hull();
  const bool latched_before = boat.berthed();
  boat.tick(room.state().command());
  const auto motion = cabin_sample(before, boat.hull());
  if (!latched_before && boat.berthed()) {
    const auto& air = airlock_geometry();
    const std::array fixtures{air.approach_floor, air.station_floor, air.flange[0], air.flange[1], air.flange[2],
                              air.flange[3], air.station_frame[0], air.station_frame[1], air.station_frame[2]};
    boat.install_berth_fixtures(fixtures, cabin_origin);
  }
  if (boat.walker()) {
    room.step({}, {}, motion);
    boat.walk_outpost(input.forward, input.right, input.turn_delta, input.pitch_delta);
    const auto& walk = *boat.walker();
    const auto feet = to_cabin(chunks::absolute_position(walk.feet, chunk_span));
    const auto& air = airlock_geometry();
    if (feet.z <= air.seam - air.transfer && std::abs(feet.x - air.x) < air.half_width && feet.z > air.seam - .72f &&
        std::abs(feet.y) < .20f) {
      room.board_actor({feet, glm::conjugate(boat.hull().rotation) * walk.velocity, walk.heading - dock_->mate.heading, walk.pitch});
      boat.leave_outpost();
      desk.observe(room.state());
    }
  } else {
    step_cabin(input, motion);
  }
  // The boat's equipment keeps working whether or not anyone is aboard.
  if (boat.stats().launched)
    sonar.step(room.state(), [this](const glm::vec3 ray) { return boat.echo(ray); }, beacon_);
}

void voyage::step_cabin(const interior::actor_input& input, const interior::cabin_motion& motion) {
  using namespace interior;
  room.update_hatch(boat.berthed() && !release_pending_);
  commands_.clear();
  desk.handle(input, room.state(), commands_);
  desk.take_panel_commands(commands_);
  room.step(input, commands_, motion);
  desk.observe(room.state());
  if (!dock_) return;
  const auto& state = room.state();
  const bool ready = boat.can_berth(dock_->mate);
  for (const auto& order : room.outside()) {
    if (order.what == verb::dock_port) room.mark_port(dock_->approach);
    if (order.what != verb::set_berth) continue;
    if (order.index == 0 && boat.berthed()) release_pending_ = true;
    else if (order.index == 1 && !boat.berthed() && ready && boat.begin_berth(dock_->mate)) room.secure_helm();
  }
  const auto& airlock_state = state.ship.airlock;
  if (release_pending_ && airlock_state.hatch_opening == 0 && boat.release_berth()) {
    release_pending_ = false;
    room.secure_helm();
  }
  const auto distance = glm::distance(motion.position, chunks::absolute_position(dock_->mate.position, chunk_span));
  const float heading_error = std::remainder(motion.heading - dock_->mate.heading, 2 * std::numbers::pi_v<float>);
  const auto status = boat.berthed() ? dock_status::berthed : boat.capturing() ? dock_status::capturing :
                      ready ? dock_status::ready : distance > berth_range ? dock_status::far :
                      std::abs(heading_error) > berth_yaw_range ? dock_status::align : dock_status::slow_down;
  room.show_dock({distance, status});
  const auto& feet = state.crew.feet;
  const auto& air = airlock_geometry();
  if (airlock_state.hatch_opening == 1 && feet.z >= air.seam + air.transfer && std::abs(feet.y) < .12f &&
      std::abs(feet.x - air.x) < air.half_width) {
    const auto actor = room.actor();
    chunks::local_frame world_feet{{}, to_world(actor.feet)};
    chunks::rebase(world_feet, chunk_span);
    if (boat.enter_outpost({world_feet, actor.heading + dock_->mate.heading, actor.pitch, boat.hull().rotation * actor.velocity})) {
      room.leave_actor();
      desk.observe(room.state());
    }
  }
}

interior::actor_input voyage_replay::next(const voyage& trip) {
  using namespace interior;
  const auto& state = trip.room.state();
  const auto& hands = trip.desk.hands();
  const auto tick = trip.boat.hull().tick;
  const auto preview_course = layout::console().sonar_plan.point({.77f, .38f});
  static const std::array<glm::vec2, 3> path{{{1.10f, 0}, {1.10f, -.91f}, {2.20f, -.93f}}};
  if (waypoint_ < path.size()) {
    const auto destination = path[waypoint_];
    if (glm::distance(glm::vec2(state.crew.feet.x, state.crew.feet.z), destination) < .085f) ++waypoint_;
    return walk_to(state, destination);
  }
  if (cut_tick_ != 0) {
    if (tick == cut_tick_ + 45) return point_at(hands, layout::console().sonar_plan.point({.61f, .43f}));
    if (tick == cut_tick_ + 48) return point_at(hands, layout::console().sonar_profile.point({.53f, .56f}));
    if (tick == cut_tick_ + 90 || tick == cut_tick_ + 235) return point_at(hands, layout::console().sonar_switch.centre());
    if (tick == cut_tick_ + 330) return point_at(hands, layout::console().forward_scope.centre());
    if (tick == cut_tick_ + 360) return point_at(hands, layout::optic_light.centre());
    if (tick == cut_tick_ + 525) return {.optic_back = true};
    if (tick == cut_tick_ + 545) return point_at(hands, layout::console().auto_switch.centre());
    if (tick == cut_tick_ + 548) return point_at(hands, layout::console().cruise.centre());
    if (tick == cut_tick_ + 550) return point_at(hands, layout::console().sonar_plan.point({.29f, .42f}));
    if (tick == cut_tick_ + 552) return point_at(hands, layout::console().sonar_profile.point({.45f, .38f}));
    if (tick == cut_tick_ + 52 || tick == cut_tick_ + 98 || tick == cut_tick_ + 243 || tick == cut_tick_ + 555)
      return {.cursor_delta = preview_course - hands.cursor};
    return {};
  }
  if (!trip.boat.stats().launched) return {};
  if (state.crew.focused == station_id::none) {
    return look_at(state, station_surface(station_id::captain).point(glm::vec2(.5f)), true);
  }
  if (start_tick_ == 0) {
    start_tick_ = tick;
    start_position_ = state.motion.position;
    const auto throttle = glm::vec2(layout::console().thrust.x + layout::console().thrust.w * .997f, layout::console().thrust.centre().y);
    return point_at(hands, throttle);
  }
  if (tick == start_tick_ + 1) return {.cursor_delta = preview_course - hands.cursor};
  if (glm::distance(state.motion.position, start_position_) < 26.0 && tick - start_tick_ < 480) return {};
  cut_tick_ = tick;
  return point_at(hands, layout::console().reset_thrust.centre());
}

interior::actor_input docking_replay::next(const voyage& trip) {
  using namespace interior;
  const auto& state = trip.room.state();
  const auto& hands = trip.desk.hands();
  const auto& air = airlock_geometry();
  if (complete_ || !trip.boat.stats().launched || !state.ship.airlock.docking) return {};
  if (const auto& walker = trip.boat.walker()) {
    const auto feet = chunks::absolute_position(walker->feet, chunk_span);
    const auto delta = trip.to_world({air.x, 0, air.seam - .75f}) - feet;
    walk_distance_ = std::max(walk_distance_, double(trip.to_cabin(feet).z - air.seam));
    const auto step = ++walk_ticks_;
    if (step <= 106) return {.forward = 1};
    if (step <= 196) return {.turn_delta = -.035f};
    const auto heading = heading_direction(double(walker->heading));
    const auto right = starboard_of(heading);
    const auto relative = delta / std::max(.3, glm::length(delta));
    return {.forward = float(glm::dot(heading, relative)), .right = float(glm::dot(right, relative))};
  }
  if (walk_ticks_ != 0) {
    complete_ = true;
    return {};
  }

  static const std::array helm_path{glm::vec2(1.10f, 0), glm::vec2(1.10f, -.91f), glm::vec2(2.20f, -.93f)};
  static const std::array hatch_path{glm::vec2(1.10f, -.91f), glm::vec2(1.10f, .54f),
                                     glm::vec2(-2.30f, .53f), glm::vec2(air.x, 1.0f)};
  const auto feet = glm::vec2(state.crew.feet.x, state.crew.feet.z);
  if (state.ship.airlock.docking->status == dock_status::berthed) docked_ = true;
  if (docked_) {
    if (state.crew.focused != station_id::none) return {.leave = true};
    if (to_hatch_ < hatch_path.size()) {
      const auto target = hatch_path[to_hatch_];
      if (glm::distance(feet, target) < .10f) ++to_hatch_;
      return walk_to(state, target);
    }
    auto follow = walk_to(state, {air.x, air.seam + .9f});
    const auto look = look_at(state, {air.x, 1.59f, air.seam + 5.0f}, false);
    follow.turn_delta = look.turn_delta;
    follow.pitch_delta = look.pitch_delta;
    // walk_to projects using the old view. Establish the look direction first.
    if (std::abs(look.turn_delta) > .08f) follow.forward = follow.right = 0;
    return follow;
  }
  if (to_helm_ < helm_path.size()) {
    const auto target = helm_path[to_helm_];
    if (glm::distance(feet, target) < .085f) ++to_helm_;
    return walk_to(state, target);
  }
  if (state.crew.focused == station_id::none)
    return look_at(state, station_surface(station_id::captain).point(glm::vec2(.5f)), true);
  if (state.ship.airlock.docking->status == dock_status::ready) return point_at(hands, layout::console().dock.centre());
  if (trip.boat.capturing()) return {};
  if (!state.ship.sonar.destination()) return point_at(hands, layout::console().port_mark.centre());
  if (!state.ship.helm.automatic()) return point_at(hands, layout::console().auto_switch.centre());
  if (state.ship.helm.target_position != *state.ship.sonar.destination() && state.ship.helm.mode != helm_mode::cruising)
    return point_at(hands, layout::console().cruise.centre());
  return {};
}

}
