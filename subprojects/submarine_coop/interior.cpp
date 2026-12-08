#include "interior.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <vector>

#include <Jolt/Jolt.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/PhysicsSystem.h>

#include "devils_engine/kinesis/bodies.h"
#include "devils_engine/kinesis/character.h"
#include "devils_engine/kinesis/jolt/convert.h"
#include "devils_engine/kinesis/world.h"
#include "devils_engine/utils/error.h"

#include "components.h"

namespace submarine_coop::interior {
namespace {

using devils_engine::utils::error;
using JPH::Vec3;
using JPH::Quat;
constexpr JPH::ObjectLayer wall_layer = 0;
constexpr JPH::ObjectLayer cargo_layer = 1;
constexpr JPH::ObjectLayer actor_layer = 2;
constexpr devils_engine::kinesis::layer cabin_layers[] = {{"wall", 0}, {"cargo", 1}, {"actor", 1}};
constexpr devils_engine::kinesis::layer_pair cabin_collisions[] = {
  {wall_layer, cargo_layer}, {wall_layer, actor_layer}, {cargo_layer, actor_layer}};
constexpr uint32_t body_budget = 48;
// Every place of the cabin's world is a place of its registry. The cabin publishes each body as it queues it (admit).
constexpr devils_engine::kinesis::registry_limits registry_budget{body_budget, body_budget};
constexpr float crate_mass_kg = 16;
constexpr float actor_radius = .29f;
constexpr float actor_cylinder = .58f;
constexpr float reach_metres = 1.65f;
constexpr float pi = std::numbers::pi_v<float>;

const glm::vec3 crate_half{.36f, .36f, .36f};
const glm::vec3 spawn_feet{-4.0f, .025f, 0};
const glm::vec3 spawn_crate{.58f, .38f, .05f};
// Past this distance from the cabin's origin a loose body has fallen out where nothing holds it (the open airlock at a
// berth has only its threshold): it is removed. The game's structures must be sealed instead.
constexpr float cargo_lost_radius = 8.0f;

// The boxes that collide in the cabin world: the room of scene/room.tavl and the boat's side of the airlock. The
// station floor and the two side posts of its frame are the boat's too until the actor crosses the seam (voyage.cpp).
std::vector<fixture> cabin_bodies() {
  const auto& room = room_geometry();
  const auto& air = room.airlock;
  auto result = room.fixtures;
  result.insert(result.end(), air.flange.begin(), air.flange.end());
  result.push_back(air.station_floor);
  result.push_back(air.station_frame[0]);
  result.push_back(air.station_frame[1]);
  return result;
}

Vec3 fp(const glm::vec3 p) { return {p.x, p.y, p.z}; }
glm::vec3 glm_vec(const Vec3 p) { return {p.GetX(), p.GetY(), p.GetZ()}; }

Vec3 approach(const Vec3 value, const Vec3 target, const float step) {
  const auto delta = target - value;
  const float length = delta.Length();
  return length <= step ? target : value + delta * (step / length);
}

}

glm::vec3 cargo_half_extent() { return crate_half; }

struct cabin::world {
  devils_engine::aesthetics::world& ecs;
  const entityid_t boat;
  const entityid_t crew;
  const entityid_t cargo;
  devils_engine::kinesis::world space{{"submarine cabin", cabin_layers, 2, cabin_collisions, {body_budget, 0, 256, 256}, {}}};
  JPH::PhysicsSystem& physics = space.system();
  devils_engine::kinesis::step_context stepping{2 * 1024 * 1024};
  // The room and the airlock's shutter are the cabin's structure, not entities; the crate's body is its entity's
  // physical_body. The registry removes its bodies before the space goes.
  devils_engine::kinesis::body_registry registry{space, registry_budget};
  std::vector<devils_engine::kinesis::body_handle> fixed;
  devils_engine::kinesis::body_handle hatch;
  devils_engine::kinesis::character actor;
  cabin_motion motion;
  cabin_state published;
  std::vector<command> outside;

  world(devils_engine::aesthetics::world& ecs, const entityid_t boat, const cabin_motion& initial, const float cargo_friction)
      : ecs(ecs), boat(boat), crew(ecs.gen_entityid()), cargo(ecs.gen_entityid()) {
    ecs.create<helm_system>(boat);
    ecs.create<power_system>(boat);
    ecs.create<sonar_system>(boat);
    ecs.create<radio_system>(boat);
    ecs.create<breaker_box>(boat);
    ecs.create<status_display>(boat);
    ecs.create<locker_system>(boat);
    ecs.create<optics_system>(boat);
    ecs.create<airlock_system>(boat);
    ecs.create<cabin_clock>(boat);
    ecs.create<crew_body>(crew);
    ecs.create<crew_post>(crew);
    ecs.create<crew_work>(crew);
    ecs.create<crew_pockets>(crew);
    ecs.create<crew_motion>(crew);
    ecs.create<actor_input>(crew);
    ecs.create<cargo_body>(cargo);

    const auto room = cabin_bodies();
    fixed.reserve(room.size());
    for (const auto& item : room) fixed.push_back(admit(wall(item.half, item.centre), "a fixture of the room"));
    devils_engine::kinesis::body_desc crate;
    crate.shape = new JPH::BoxShape(fp(crate_half));
    crate.position = spawn_crate;
    crate.friction = cargo_friction;
    crate.mass = crate_mass_kg;
    crate.layer = cargo_layer;
    crate.quality = devils_engine::kinesis::motion_quality::linear_cast;
    ecs.create<physical_body>(cargo, admit(crate, "the cargo"));
    set_hatch_collider(true);
    part<helm_system>(boat).course = initial.heading;
    board({spawn_feet, glm::vec3(0), 0, 0});
    sense(initial);
    project();
  }

  template <typename T>
  T& part(const entityid_t id) {
    auto* component = ecs.get<T>(id);
    if (component == nullptr) error{}("submarine_coop interior: entity {} lost a component of the cabin", id);
    return *component;
  }

  ship_view ship() {
    return {part<helm_system>(boat), part<power_system>(boat), part<sonar_system>(boat), part<radio_system>(boat),
            part<breaker_box>(boat), part<status_display>(boat), part<locker_system>(boat), part<optics_system>(boat),
            part<airlock_system>(boat)};
  }

  // The components of one crew member, taken once per tick: the systems below get them instead of looking them up.
  struct crew_parts {
    crew_body& body;
    crew_post& post;
    crew_motion& moving;
    crew_work& work;
    crew_pockets& pockets;
  };

  crew_parts member(const entityid_t id) {
    return {part<crew_body>(id), part<crew_post>(id), part<crew_motion>(id), part<crew_work>(id), part<crew_pockets>(id)};
  }

  static crew_view rules(const crew_parts& member) {
    return {member.post.focused, member.post.remote, member.work, member.pockets.items};
  }

  void board(const actor_pose& pose) {
    devils_engine::kinesis::character_desc character;
    character.name = "cabin actor";
    character.shape = devils_engine::kinesis::capsule_at_feet(actor_radius, actor_cylinder, actor_radius + actor_cylinder);
    character.inner_shape = devils_engine::kinesis::capsule_at_feet(.255f, .54f, actor_radius + actor_cylinder);
    character.inner_layer = actor_layer;
    character.layer = actor_layer;
    character.padding = .018f;
    character.support_height = actor_radius;
    character.mass = 72;
    character.max_strength = 220;
    actor = devils_engine::kinesis::character(space, character, devils_engine::kinesis::jolt::to_glm(fp(pose.feet)),
                                             devils_engine::kinesis::jolt::to_glm(Quat::sIdentity()), stepping);
    actor->SetLinearVelocity(fp(pose.velocity));
    const auto boarded = member(crew);
    boarded.moving.locomotion = glm::vec3(pose.velocity.x, 0, pose.velocity.z);
    boarded.moving.slip = glm::vec3(0);
    boarded.moving.fall_speed = pose.velocity.y;
    boarded.body.heading = pose.heading;
    boarded.body.pitch = pose.pitch;
    boarded.body.aboard = true;
  }

  JPH::BodyInterface& bodies() { return physics.GetBodyInterface(); }

  static devils_engine::kinesis::body_desc wall(const glm::vec3 half, const glm::vec3 centre) {
    devils_engine::kinesis::body_desc desc;
    desc.shape = new JPH::BoxShape(fp(half), .012f);
    desc.position = centre;
    desc.friction = .82f;
    desc.layer = wall_layer;
    desc.kind = devils_engine::kinesis::motion::fixed;
    return desc;
  }

  // Queues a body and publishes it at once: the cabin adds its bodies one by one, between steps.
  devils_engine::kinesis::body_handle admit(const devils_engine::kinesis::body_desc& desc, const std::string_view what) {
    const auto admitted = registry.queue(desc);
    const auto status = admitted.status == devils_engine::kinesis::body_status::ok ? registry.publish() : admitted.status;
    if (status != devils_engine::kinesis::body_status::ok)
      error{}("submarine_coop interior: {} found no place among {} bodies of the cabin (status {})", what, body_budget,
              int(status));
    return admitted.handle;
  }

  void release(devils_engine::kinesis::body_handle& handle, const std::string_view what) {
    if (registry.remove(handle) != devils_engine::kinesis::body_status::ok)
      error{}("submarine_coop interior: {} has no body to remove", what);
    handle = {};
  }

  JPH::BodyID jolt_body(const devils_engine::kinesis::body_handle handle) const {
    return devils_engine::kinesis::jolt::to_jolt(registry.id(handle));
  }

  void set_hatch_collider(const bool closed) {
    if (closed == bool(hatch)) return;
    if (!closed) return release(hatch, "the airlock shutter");
    const auto& door = airlock_geometry().shutter;
    hatch = admit(wall(door.half, door.centre), "the airlock shutter");
  }

  float clear_distance(const glm::vec3 eye, const glm::vec3 direction, const float limit) const {
    JPH::RayCastResult hit;
    const JPH::IgnoreSingleBodyFilter ignore_actor(actor->GetInnerBodyID());
    const JPH::RRayCast ray(fp(eye), fp(direction * limit));
    if (physics.GetNarrowPhaseQuery().CastRay(ray, hit, {}, {}, ignore_actor)) {
      return limit * hit.mFraction;
    }
    return limit;
  }

  station_id aimed_at(const glm::vec3 eye, const glm::vec3 direction) const {
    float nearest = clear_distance(eye, direction, reach_metres);
    station_id found = station_id::none;
    for (const auto& station : stations()) {
      const auto hit = station.hit(eye, direction);
      if (hit && hit->distance <= nearest) {
        nearest = hit->distance;
        found = station.id;
      }
    }
    return found;
  }

  bool can_work(const crew_parts& member) const {
    const auto& body = member.body;
    const auto& face = station_surface(member.post.focused);
    const auto to_station = face.point(glm::vec2(.5f)) - body.eye;
    const auto range = glm::length(to_station);
    return body.grounded && glm::distance(member.moving.work_feet, body.feet) <= .52f &&
           glm::dot(to_station, face.normal()) < -.05f && range <= reach_metres + .14f &&
           clear_distance(body.eye, to_station / range, range) >= range - .003f;
  }

  static void release_station(const crew_parts& member) {
    member.post.focused = station_id::none;
    member.post.remote = false;
    cancel_work(member.work);
  }

  // Looking around: free, or holding the rail, where the hull's jolts let go of a crew member pulled too hard.
  void look(const crew_parts& member, const actor_input& input) const {
    auto& post = member.post;
    auto& body = member.body;
    if (input.leave || (post.focused == station_id::rail && glm::length(motion.frame_delta(body.feet, glm::vec3(0))) > .65f))
      release_station(member);
    if (post.focused == station_id::none || post.focused == station_id::rail) {
      body.heading = std::remainder(body.heading + input.turn_delta, 2 * pi);
      body.pitch = std::clamp(body.pitch + input.pitch_delta, -1.43f, 1.43f);
    }
    if (post.focused == station_id::rail) member.moving.locomotion = member.moving.slip = glm::vec3(0);
  }

  // The crew member focuses on a post with use. At a reachable post the commands of the console apply.
  void operate(const crew_parts& member, const actor_input& input, const std::span<const command> commands) {
    auto& post = member.post;
    if (input.use && post.focused == station_id::none && post.aimed_at != station_id::none) {
      if (post.aimed_at == station_id::airlock) return;
      post.focused = post.aimed_at;
      member.moving.work_feet = member.body.feet;
      if (!can_work(member)) release_station(member);
      return;
    }
    if (post.focused == station_id::none) return;
    if (!can_work(member)) {
      release_station(member);
      return;
    }
    const auto equipment = ship();
    if (post.focused == station_id::breaker) advance_work(equipment, rules(member));
    for (const auto& order : commands) {
      if (apply(equipment, rules(member), order, motion) == command_result::outside) outside.push_back(order);
    }
  }

  void move(const crew_parts& member, const actor_input& input) {
    const auto& body = member.body;
    auto& moving = member.moving;
    const auto facing = Quat::sRotation(Vec3::sAxisY(), -body.heading);
    const auto requested = facing * Vec3(input.forward, 0, input.right);
    const auto desired = requested * (2.65f / std::max(1.0f, requested.Length()));
    const auto locomotion = approach(fp(moving.locomotion), desired, 15 * tick_seconds);
    moving.locomotion = glm_vec(locomotion);

    const auto gravity = physics.GetGravity();
    if (actor.grounded()) {
      actor->UpdateGroundVelocity();
      moving.fall_speed = actor->GetGroundVelocity().GetY();
    }
    moving.fall_speed += gravity.GetY() * tick_seconds;

    // A change in the hull's world velocity is perceived in the opposite direction.
    // Floor grip absorbs small changes before the actor begins to slide.
    const auto actor_centre = body.feet + glm::vec3(0, actor_radius + actor_cylinder, 0);
    const auto shift = motion.frame_delta(actor_centre, glm_vec(actor->GetLinearVelocity()));
    const auto delta = member.post.focused == station_id::rail ? Vec3::sZero() : -fp(shift);
    const auto horizontal = Vec3(delta.GetX(), 0, delta.GetZ());
    const auto slip = approach(fp(moving.slip) + horizontal, Vec3::sZero(), (actor.grounded() ? 5.2f : .3f) * tick_seconds);
    moving.slip = glm_vec(slip);
    moving.fall_speed += delta.GetY();
    actor->SetLinearVelocity(locomotion + slip + Vec3(0, moving.fall_speed, 0));
    actor.update(stepping, tick_seconds, devils_engine::kinesis::jolt::to_glm(gravity), 0, .25f);
    moving.fall_speed = actor->GetLinearVelocity().GetY();
  }

  // Loose bodies feel the hull's jolts as a force in the opposite direction.
  void push_cargo() {
    for (const auto [id, load, attached] : ecs.view<cargo_body, physical_body>()) {
      static_cast<void>(id);
      static_cast<void>(load);
      if (!attached->handle) continue;
      const auto body = jolt_body(attached->handle);
      const auto delta = -fp(motion.frame_delta(glm_vec(Vec3(bodies().GetCenterOfMassPosition(body))),
                                               glm_vec(bodies().GetLinearVelocity(body))));
      if (!delta.IsNearZero()) bodies().AddForce(body, delta * (crate_mass_kg / tick_seconds));
    }
  }

  void drop_lost_cargo() {
    for (const auto [id, load, attached] : ecs.view<cargo_body, physical_body>()) {
      static_cast<void>(id);
      static_cast<void>(load);
      if (attached->handle && bodies().GetPosition(jolt_body(attached->handle)).Length() > cargo_lost_radius)
        release(attached->handle, "the lost cargo");
    }
  }

  // Reads the bodies back into the components after the physics step.
  void sense_crew(const crew_parts& member) const {
    auto& body = member.body;
    body.feet = glm_vec(actor->GetPosition());
    body.grounded = actor.grounded();
    body.eye = body.feet + glm::vec3(0, 1.59f, 0);
    const float horizontal = std::cos(body.pitch);
    body.view_direction = {horizontal * std::cos(body.heading), std::sin(body.pitch), horizontal * std::sin(body.heading)};
    member.post.aimed_at = aimed_at(body.eye, body.view_direction);
  }

  void sense_cargo() {
    for (const auto [id, load, attached] : ecs.view<cargo_body, physical_body>()) {
      static_cast<void>(id);
      load->aboard = bool(attached->handle);
      if (!load->aboard) continue;
      const auto body = jolt_body(attached->handle);
      const auto rotation = bodies().GetRotation(body);
      load->centre = glm_vec(bodies().GetPosition(body));
      load->rotation = {rotation.GetW(), rotation.GetX(), rotation.GetY(), rotation.GetZ()};
    }
  }

  void sense() {
    if (actor) sense_crew(member(crew));
    sense_cargo();
    arrive(part<helm_system>(boat), motion);
  }

  void sense(const cabin_motion& now) {
    motion = now;
    sense();
  }

  // Copies the components into the published state.
  void project() {
    published.tick = part<cabin_clock>(boat).tick;
    const auto equipment = ship();
    published.ship = {equipment.helm, equipment.power, equipment.sonar, equipment.radio, equipment.breaker,
                      equipment.status, equipment.locker, equipment.optics, equipment.airlock};
    const auto shown = member(crew);
    auto& state = published.crew;
    state.feet = shown.body.feet;
    state.heading = shown.body.heading;
    state.pitch = shown.body.pitch;
    state.grounded = shown.body.grounded;
    state.eye = shown.body.eye;
    state.view_direction = shown.body.view_direction;
    state.aimed_at = shown.post.aimed_at;
    state.focused = shown.post.focused;
    state.remote = shown.post.remote;
    state.aboard = shown.body.aboard;
    state.work = shown.work;
    state.pockets = shown.pockets.items;
    const auto& load = part<cargo_body>(cargo);
    published.cargo_centre = load.centre;
    published.cargo_rotation = load.rotation;
    published.cargo_aboard = load.aboard;
    published.motion = motion;
  }

  void step(const actor_input& received, const std::span<const command> commands, const cabin_motion& now) {
    ++part<cabin_clock>(boat).tick;
    motion = now;
    outside.clear();
    auto& input = part<actor_input>(crew);
    input = received;
    const auto aboard = member(crew);
    look(aboard, input);
    if (actor) move(aboard, aboard.post.focused == station_id::none ? input : actor_input{});
    push_cargo();
    space.step(stepping, tick_seconds, 1);
    drop_lost_cargo();
    sense();
    if (actor && !input.leave) operate(aboard, input, commands);
    advance(ship());
    project();
  }
};

cabin::cabin(const devils_engine::kinesis::runtime&, devils_engine::aesthetics::world& ecs, const entityid_t boat,
             const cabin_motion& initial, const float cargo_friction)
  : world_(std::make_unique<world>(ecs, boat, initial, cargo_friction)) {}
cabin::~cabin() = default;
void cabin::step(const actor_input& input, const std::span<const command> commands, const cabin_motion& motion) {
  world_->step(input, commands, motion);
}
std::span<const command> cabin::outside() const noexcept { return world_->outside; }
void cabin::show_dock(const dock_panel dock) {
  world_->part<airlock_system>(world_->boat).docking = dock;
  world_->project();
}
void cabin::mark_port(const glm::dvec3 position) {
  auto& sonar = world_->part<sonar_system>(world_->boat);
  sonar.mark = navigation_mark{position, "PORT"};
  sonar.target_y = position.y;
  world_->project();
}
void cabin::secure_helm() {
  heave_to(world_->part<helm_system>(world_->boat), world_->motion);
  world_->project();
}
void cabin::update_hatch(const bool open) {
  auto& opening = world_->part<airlock_system>(world_->boat).hatch_opening;
  opening = std::clamp(opening + (open ? .046f : -.046f), 0.0f, 1.0f);
  world_->set_hatch_collider(opening < 1);
  world_->project();
}
actor_pose cabin::actor() const {
  if (!world_->actor) error{}("submarine_coop interior tick {}: actor pose requested while nobody is aboard", world_->published.tick);
  const auto& state = world_->published;
  return {state.crew.feet, glm_vec(world_->actor->GetLinearVelocity()), state.crew.heading, state.crew.pitch};
}
void cabin::leave_actor() {
  world_->actor.reset();
  world_->release_station(world_->member(world_->crew));
  world_->part<crew_body>(world_->crew).aboard = false;
  world_->part<crew_post>(world_->crew).aimed_at = station_id::none;
  world_->project();
}
void cabin::board_actor(const actor_pose& pose) {
  world_->board(pose);
  world_->sense();
  world_->project();
}
const cabin_state& cabin::state() const noexcept { return world_->published; }
entityid_t cabin::crew() const noexcept { return world_->crew; }
entityid_t cabin::cargo() const noexcept { return world_->cargo; }

}
