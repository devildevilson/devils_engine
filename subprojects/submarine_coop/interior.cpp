#include "interior.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <vector>

#include <Jolt/Jolt.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/Physics/Ragdoll/Ragdoll.h>

#include "devils_engine/kinesis/bodies.h"
#include "devils_engine/kinesis/character.h"
#include "devils_engine/kinesis/jolt/convert.h"
#include "devils_engine/kinesis/world.h"
#include "devils_engine/utils/error.h"

#include "components.h"
#include "frame.h"

namespace submarine_coop::interior {
namespace {

using devils_engine::utils::error;
namespace kinesis = devils_engine::kinesis;
using JPH::Vec3;
using JPH::Quat;
// Places of the cabin's registry beyond the set's structure: the cargo crate and room for more loose bodies.
constexpr uint32_t loose_places = 8;
constexpr float crate_mass_kg = 16;
constexpr float reach_metres = 1.65f;
constexpr float pi = std::numbers::pi_v<float>;
// The crew member feels the hull's jolts at the middle of the body, this high over the feet.
constexpr float body_middle = .88f;
// Floor grip absorbs this much slip a second on the floor, and this much in the air.
constexpr float grip_grounded = 5.2f;
constexpr float grip_airborne = .3f;
// Holding the rail lets go when the hull's jolt at the feet is stronger than this.
constexpr float rail_release = .65f;
// The periscope looks from this high over the outer form, above the optics post.
constexpr float periscope_rise = .3f;
// Past the suit's limit for this long the crew member is out of action.
constexpr float exposure_limit_s = .5f;
// The room of the feet is looked for this high over them: feet on the deck stand on the room's floor.
constexpr float ground_probe_rise = .2f;

// The dock collar reaches this far out of the hull to the outpost's hatch: the hull's outer form stays clear of the
// outpost's wall by as much.
constexpr float dock_collar_gap = .25f;
// The collar's floor reaches this far past the seam in the cabin's world: the crew member is still standing on it when
// the voyage hands them to the outpost.
constexpr float dock_collar_reach = .62f;
// In the cabin's world the collar's floor starts just inside the sill, on the deck.
constexpr float dock_collar_inside = .1f;

const glm::vec3 crate_half{.36f, .36f, .36f};
// A loose body this far outside the boat's outer form has fallen out where nothing holds it: it is removed.
constexpr float cargo_lost_margin = 2.0f;

Vec3 fp(const glm::vec3 p) { return {p.x, p.y, p.z}; }
glm::vec3 glm_vec(const Vec3 p) { return {p.GetX(), p.GetY(), p.GetZ()}; }
// The set's physics runs in the set's axes; the cabin publishes in its own (frame.h).
glm::vec3 to_cabin(const Vec3 p) { return cabin_from_set(glm_vec(p)); }
Vec3 to_set(const glm::vec3 p) { return fp(set_from_cabin(p)); }
glm::vec3 horizontal(const glm::vec3 v) { return {v.x, 0, v.z}; }

glm::vec3 approach(const glm::vec3 value, const glm::vec3 target, const float step) {
  const auto delta = target - value;
  const float length = glm::length(delta);
  return length <= step ? target : value + delta * (step / length);
}

uint32_t cabin_places(const boat::boat_layout& set) { return boat::structure_bodies(set) + loose_places; }

}

glm::vec3 cargo_half_extent() { return crate_half; }

struct cabin::world {
  devils_engine::aesthetics::world& ecs;
  const entityid_t boat;
  const entityid_t crew;
  const entityid_t cargo;
  const boat::boat_layout& set;
  kinesis::world space;
  JPH::PhysicsSystem& physics = space.system();
  // Jolt's scratch grows with the bodies: the plating pieces are hundreds of bodies.
  kinesis::step_context stepping{16 * 1024 * 1024};
  // The set's structure and the crate's body (its entity's physical_body) are places of this registry; it removes them
  // before the space goes.
  kinesis::body_registry registry;
  std::optional<boat::hull_bodies> hull;
  boat::water_model water;
  boat::crew_walker walker;
  kinesis::character actor;
  // The crew member's ragdoll: its bodies are in the space only while the crew member lies (boat_crew.h).
  JPH::Ref<JPH::Ragdoll> doll;
  Vec3 outer_low = Vec3::sZero();
  Vec3 outer_high = Vec3::sZero();
  cabin_motion motion;
  cabin_state published;
  std::vector<command> outside;
  uint64_t version = 0;
  // What the structure must not close over this tick.
  std::array<const kinesis::character*, 1> crew_bodies{};
  std::array<kinesis::body_handle, 1> loose_bodies{};
  // The dock lock's outer hatch, and the collar's bodies while the boat is latched.
  std::optional<dock_hatch> dock;
  std::vector<kinesis::body_handle> collar;

  world(devils_engine::aesthetics::world& ecs, const entityid_t boat, const boat::boat_layout& set,
        const cabin_motion& initial, const float cargo_friction)
      : ecs(ecs), boat(boat), crew(ecs.gen_entityid()), cargo(ecs.gen_entityid()), set(set),
        space(boat::interior_world(set, "submarine interior")), registry(space, {cabin_places(set), cabin_places(set)}),
        water(set), doll(walker.make_doll(physics)) {
    if (set.suits.size() > max_suits)
      error{}("submarine_coop boat '{}': {} suits, the locker holds at most {}", set.name, set.suits.size(), max_suits);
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
    ecs.create<hull_plating>(boat);
    ecs.create<hull_casing>(boat);
    ecs.create<hull_patches>(boat);
    ecs.create<boat_openings>(boat);
    ecs.create<deck_sheets>(boat);
    ecs.create<compartment_water>(boat);
    ecs.create<water_memory>(boat);
    ecs.create<water_controls>(boat);
    ecs.create<crew_body>(crew);
    ecs.create<crew_post>(crew);
    ecs.create<crew_work>(crew);
    ecs.create<crew_pockets>(crew);
    ecs.create<crew_motion>(crew);
    ecs.create<crew_stance>(crew);
    ecs.create<crew_pressure>(crew);
    ecs.create<actor_input>(crew);
    ecs.create<cargo_body>(cargo);

    hull.emplace(set, space, registry, structure());
    dock = dock_hatch_of(set);
    water.start(waters());
    for (const auto& suit : set.suits) published.suits.push_back(suit.name);
    outer_low = Vec3::sReplicate(std::numeric_limits<float>::max());
    outer_high = -outer_low;
    for (const auto p : set.outer) {
      outer_low = Vec3::sMin(outer_low, p);
      outer_high = Vec3::sMax(outer_high, p);
    }
    kinesis::body_desc crate;
    crate.shape = new JPH::BoxShape(fp(crate_half));
    crate.position = glm_vec(set.cargo_spawn);
    crate.friction = cargo_friction;
    crate.mass = crate_mass_kg;
    crate.layer = boat::cargo_layer;
    crate.quality = kinesis::motion_quality::linear_cast;
    ecs.create<physical_body>(cargo, admit(crate, "the cargo"));
    part<helm_system>(boat).course = initial.heading;
    published.optics = mounts();
    board({to_cabin(set.spawn), glm::vec3(0), 0, 0});
    sense(initial);
    project();
  }

  template <typename T>
  T& part(const entityid_t id) {
    auto* component = ecs.get<T>(id);
    if (component == nullptr) error{}("submarine_coop interior: entity {} lost a component of the cabin", id);
    return *component;
  }

  template <typename T>
  const T& part(const entityid_t id) const {
    const auto* component = ecs.get<T>(id);
    if (component == nullptr) error{}("submarine_coop interior: entity {} lost a component of the cabin", id);
    return *component;
  }

  ship_view ship() {
    return {part<helm_system>(boat), part<power_system>(boat), part<sonar_system>(boat), part<radio_system>(boat),
            part<breaker_box>(boat), part<status_display>(boat), part<locker_system>(boat), part<optics_system>(boat),
            part<airlock_system>(boat)};
  }

  boat::hull_view structure() {
    return {part<hull_plating>(boat), part<hull_casing>(boat), part<hull_patches>(boat), part<boat_openings>(boat),
            part<deck_sheets>(boat)};
  }

  boat::water_view waters() {
    return {part<compartment_water>(boat), part<water_memory>(boat), part<water_controls>(boat)};
  }

  // The sea's surface in the set's frame: the hull turns only about +Y, so the set's height is the world's less the
  // height of the set's origin, which lies the outer centre below the hull's centre.
  float sea_level() const { return float(sea_surface_y - motion.position.y) + motion.hull_centre.y; }

  // The collar holds the boat at an outpost: its boxes stand in the cabin's world while latched.
  bool latch(const bool latched) {
    auto& airlock = part<airlock_system>(boat);
    if (airlock.latched == latched) return true;
    if (!dock) error{}("submarine_coop boat '{}': the dock collar latched without a dock lock in the set", set.name);
    if (!latched) {
      if (part<boat_openings>(boat).open[size_t(set.dock_lock->outer)]) return false;
      for (auto& handle : collar) release(handle, "the dock collar");
      collar.clear();
    } else {
      for (const auto& box : dock_collar(*dock, dock_collar_inside, dock_collar_reach)) {
        kinesis::body_desc desc;
        desc.shape = new JPH::BoxShape(fp(glm::abs(set_from_cabin(box.half))));
        desc.position = set_from_cabin(box.centre);
        desc.kind = kinesis::motion::fixed;
        desc.layer = boat::fixture_layer;
        collar.push_back(admit(desc, "the dock collar"));
      }
    }
    airlock.latched = latched;
    // The collar's space is the dock lock's while latched: dry, at the chamber's water and air.
    std::optional<boat::bounds> space;
    if (latched) {
      const auto box = dock_collar(*dock, dock_collar_inside, dock_collar_reach).front();
      const auto low = set_from_cabin(box.centre - box.half), high = set_from_cabin(box.centre + box.half);
      // From the floor's underside to a little over the hatch's lintel.
      space = boat::bounds{fp(glm::min(low, high)), fp(glm::max(low, high)) + Vec3(0, dock->clearance + .3f, 0)};
    }
    water.join(space, set.dock_lock->chamber);
    return true;
  }

  // Whether a device the set's indicator lamps watch is running (PHY05's lamps; power is the plant alone).
  bool running(const boat::device which) const {
    const auto& power = part<power_system>(boat);
    const auto& controls = part<water_controls>(boat);
    switch (which) {
      case boat::device::reactor: case boat::device::relay: case boat::device::local:
      case boat::device::optics: case boat::device::head: return power.reactor;
      case boat::device::pump: return power.reactor && controls.pump && set.pump;
      case boat::device::dock: return part<airlock_system>(boat).latched;
      case boat::device::dive_cycle: return controls.fill;
      case boat::device::light: {
        const auto& optics = part<optics_system>(boat);
        return power.reactor && (optics.light[0] || optics.light[1]);
      }
      case boat::device::count: break;
    }
    return false;
  }

  ~world() {
    if (physics.GetBodyInterface().IsAdded(doll->GetBodyID(0))) doll->RemoveFromPhysicsSystem();
  }
  world(const world&) = delete;
  world& operator=(const world&) = delete;

  boat::occupants around() {
    const auto& stance = part<crew_stance>(crew);
    const bool lying = stance.mode == boat::crew_mode::fallen;
    crew_bodies[0] = actor && !lying ? &actor : nullptr;
    loose_bodies[0] = part<physical_body>(cargo).handle;
    return {crew_bodies, loose_bodies, boat::crew_walker::limbs(*doll, stance)};
  }

  boat::crew_walker::context walking() {
    return {space, stepping, registry, *hull, water, part<cabin_clock>(boat).tick};
  }


  optic_mounts mounts() const {
    const auto& head = set.devices[size_t(boat::device::head)];
    const auto& post = set.devices[size_t(boat::device::optics)];
    if (!head || !post)
      error{}("submarine_coop boat '{}': the optics need the external head and the optics post among the equipment", set.name);
    const auto over = post->model.centre;
    return {to_cabin(head->model.centre), to_cabin(Vec3(over.GetX(), outer_high.GetY() + periscope_rise, over.GetZ()))};
  }

  // The components of one crew member, taken once per tick: the systems below get them instead of looking them up.
  struct crew_parts {
    crew_body& body;
    crew_post& post;
    crew_motion& moving;
    crew_work& work;
    crew_pockets& pockets;
    crew_stance& stance;
    crew_pressure& pressure;
  };

  crew_parts member(const entityid_t id) {
    return {part<crew_body>(id), part<crew_post>(id), part<crew_motion>(id), part<crew_work>(id), part<crew_pockets>(id),
            part<crew_stance>(id), part<crew_pressure>(id)};
  }

  bool lying(const crew_parts& member) const { return member.stance.mode == boat::crew_mode::fallen; }
  Vec3 feet_of(const crew_parts& member) const { return boat::crew_walker::feet(physics, actor, *doll, member.stance); }

  crew_view rules(const crew_parts& member) const {
    return {member.post.focused, member.post.remote, member.work, member.pockets.items, member.pressure.suit,
            uint32_t(set.suits.size())};
  }

  void board(const actor_pose& pose) {
    actor = kinesis::character(space, walker.character("submarine crew", nullptr), glm_vec(to_set(pose.feet)),
                               glm::quat::wxyz(1, 0, 0, 0), stepping);
    actor->SetLinearVelocity(to_set(pose.velocity));
    const auto boarded = member(crew);
    boarded.moving.locomotion = horizontal(pose.velocity);
    boarded.moving.slip = glm::vec3(0);
    boarded.moving.fall_speed = pose.velocity.y;
    boarded.stance = {};
    boarded.stance.climb = pose.velocity.y;
    boarded.body.heading = pose.heading;
    boarded.body.pitch = pose.pitch;
    boarded.body.aboard = true;
    // Boarding under something lower than the standing body (the dock collar's lintel), the crew member crouches.
    if (hull) walker.board(actor, boarded.stance, walking());
  }

  JPH::BodyInterface& bodies() { return physics.GetBodyInterface(); }

  // Queues a body and publishes it at once: the cabin adds its loose bodies one by one, between steps.
  kinesis::body_handle admit(const kinesis::body_desc& desc, const std::string_view what) {
    const auto admitted = registry.queue(desc);
    const auto status = admitted.status == kinesis::body_status::ok ? registry.publish() : admitted.status;
    if (status != kinesis::body_status::ok)
      error{}("submarine_coop interior: {} found no place among {} bodies of the cabin (status {})", what,
              registry.capacity(), int(status));
    return admitted.handle;
  }

  void release(kinesis::body_handle& handle, const std::string_view what) {
    if (registry.remove(handle) != kinesis::body_status::ok) error{}("submarine_coop interior: {} has no body to remove", what);
    handle = {};
  }

  JPH::BodyID jolt_body(const kinesis::body_handle handle) const { return kinesis::jolt::to_jolt(registry.id(handle)); }

  // In the cabin's axes; the ray runs over the set's bodies.
  float clear_distance(const glm::vec3 eye, const glm::vec3 direction, const float limit) const {
    JPH::RayCastResult hit;
    const JPH::RRayCast ray(to_set(eye), to_set(direction * limit));
    // The crew member's own limbs do not hide what the eye in the doll's head looks at.
    struct except_doll final : JPH::ObjectLayerFilter {
      bool ShouldCollide(const JPH::ObjectLayer layer) const override { return layer != boat::doll_layer; }
    } filter;
    if (physics.GetNarrowPhaseQuery().CastRay(ray, hit, {}, filter)) return limit * hit.mFraction;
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
    if (input.leave ||
        (post.focused == station_id::rail && glm::length(motion.frame_delta(body.feet, glm::vec3(0))) > rail_release))
      release_station(member);
    if (post.focused == station_id::none || post.focused == station_id::rail) {
      body.heading = std::remainder(body.heading + input.turn_delta, 2 * pi);
      body.pitch = std::clamp(body.pitch + input.pitch_delta, -1.43f, 1.43f);
    }
    if (post.focused == station_id::rail) member.moving.locomotion = member.moving.slip = glm::vec3(0);
  }

  // The crew member focuses on a post with use, or turns a door or a deck sheet under the eye. At a reachable post the
  // commands of the console apply.
  void operate(const crew_parts& member, const actor_input& input, const std::span<const command> commands) {
    auto& post = member.post;
    if (input.use && post.focused == station_id::none && post.aimed_at != station_id::none) {
      if (post.aimed_at == station_id::airlock) return;
      post.focused = post.aimed_at;
      member.moving.work_feet = member.body.feet;
      if (!can_work(member)) release_station(member);
      return;
    }
    if (input.use && post.focused == station_id::none && post.structure) {
      const auto item = *post.structure;
      auto& controls = part<water_controls>(boat);
      if (item.kind == boat::target_kind::device) {
        use_device(boat::device(item.index), controls);
        return;
      }
      const bool turned =
        item.kind == boat::target_kind::door ?
          hull->toggle_opening(structure(), boat::passage(item.index), around(),
                               water.lock(controls, part<airlock_system>(boat).latched)) :
        item.kind == boat::target_kind::panel ? hull->turn_sheet(structure(), item.index, around()) : false;
      if (turned) ++version;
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

  // `E` on the boat's equipment: the plant on and off (ship.h, power), the pump switch, and the dive lock's fill or drain
  // while both its doors are shut.
  void use_device(const boat::device which, boat::water_controls& controls) {
    const auto& open = part<boat_openings>(boat).open;
    switch (which) {
      case boat::device::reactor: switch_reactor(ship(), !part<power_system>(boat).reactor, motion); break;
      case boat::device::pump: controls.pump = !controls.pump; break;
      case boat::device::dive_cycle:
        if (set.wet_lock && !open[size_t(set.wet_lock->inner)] && !open[size_t(set.wet_lock->outer)])
          controls.fill = !controls.fill;
        break;
      default: break;
    }
  }

  // The pressure at the chest (of the doll lying, the swimmer's centre) past the worn suit's limit for half a second puts
  // the crew member out of action (PHY05): the body falls as the doll and does not rise, no work from then on.
  void feel_pressure(const crew_parts& member) const {
    auto& pressure = member.pressure;
    const auto chest = boat::crew_walker::chest(physics, actor, *doll, member.stance);
    if (water.pressure(water.where(chest), chest.GetY()) > boat::pressure_limit(set, pressure)) {
      pressure.exposure += tick_seconds;
      if (pressure.exposure > exposure_limit_s) pressure.disabled = true;
    } else {
      pressure.exposure = 0;
    }
    if (pressure.disabled) release_station(member);
  }

  // The velocity of the body: the doll's pelvis lying, the character otherwise.
  Vec3 body_velocity(const crew_parts& member) const {
    return lying(member) ? physics.GetBodyInterface().GetLinearVelocity(doll->GetBodyID(int(boat::limb::pelvis))) :
                           actor->GetLinearVelocity();
  }

  // The PHY05 walk, fall and swim (boat_crew.h) in the set's axes, carried by the slip after the hull's jolts: a change in
  // the hull's world velocity is felt in the opposite direction, and floor grip absorbs small changes before the slide
  // begins. The lying doll takes the whole jolt on its limbs, like the crate. A swimmer goes where the eye looks, up with
  // the jump key and down with the crouch key held.
  void move(const crew_parts& member, const actor_input& input) {
    const auto& body = member.body;
    auto& moving = member.moving;
    auto& stance = member.stance;
    const auto ahead = heading_direction(body.heading);
    auto requested = ahead * input.forward + starboard_of(ahead) * input.right;
    if (stance.wet && !lying(member)) {
      requested = body.view_direction * input.forward + starboard_of(ahead) * input.right +
                  glm::vec3(0, (input.rise ? 1.0f : 0.0f) - (input.crouch ? 1.0f : 0.0f), 0);
    }
    auto direction = to_set(requested);
    // On a ladder the walk climbs where the eye looks: up when looking up.
    if (!lying(member) && hull->ladder_at(Vec3(actor->GetPosition())) != nullptr)
      direction.SetY(input.forward * (body.pitch >= 0 ? 1.0f : -1.0f));

    const auto centre = body.feet + glm::vec3(0, body_middle, 0);
    const auto shift = motion.frame_delta(centre, to_cabin(body_velocity(member)));
    const auto delta = member.post.focused == station_id::rail ? glm::vec3(0) : -shift;
    if (lying(member)) {
      for (const auto limb : doll->GetBodyIDs()) bodies().AddLinearVelocity(limb, to_set(delta));
      moving.slip = glm::vec3(0);
    } else {
      moving.slip = approach(moving.slip + horizontal(delta), glm::vec3(0),
                             (actor.grounded() ? grip_grounded : grip_airborne) * tick_seconds);
      stance.climb += delta.y;
    }
    const std::array pushed{part<physical_body>(cargo).handle};
    // In the water the crouch key sinks the swimmer and does not crouch the walk.
    const bool crouch = input.crouch && !stance.wet;
    walker.step(actor, *doll, stance, {direction, to_set(moving.slip), crouch, input.jump, input.fall}, pushed,
                member.pressure.disabled, walking());
    if (lying(member) && member.post.focused != station_id::none) release_station(member);
    const auto velocity = to_cabin(body_velocity(member));
    moving.locomotion = horizontal(velocity) - moving.slip;
    moving.fall_speed = velocity.y;
  }

  // Loose bodies feel the hull's jolts as a force in the opposite direction, and the water: jets carry them, the water
  // brakes them, a crate sinks.
  void push_cargo() {
    for (const auto [id, load, attached] : ecs.view<cargo_body, physical_body>()) {
      static_cast<void>(id);
      static_cast<void>(load);
      if (!attached->handle) continue;
      const auto body = jolt_body(attached->handle);
      const auto centre = Vec3(bodies().GetCenterOfMassPosition(body));
      const auto velocity = bodies().GetLinearVelocity(body);
      const auto delta = -motion.frame_delta(to_cabin(centre), to_cabin(velocity));
      if (delta != glm::vec3(0)) bodies().AddForce(body, to_set(delta) * (crate_mass_kg / tick_seconds));
      const auto carried = water.push(centre, velocity, crate_half.x, crate_mass_kg, true, physics.GetGravity());
      if (!carried.IsNearZero(1e-8f)) bodies().AddLinearVelocity(body, carried);
    }
  }

  void drop_lost_cargo() {
    const auto margin = Vec3::sReplicate(cargo_lost_margin);
    for (const auto [id, load, attached] : ecs.view<cargo_body, physical_body>()) {
      static_cast<void>(id);
      static_cast<void>(load);
      if (!attached->handle) continue;
      const auto at = Vec3(bodies().GetPosition(jolt_body(attached->handle)));
      if (Vec3::sLess(at, outer_low - margin).TestAnyXYZTrue() || Vec3::sGreater(at, outer_high + margin).TestAnyXYZTrue())
        release(attached->handle, "the lost cargo");
    }
  }

  // Reads the bodies back into the components after the physics step.
  void sense_crew(const crew_parts& member) {
    auto& body = member.body;
    body.feet = to_cabin(feet_of(member));
    body.grounded = !lying(member) && actor.grounded();
    body.eye = to_cabin(boat::crew_walker::eye(physics, actor, *doll, member.stance));
    const float level = std::cos(body.pitch);
    body.view_direction = {level * std::cos(body.heading), std::sin(body.pitch), level * std::sin(body.heading)};
    member.post.aimed_at = aimed_at(body.eye, body.view_direction);
    member.post.structure.reset();
    if (member.post.aimed_at != station_id::none) return;
    const auto found = hull->aim(structure(), to_set(body.eye), to_set(body.view_direction), false);
    const auto water_control = [&](const boat::target item) {
      return item.kind == boat::target_kind::device &&
             (boat::device(item.index) == boat::device::pump || boat::device(item.index) == boat::device::dive_cycle ||
              boat::device(item.index) == boat::device::reactor);
    };
    if (found && (found->kind == boat::target_kind::door || found->kind == boat::target_kind::panel || water_control(*found)))
      member.post.structure = found;
  }

  void sense_cargo() {
    for (const auto [id, load, attached] : ecs.view<cargo_body, physical_body>()) {
      static_cast<void>(id);
      load->aboard = bool(attached->handle);
      if (!load->aboard) continue;
      const auto body = jolt_body(attached->handle);
      const auto rotation = bodies().GetRotation(body);
      load->centre = to_cabin(Vec3(bodies().GetPosition(body)));
      load->rotation = cabin_from_set(glm::quat::wxyz(rotation.GetW(), rotation.GetX(), rotation.GetY(), rotation.GetZ()));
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
    state.suit = shown.pressure.suit;
    published.crouched = shown.stance.low;
    auto& figure = published.figure;
    figure.mode = shown.stance.mode;
    figure.swimming = shown.stance.swim;
    figure.force = shown.stance.force;
    if (actor) {
      const auto limbs = walker.pose(physics, actor, *doll, shown.stance);
      for (size_t i = 0; i < limbs.size(); ++i)
        figure.limbs[i] = {cabin_from_set(limbs[i].rotation), cabin_from_set(limbs[i].position)};
    }
    auto& wet = published.water;
    wet.levels.resize(set.compartments.size());
    for (size_t i = 0; i < wet.levels.size(); ++i) wet.levels[i] = water.level(boat::region(i));
    const auto& controls = part<water_controls>(boat);
    wet.pump = controls.pump;
    wet.fill = controls.fill;
    wet.disabled = shown.pressure.disabled;
    wet.limit = boat::pressure_limit(set, shown.pressure);
    wet.sea_depth = water.sea_level();
    if (actor) {
      const auto feet = feet_of(shown);
      const auto room = water.where(feet + Vec3(0, ground_probe_rise, 0));
      wet.room = set.region_name(room);
      wet.level = room == boat::region::outside ? water.sea_level() - feet.GetY() : water.level(room);
      const auto chest = boat::crew_walker::chest(physics, actor, *doll, shown.stance);
      wet.pressure = water.pressure(water.where(chest), chest.GetY());
    }
    published.structure_aim = shown.post.structure;
    published.collar.clear();
    if (dock && part<airlock_system>(boat).latched) published.collar = dock_collar(*dock, dock_collar_inside, dock_collar_reach);
    published.lamps.resize(set.indicators.size());
    for (size_t i = 0; i < set.indicators.size(); ++i) published.lamps[i] = running(set.indicators[i].source);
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
    // Water first, as in PHY05: the walk and the pressure see this tick's levels and jets.
    if (water.advance(structure(), waters(), *hull, sea_level(), part<power_system>(boat).reactor)) ++version;
    if (actor) feel_pressure(aboard);
    const bool able = !aboard.pressure.disabled;
    look(aboard, input);
    if (actor) move(aboard, able && aboard.post.focused == station_id::none ? input : actor_input{});
    push_cargo();
    space.step(stepping, tick_seconds, 1);
    // The lying doll rests and rises after the physics step, from where the step left it.
    if (actor) walker.settle(actor, *doll, aboard.stance, aboard.pressure.disabled, walking());
    drop_lost_cargo();
    sense();
    if (actor && able && !lying(aboard) && !input.leave) operate(aboard, input, commands);
    // Without the plant the optics are dark: the view through them closes.
    if (!part<power_system>(boat).reactor) aboard.post.remote = false;
    auto& airlock = part<airlock_system>(boat);
    airlock.hatch_opening = set.dock_lock && part<boat_openings>(boat).open[size_t(set.dock_lock->outer)] ? 1.0f : 0.0f;
    advance(ship());
    project();
  }
};

std::optional<dock_hatch> dock_hatch_of(const boat::boat_layout& set) {
  if (!set.dock_lock) return std::nullopt;
  const auto& door = set.passages[size_t(set.dock_lock->outer)];
  if (door.normal == boat::axis::y)
    error{}("submarine_coop boat '{}': the dock lock's outer hatch '{}' must be in a wall, not a floor", set.name, door.id);
  const auto outward = -boat::water_model(set).into_a(door);
  const auto across = Vec3::sAxisY().Cross(outward);
  return dock_hatch{to_cabin(Vec3(door.centre.GetX(), door.sill(), door.centre.GetZ())), to_cabin(outward), to_cabin(across),
                    door.width / 2, door.clearance, dock_collar_gap};
}

float dock_hatch::past_seam(const glm::vec3 feet) const { return glm::dot(feet - sill, outward) - collar; }

bool dock_hatch::in_collar(const glm::vec3 feet, const float floor_band) const {
  return std::abs(glm::dot(feet - sill, across)) < half_width && std::abs(feet.y - sill.y) < floor_band;
}

std::vector<fixture> dock_collar(const dock_hatch& hatch, const float inside, const float reach, const bool lintel) {
  // Along the hull's outward axis: the floor from `inside` in from the sill to `reach` past the seam; the walls and the
  // lintel from the hull to the seam. The boxes are axis-aligned: the hatch is in a wall along an axis.
  constexpr float floor_half = .12f, wall_half = .06f;
  constexpr uint32_t collar_paint = 0xa7844d, floor_paint = 0x576b67;
  const auto box = [&](const float out_from, const float out_to, const float side, const float side_half, const float low,
                       const float high, const uint32_t paint) {
    const auto centre = hatch.sill + hatch.outward * ((out_from + out_to) / 2) + hatch.across * side +
                        glm::vec3(0, (low + high) / 2, 0);
    const auto half = glm::abs(hatch.outward) * ((out_to - out_from) / 2) + glm::abs(hatch.across) * side_half +
                      glm::vec3(0, (high - low) / 2, 0);
    return fixture{centre, half, paint};
  };
  const float side = hatch.half_width + wall_half;
  std::vector<fixture> boxes{box(-inside, hatch.collar + reach, 0, hatch.half_width + 2 * wall_half, -2 * floor_half, 0, floor_paint),
                             box(0, hatch.collar, side, wall_half, 0, hatch.clearance, collar_paint),
                             box(0, hatch.collar, -side, wall_half, 0, hatch.clearance, collar_paint)};
  if (lintel)
    boxes.push_back(box(0, hatch.collar, 0, side + wall_half, hatch.clearance, hatch.clearance + 2 * wall_half, collar_paint));
  return boxes;
}

cabin::cabin(const kinesis::runtime&, devils_engine::aesthetics::world& ecs, const entityid_t boat,
             const boat::boat_layout& set, const cabin_motion& initial, const float cargo_friction)
  : world_(std::make_unique<world>(ecs, boat, set, initial, cargo_friction)) {}
cabin::~cabin() = default;
void cabin::step(const actor_input& input, const std::span<const command> commands, const cabin_motion& motion) {
  world_->step(input, commands, motion);
}
std::span<const command> cabin::outside() const noexcept { return world_->outside; }
void cabin::show_dock(const dock_panel dock) {
  world_->part<airlock_system>(world_->boat).docking = dock;
  world_->project();
}
const std::optional<dock_hatch>& cabin::dock() const { return world_->dock; }
bool cabin::latch_dock(const bool latched) {
  const bool done = world_->latch(latched);
  world_->project();
  return done;
}
void cabin::strike(const std::string_view profile, const glm::vec3 point, const glm::vec3 direction, const uint32_t seed) {
  auto& w = *world_;
  const auto& profiles = w.set.profiles;
  const auto found = std::ranges::find(profiles, profile, &boat::impact_profile::id);
  if (found == profiles.end())
    error{}("submarine_coop boat '{}': no impact profile '{}' for a blow from outside", w.set.name, profile);
  boat::plating_hit hit;
  hit.at = to_set(point);
  hit.profile = size_t(found - profiles.begin());
  hit.seed = seed;
  hit.direction = to_set(direction);
  w.hull->strike(w.structure(), hit);
  ++w.version;
  w.project();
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
actor_pose cabin::actor() const {
  if (!world_->actor) error{}("submarine_coop interior tick {}: actor pose requested while nobody is aboard", world_->published.tick);
  const auto& state = world_->published;
  const auto aboard = world_->member(world_->crew);
  return {state.crew.feet, to_cabin(world_->body_velocity(aboard)), state.crew.heading, state.crew.pitch};
}
void cabin::leave_actor() {
  boat::crew_walker::leave(*world_->doll, world_->part<crew_stance>(world_->crew));
  world_->actor.reset();
  world_->release_station(world_->member(world_->crew));
  world_->part<crew_body>(world_->crew).aboard = false;
  world_->part<crew_post>(world_->crew).aimed_at = station_id::none;
  world_->part<crew_post>(world_->crew).structure.reset();
  world_->project();
}
void cabin::board_actor(const actor_pose& pose) {
  world_->board(pose);
  world_->sense();
  world_->project();
}
const cabin_state& cabin::state() const noexcept { return world_->published; }
structure_view cabin::structure() const {
  const auto& w = *world_;
  return {w.set, w.part<hull_plating>(w.boat), w.part<hull_casing>(w.boat), w.part<boat_openings>(w.boat),
          w.part<deck_sheets>(w.boat), w.water, w.version};
}
entityid_t cabin::crew() const noexcept { return world_->crew; }
entityid_t cabin::cargo() const noexcept { return world_->cargo; }

}
