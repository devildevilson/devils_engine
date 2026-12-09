#include "voyage.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <utility>

#include "frame.h"
#include "runtime.h"

namespace submarine_coop {
namespace {
constexpr float cargo_friction = .32f;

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
               const chunks::chunk_window window)
    : cabin_origin_(cabin_origin_of(set)), boat_entity(ecs.gen_entityid()),
      boat(physics, world, seed, start, window, hull_form_of(set)),
      room(physics, ecs, boat_entity, set, cabin_sample(boat.hull(), boat.hull(), cabin_origin_), cargo_friction),
      desk(sources.scripted()),
      beacon_(chunks::absolute_position(start.position, chunk_span) + glm::dvec3(6, 3, 8)) {}

glm::dvec3 voyage::to_world(const glm::vec3 point) const {
  const auto& hull = boat.hull();
  return chunks::absolute_position(hull.position, chunk_span) + glm::dvec3(hull.rotation * (point + cabin_origin_));
}

glm::vec3 voyage::to_cabin(const glm::dvec3 point) const {
  const auto& hull = boat.hull();
  return glm::conjugate(hull.rotation) * glm::vec3(point - chunks::absolute_position(hull.position, chunk_span)) - cabin_origin_;
}

void voyage::tick(const interior::actor_input& input) {
  const auto before = boat.hull();
  boat.tick(room.state().command());
  step_cabin(input, cabin_sample(before, boat.hull(), cabin_origin_));
  // The boat's equipment keeps working whether or not anyone is aboard.
  if (boat.stats().launched)
    sonar.step(room.state(), [this](const glm::vec3 ray) { return boat.echo(ray); }, beacon_);
}

void voyage::step_cabin(const interior::actor_input& input, const interior::cabin_motion& motion) {
  commands_.clear();
  desk.handle(input, room.state(), commands_);
  desk.take_panel_commands(commands_);
  room.step(input, commands_, motion);
  desk.observe(room.state());
}

}
