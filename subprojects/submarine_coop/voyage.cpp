#include "voyage.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

#include "devils_engine/utils/hash.h"
#include "frame.h"
#include "runtime.h"

namespace submarine_coop {
namespace {
constexpr float cargo_friction = .32f;
// The boat set's impact profiles for the hull's blows against the rock (simulation.h hull_impact).
constexpr std::string_view ram_profile = "ram";
constexpr std::string_view scrape_profile = "scrape";
// A crew member changes worlds this far past the collar's seam (into the outpost) or short of it (back aboard).
constexpr float transfer_band = .16f;
// Walking back, the outpost hands the walker to the cabin only this close to the seam: farther in the outpost they
// are not at the hatch.
constexpr float return_reach = .72f;
// The feet are on the collar's floor within this height of it.
constexpr float collar_floor_band = .12f;
constexpr float walker_floor_band = .20f;
// The collar's floor reaches this far onto the outpost's side in the outpost's world (as in the cabin's).
constexpr float outpost_floor_reach = .62f;
// The outpost's walker looks for the floor ahead before each step: walking back to the hatch it needs the collar's floor
// past the band where it boards, under the hull's side.
constexpr float outpost_floor_inside = .6f;

glm::dvec3 point(const devils_engine::originator::const_field_accessor& field, const size_t row) {
  return {field.get(row, 0), field.get(row, 1), field.get(row, 2)};
}
}

std::optional<outpost_dock> local_outpost(gn09_next::runtime& world, const uint64_t seed, const interior::dock_hatch& hatch,
                                          const glm::vec3 cabin_origin) {
  const std::array sectors{glm::ivec2(0, 0), glm::ivec2(1, 0), glm::ivec2(-1, 0), glm::ivec2(0, 1), glm::ivec2(0, -1),
                           glm::ivec2(1, 1), glm::ivec2(1, -1), glm::ivec2(-1, 1), glm::ivec2(-1, -1)};
  for (const auto sector : sectors) {
    const auto station = world.chain().get("outpost", seed, gn09_next::key(sector.x, sector.y));
    // Pose 0: the dock is on the outpost's side (the other poses dock from above or below).
    if (station->field("station_meta", "pose").get(0) != 0) continue;
    const double c = station->field("station_meta", "yaw_c").get(0);
    const double s = station->field("station_meta", "yaw_s").get(0);
    // The outpost's yaw gives its forward (c, 0, s); its side hatch looks out along -into_station.
    const glm::dvec3 into_station{-s, 0, c};
    auto seam = point(station->field("station_meta", "hatch"), 0);
    const auto centre = point(station->field("station_rooms", "centre"), 0);
    const auto half = point(station->field("station_rooms", "half"), 0);
    // The GN09 shell centres a half-metre slab on the room boundary: the hatch's floor is the slab's top.
    seam.y = centre.y - half.y + .25;
    // The boat turns so that its hatch looks into the outpost; the collar's seam then lies on the outpost's hatch.
    const float heading = heading_of(glm::vec3(into_station)) - heading_of(hatch.outward);
    const auto rotation = heading_rotation(heading);
    const auto mate = seam - glm::dvec3(rotation * (hatch.seam() + cabin_origin));
    outpost_dock result{{{{}, mate}, heading}, mate - into_station * .9, point(station->field("station_meta", "beacon"), 0)};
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

glm::vec3 cabin_origin_of(const boat::boat_layout& set) {
  const auto centre = set.outer_centre;
  return -cabin_from_set(glm::vec3(centre.GetX(), centre.GetY(), centre.GetZ()));
}

std::vector<glm::vec3> hull_form_of(const boat::boat_layout& set) {
  const auto origin = cabin_origin_of(set);
  std::vector<glm::vec3> form;
  for (const auto p : set.outer) form.push_back(cabin_from_set(glm::vec3(p.GetX(), p.GetY(), p.GetZ())) + origin);
  return form;
}

interior::cabin_motion cabin_sample(const hull_state& before, const hull_state& after, const glm::vec3 cabin_origin) {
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

voyage::voyage(const devils_engine::kinesis::runtime& physics, gn09_next::runtime& world, const boat::boat_layout& set,
               const interior::cabin_sources& sources, const uint64_t seed, const launch_site& start,
               const chunks::chunk_window window, std::optional<outpost_dock> dock)
    : cabin_origin_(cabin_origin_of(set)), boat_entity(ecs.gen_entityid()),
      boat(physics, world, seed, start, window, hull_form_of(set)),
      room(physics, ecs, boat_entity, set, cabin_sample(boat.hull(), boat.hull(), cabin_origin_), cargo_friction),
      desk(sources.scripted()),
      beacon_(dock ? dock->beacon : chunks::absolute_position(start.position, chunk_span) + glm::dvec3(6, 3, 8)),
      dock_(std::move(dock)) {
  if (dock_ && !room.dock())
    devils_engine::utils::error{}("submarine_coop voyage: a dock at an outpost, but the boat set '{}' has no dock lock", set.name);
}

glm::dvec3 voyage::to_world(const glm::vec3 point) const {
  const auto& hull = boat.hull();
  return chunks::absolute_position(hull.position, chunk_span) + glm::dvec3(hull.rotation * (point + cabin_origin_));
}

glm::vec3 voyage::to_cabin(const glm::dvec3 point) const {
  const auto& hull = boat.hull();
  return glm::conjugate(hull.rotation) * glm::vec3(point - chunks::absolute_position(hull.position, chunk_span)) - cabin_origin_;
}

void voyage::tick(const interior::actor_input& input, const std::vector<interior::command>* replayed) {
  commands_.clear();
  const auto before = boat.hull();
  const bool latched_before = boat.berthed();
  boat.tick(room.state().command());
  // The hull's blows against the rock stamp the plating before the cabin's tick: its water finds the new holes. The
  // pattern's seed follows the tick and the blow, so a replay stamps the same cells.
  const auto& impacts = boat.impacts();
  for (size_t i = 0; i < impacts.size(); ++i) {
    const auto& blow = impacts[i];
    const auto seed = uint32_t(devils_engine::utils::splitmix(boat.hull().tick, i * 2 + size_t(blow.kind)));
    room.strike(blow.kind == impact_kind::ram ? ram_profile : scrape_profile, blow.point - cabin_origin_, blow.direction, seed);
  }
  const auto motion = cabin_sample(before, boat.hull(), cabin_origin_);
  if (!latched_before && boat.berthed()) {
    // The collar closes: its floor and walls stand in both worlds, the cabin's and the outpost's.
    room.latch_dock(true);
    const auto collar = interior::dock_collar(*room.dock(), outpost_floor_inside, outpost_floor_reach, false);
    boat.install_berth_fixtures(collar, cabin_origin_);
  }
  if (boat.walker()) walk_outpost(input, motion);
  else step_cabin(input, replayed, motion);
  // The boat's equipment keeps working whether or not anyone is aboard.
  if (boat.stats().launched)
    sonar.step(room.state(), [this](const glm::vec3 ray) { return boat.echo(ray); }, beacon_);
}

void voyage::step_cabin(const interior::actor_input& input, const std::vector<interior::command>* replayed,
                        const interior::cabin_motion& motion) {
  auto& taken = replayed ? dropped_ : commands_;
  taken.clear();
  desk.handle(input, room.state(), taken);
  desk.take_panel_commands(taken);
  if (replayed) commands_ = *replayed;
  room.step(input, commands_, motion);
  desk.observe(room.state());
  if (dock_) dock_cabin(motion);
}

// The captain's dock commands, the release, the dock readout and the walk out through the open dock lock.
void voyage::dock_cabin(const interior::cabin_motion& motion) {
  using namespace interior;
  const auto& state = room.state();
  const bool ready = boat.can_berth(dock_->mate);
  for (const auto& order : room.outside()) {
    if (order.what == verb::dock_port) room.mark_port(dock_->approach);
    if (order.what != verb::set_berth) continue;
    if (order.index == 0 && boat.berthed()) release_pending_ = true;
    else if (order.index == 1 && !boat.berthed() && ready && boat.begin_berth(dock_->mate)) room.secure_helm();
  }
  // The collar lets go only with the dock lock's outer hatch shut and nobody in the outpost.
  if (release_pending_ && state.ship.airlock.hatch_opening == 0 && boat.release_berth()) {
    if (!room.latch_dock(false))
      devils_engine::utils::error{}("submarine_coop voyage tick {}: the collar let go with the dock lock's outer hatch open",
                                    state.tick);
    release_pending_ = false;
    room.secure_helm();
  }
  const auto distance = glm::distance(motion.position, chunks::absolute_position(dock_->mate.position, chunk_span));
  const float heading_error = std::remainder(motion.heading - dock_->mate.heading, 2 * std::numbers::pi_v<float>);
  const auto status = boat.berthed() ? dock_status::berthed : boat.capturing() ? dock_status::capturing :
                      ready ? dock_status::ready : distance > berth_range ? dock_status::far :
                      std::abs(heading_error) > berth_yaw_range ? dock_status::align : dock_status::slow_down;
  room.show_dock({distance, status});
  // Upright past the seam on the collar's floor, the crew member walks on in the outpost.
  const auto& hatch = *room.dock();
  const auto& feet = state.crew.feet;
  const bool upright = state.figure.mode == boat::crew_mode::upright && !state.figure.swimming;
  if (!boat.berthed() || state.ship.airlock.hatch_opening != 1 || !upright || hatch.past_seam(feet) < transfer_band ||
      !hatch.in_collar(feet, collar_floor_band))
    return;
  const auto actor = room.actor();
  chunks::local_frame world_feet{{}, to_world(actor.feet)};
  chunks::rebase(world_feet, chunk_span);
  if (boat.enter_outpost({world_feet, actor.heading + dock_->mate.heading, actor.pitch, boat.hull().rotation * actor.velocity})) {
    room.leave_actor();
    desk.observe(room.state());
  }
}

// In the outpost: the cabin steps without its crew member; walking back short of the seam boards again.
void voyage::walk_outpost(const interior::actor_input& input, const interior::cabin_motion& motion) {
  room.step({}, {}, motion);
  boat.walk_outpost(input.forward, input.right, input.turn_delta, input.pitch_delta);
  const auto& walk = *boat.walker();
  const auto feet = to_cabin(chunks::absolute_position(walk.feet, chunk_span));
  const auto& hatch = *room.dock();
  const float past = hatch.past_seam(feet);
  if (past > -transfer_band || past < -return_reach || !hatch.in_collar(feet, walker_floor_band)) return;
  room.board_actor({feet, glm::conjugate(boat.hull().rotation) * walk.velocity, walk.heading - dock_->mate.heading, walk.pitch});
  boat.leave_outpost();
  desk.observe(room.state());
}

}
