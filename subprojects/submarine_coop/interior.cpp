#include "interior.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <vector>

#include <Jolt/Jolt.h>
#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Body/BodyFilter.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayerInterfaceTable.h>
#include <Jolt/Physics/Collision/BroadPhase/ObjectVsBroadPhaseLayerFilterTable.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/ObjectLayerPairFilterTable.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/PhysicsSystem.h>

#include "devils_engine/utils/error.h"

namespace submarine_coop::interior {
namespace {

using devils_engine::utils::error;
using JPH::Vec3;
using JPH::Quat;
constexpr JPH::ObjectLayer wall_layer = 0;
constexpr JPH::ObjectLayer cargo_layer = 1;
constexpr JPH::ObjectLayer actor_layer = 2;
constexpr uint32_t body_budget = 48;
constexpr float crate_mass_kg = 16;
constexpr float actor_radius = .29f;
constexpr float actor_cylinder = .58f;
constexpr float reach_metres = 1.65f;
constexpr float pi = std::numbers::pi_v<float>;

const glm::vec3 crate_half{.36f, .36f, .36f};
const glm::vec3 spawn_feet{-4.0f, .025f, 0};
const glm::vec3 spawn_crate{.58f, .38f, .05f};

// Hull's forward axis is +X. Floor level is Y = 0.
const std::array<fixture, 25> room{{
  {{0, -.12f, 0}, {4.8f, .12f, 1.90f}, 0x485761},
  {{0, 2.69f, 0}, {4.8f, .09f, 1.90f}, 0x293942, true},
  {{0, 1.3f, -1.89f}, {4.8f, 1.30f, .14f}, 0x365661},
  {{-4.51f, 1.3f, 1.89f}, {.29f, 1.30f, .14f}, 0x365661},
  {{1.05f, 1.3f, 1.89f}, {3.75f, 1.30f, .14f}, 0x365661},
  {{airlock::x, 2.375f, 1.89f}, {airlock::half_width, .225f, .14f}, 0x365661},
  {{-4.88f, 1.3f, 0}, {.12f, 1.30f, 1.89f}, 0x34464e},
  {{4.88f, 1.3f, 0}, {.12f, 1.30f, 1.89f}, 0x34464e},
  {{-1.45f, 1.3f, -1.39f}, {.13f, 1.30f, .49f}, 0x587984},
  {{-1.45f, 1.3f, 1.39f}, {.13f, 1.30f, .49f}, 0x587984},
  {{-1.45f, 2.44f, 0}, {.13f, .16f, .90f}, 0x587984},
  {{-3.10f, .55f, -1.54f}, {1.03f, .55f, .21f}, 0x46616b},
  {{3.63f, .57f, -.48f}, {.32f, .57f, .75f}, 0x2b414c},
  {{3.59f, 1.50f, -.15f}, {.35f, .478f, 1.17f}, 0x4a636b},
  {{-1.619f, 1.15f, .82f}, {.034f, .034f, .15f}, 0xcda357},
  {{1.30f, .43f, -1.49f}, {.72f, .43f, .26f}, 0x3d5660},
  {{-1.65f, 1.63f, 1.34f}, {.086f, .37f, .39f}, 0x3f4946},
  {{1.47f, 1.61f, 1.655f}, {.76f, .51f, .095f}, 0x384449},
  airlock::flange[0], airlock::flange[1], airlock::flange[2], airlock::flange[3],
  airlock::station_floor,
  airlock::station_frame[0], airlock::station_frame[1],
}};

Vec3 fp(const glm::vec3 p) { return {p.x, p.y, p.z}; }
glm::vec3 glm_vec(const Vec3 p) { return {p.GetX(), p.GetY(), p.GetZ()}; }

Vec3 approach(const Vec3 value, const Vec3 target, const float step) {
  const auto delta = target - value;
  const float length = delta.Length();
  return length <= step ? target : value + delta * (step / length);
}

bool grounded(const JPH::CharacterVirtual& actor) {
  return actor.GetGroundState() == JPH::CharacterBase::EGroundState::OnGround;
}

JPH::RefConst<JPH::Shape> capsule_at_feet(const float radius, const float cylinder, const float centre) {
  const JPH::RotatedTranslatedShapeSettings settings(
      Vec3(0, centre, 0), Quat::sIdentity(), new JPH::CapsuleShape(cylinder, radius));
  const auto shape = settings.Create();
  if (shape.HasError()) error{}("submarine_coop interior actor capsule: {}", shape.GetError().c_str());
  return shape.Get();
}

}

std::span<const fixture> fixtures() { return room; }
glm::vec3 cargo_half_extent() { return crate_half; }

struct cabin::world {
  JPH::BroadPhaseLayerInterfaceTable broad{3, 2};
  JPH::ObjectLayerPairFilterTable pairs{3};
  std::unique_ptr<JPH::ObjectVsBroadPhaseLayerFilterTable> broad_filter;
  JPH::PhysicsSystem physics;
  JPH::JobSystemSingleThreaded jobs{JPH::cMaxPhysicsJobs};
  JPH::TempAllocatorImpl scratch{2 * 1024 * 1024};
  std::array<JPH::BodyID, room.size()> fixed_ids;
  JPH::BodyID crate;
  JPH::BodyID hatch;
  JPH::Ref<JPH::CharacterVirtual> actor;
  Vec3 locomotion = Vec3::sZero();
  Vec3 slip = Vec3::sZero();
  float fall_speed = 0;
  glm::vec3 work_feet{0.0f};
  cabin_state published;
  std::vector<command> outside;

  explicit world(const cabin_motion& initial, const float cargo_friction) {
    broad.MapObjectToBroadPhaseLayer(wall_layer, JPH::BroadPhaseLayer(0));
    broad.MapObjectToBroadPhaseLayer(cargo_layer, JPH::BroadPhaseLayer(1));
    broad.MapObjectToBroadPhaseLayer(actor_layer, JPH::BroadPhaseLayer(1));
    pairs.EnableCollision(wall_layer, cargo_layer);
    pairs.EnableCollision(wall_layer, actor_layer);
    pairs.EnableCollision(cargo_layer, actor_layer);
    broad_filter = std::make_unique<JPH::ObjectVsBroadPhaseLayerFilterTable>(broad, 2, pairs, 3);
    physics.Init(body_budget, 0, 256, 256, broad, *broad_filter, pairs);

    // On constructor failure the physics system owns the body allocations.
    for (size_t i = 0; i < room.size(); ++i) {
      const auto& item = room[i];
      JPH::BodyCreationSettings settings(new JPH::BoxShape(fp(item.half), .012f), fp(item.centre),
                                         Quat::sIdentity(), JPH::EMotionType::Static, wall_layer);
      settings.mFriction = .82f;
      fixed_ids[i] = bodies().CreateAndAddBody(settings, JPH::EActivation::DontActivate);
      if (fixed_ids[i].IsInvalid())
        error{}("submarine_coop interior: fixture {} exhausted {} body slots", i, body_budget);
    }
    JPH::BodyCreationSettings cargo(new JPH::BoxShape(fp(crate_half)), fp(spawn_crate), Quat::sIdentity(),
                                    JPH::EMotionType::Dynamic, cargo_layer);
    cargo.mFriction = cargo_friction;
    cargo.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
    cargo.mMassPropertiesOverride.mMass = crate_mass_kg;
    cargo.mMotionQuality = JPH::EMotionQuality::LinearCast;
    crate = bodies().CreateAndAddBody(cargo, JPH::EActivation::Activate);
    if (crate.IsInvalid()) error{}("submarine_coop interior: cargo exhausted {} body slots", body_budget);
    set_hatch_collider(true);
    published.ship.helm.course = initial.heading;
    board({spawn_feet, glm::vec3(0), 0, 0});
    publish(initial);
  }

  void board(const actor_pose& pose) {

    JPH::CharacterVirtualSettings character;
    character.mShape = capsule_at_feet(actor_radius, actor_cylinder, actor_radius + actor_cylinder);
    character.mInnerBodyShape = capsule_at_feet(.255f, .54f, actor_radius + actor_cylinder);
    character.mInnerBodyLayer = actor_layer;
    character.mCharacterPadding = .018f;
    character.mSupportingVolume = JPH::Plane(Vec3::sAxisY(), -actor_radius);
    character.mMass = 72;
    character.mMaxStrength = 220;
    actor = new JPH::CharacterVirtual(&character, fp(pose.feet), Quat::sIdentity(), 0, &physics);
    if (actor->GetInnerBodyID().IsInvalid()) error{}("submarine_coop interior: actor exhausted {} body slots", body_budget);
    actor->RefreshContacts(physics.GetDefaultBroadPhaseLayerFilter(actor_layer),
                           physics.GetDefaultLayerFilter(actor_layer), {}, {}, scratch);
    actor->SetLinearVelocity(fp(pose.velocity));
    locomotion = Vec3(pose.velocity.x, 0, pose.velocity.z);
    slip = Vec3::sZero();
    fall_speed = pose.velocity.y;
    published.crew.heading = pose.heading;
    published.crew.pitch = pose.pitch;
    published.crew.aboard = true;
  }

  ~world() {
    actor = nullptr;
    for (const auto id : fixed_ids) remove(id);
    remove(crate);
    if (!hatch.IsInvalid()) remove(hatch);
  }

  JPH::BodyInterface& bodies() { return physics.GetBodyInterface(); }

  void remove(const JPH::BodyID id) {
    bodies().RemoveBody(id);
    bodies().DestroyBody(id);
  }

  void set_hatch_collider(const bool closed) {
    if (closed == !hatch.IsInvalid()) return;
    if (!closed) {
      remove(hatch);
      hatch = {};
      return;
    }
    const auto& door = airlock::shutter;
    const JPH::BodyCreationSettings settings(new JPH::BoxShape(fp(door.half), .012f), fp(door.centre),
                                             Quat::sIdentity(), JPH::EMotionType::Static, wall_layer);
    hatch = bodies().CreateAndAddBody(settings, JPH::EActivation::DontActivate);
    if (hatch.IsInvalid()) error{}("submarine_coop interior: airlock shutter exhausted {} body slots", body_budget);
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
      const auto distance = station.distance(eye, direction);
      if (distance && *distance <= nearest) {
        nearest = *distance;
        found = station.id;
      }
    }
    return found;
  }

  bool can_work() const {
    const auto& crew = published.crew;
    const auto& face = station_surface(crew.focused);
    const auto to_station = face.point(glm::vec2(.5f)) - crew.eye;
    const auto range = glm::length(to_station);
    return crew.grounded && glm::distance(work_feet, crew.feet) <= .52f &&
           glm::dot(to_station, face.normal()) < -.05f && range <= reach_metres + .14f &&
           clear_distance(crew.eye, to_station / range, range) >= range - .003f;
  }

  void release_station() {
    published.crew.focused = station_id::none;
    published.crew.remote = false;
    cancel_work(published.crew);
  }

  // The crew member focuses on a post with use. At a reachable post the commands of the console apply.
  void operate(const actor_input& input, const std::span<const command> commands, const cabin_motion& motion) {
    auto& crew = published.crew;
    if (input.use && crew.focused == station_id::none && crew.aimed_at != station_id::none) {
      if (crew.aimed_at == station_id::airlock) return;
      crew.focused = crew.aimed_at;
      work_feet = crew.feet;
      if (!can_work()) release_station();
      return;
    }
    if (crew.focused == station_id::none) return;
    if (!can_work()) {
      release_station();
      return;
    }
    if (crew.focused == station_id::breaker) advance_work(published.ship, crew);
    for (const auto& order : commands) {
      if (apply(published.ship, crew, order, motion) == command_result::outside) outside.push_back(order);
    }
  }

  void move(const actor_input& input, const cabin_motion& motion) {
    const auto facing = Quat::sRotation(Vec3::sAxisY(), -published.crew.heading);
    const auto requested = facing * Vec3(input.forward, 0, input.right);
    const auto desired = requested * (2.65f / std::max(1.0f, requested.Length()));
    locomotion = approach(locomotion, desired, 15 * tick_seconds);

    const auto gravity = physics.GetGravity();
    if (grounded(*actor)) {
      actor->UpdateGroundVelocity();
      fall_speed = actor->GetGroundVelocity().GetY();
    }
    fall_speed += gravity.GetY() * tick_seconds;

    // A change in the hull's world velocity is perceived in the opposite direction.
    // Floor grip absorbs small changes before the actor begins to slide.
    const auto actor_centre = published.crew.feet + glm::vec3(0, actor_radius + actor_cylinder, 0);
    const auto shift = motion.frame_delta(actor_centre, glm_vec(actor->GetLinearVelocity()));
    const auto delta = published.crew.focused == station_id::rail ? Vec3::sZero() : -fp(shift);
    const auto horizontal = Vec3(delta.GetX(), 0, delta.GetZ());
    slip = approach(slip + horizontal, Vec3::sZero(), (grounded(*actor) ? 5.2f : .3f) * tick_seconds);
    fall_speed += delta.GetY();
    actor->SetLinearVelocity(locomotion + slip + Vec3(0, fall_speed, 0));
    JPH::CharacterVirtual::ExtendedUpdateSettings step;
    step.mWalkStairsStepUp = Vec3::sZero();
    step.mStickToFloorStepDown = Vec3(0, -.25f, 0);
    actor->ExtendedUpdate(tick_seconds, gravity, step,
      physics.GetDefaultBroadPhaseLayerFilter(actor_layer), physics.GetDefaultLayerFilter(actor_layer),
      {}, {}, scratch);
    fall_speed = actor->GetLinearVelocity().GetY();

  }

  void publish(const cabin_motion& motion) {
    if (actor) {
      auto& crew = published.crew;
      crew.feet = glm_vec(actor->GetPosition());
      crew.grounded = grounded(*actor);
      crew.eye = crew.feet + glm::vec3(0, 1.59f, 0);
      const float horizontal = std::cos(crew.pitch);
      crew.view_direction = {horizontal * std::cos(crew.heading), std::sin(crew.pitch), horizontal * std::sin(crew.heading)};
      crew.aimed_at = aimed_at(crew.eye, crew.view_direction);
    }
    const auto rotation = bodies().GetRotation(crate);
    published.cargo_centre = glm_vec(bodies().GetPosition(crate));
    published.cargo_rotation = {rotation.GetW(), rotation.GetX(), rotation.GetY(), rotation.GetZ()};
    published.cargo_velocity = glm_vec(bodies().GetLinearVelocity(crate));
    published.motion = motion;
    arrive(published.ship.helm, motion);
  }

  void step(const actor_input& input, const std::span<const command> commands, const cabin_motion& motion) {
    ++published.tick;
    outside.clear();
    auto& crew = published.crew;
    if (input.leave || (crew.focused == station_id::rail &&
        glm::length(motion.frame_delta(crew.feet, glm::vec3(0))) > .65f))
      release_station();
    const bool free = crew.focused == station_id::none;
    if (free || crew.focused == station_id::rail) {
      crew.heading = std::remainder(crew.heading + input.turn_delta, 2 * pi);
      crew.pitch = std::clamp(crew.pitch + input.pitch_delta, -1.43f, 1.43f);
    }
    if (crew.focused == station_id::rail) locomotion = slip = Vec3::sZero();
    if (actor) move(free ? input : actor_input{}, motion);
    const auto cargo_delta = -fp(motion.frame_delta(glm_vec(Vec3(bodies().GetCenterOfMassPosition(crate))),
                                                   glm_vec(bodies().GetLinearVelocity(crate))));
    if (!cargo_delta.IsNearZero()) bodies().AddForce(crate, cargo_delta * (crate_mass_kg / tick_seconds));
    const auto result = physics.Update(tick_seconds, 1, &scratch, &jobs);
    if (result != JPH::EPhysicsUpdateError::None)
      error{}("submarine_coop interior tick {}: Jolt update flags {}", published.tick, uint32_t(result));
    publish(motion);
    if (actor && !input.leave) operate(input, commands, motion);
    advance(published.ship);
  }
};

cabin::cabin(const jolt_runtime&, const cabin_motion& initial, const float cargo_friction)
  : world_(std::make_unique<world>(initial, cargo_friction)) {}
cabin::~cabin() = default;
void cabin::step(const actor_input& input, const std::span<const command> commands, const cabin_motion& motion) {
  world_->step(input, commands, motion);
}
std::span<const command> cabin::outside() const noexcept { return world_->outside; }
void cabin::show_dock(const dock_panel dock) { world_->published.ship.airlock.docking = dock; }
void cabin::mark_port(const glm::dvec3 position) {
  auto& sonar = world_->published.ship.sonar;
  sonar.mark = navigation_mark{position, "PORT"};
  sonar.target_y = position.y;
}
void cabin::secure_helm() {
  auto& state = world_->published;
  heave_to(state.ship.helm, state.motion);
}
void cabin::update_hatch(const bool open) {
  auto& opening = world_->published.ship.airlock.hatch_opening;
  opening = std::clamp(opening + (open ? .046f : -.046f), 0.0f, 1.0f);
  world_->set_hatch_collider(opening < 1);
}
actor_pose cabin::actor() const {
  if (!world_->actor) error{}("submarine_coop interior tick {}: actor pose requested while nobody is aboard", world_->published.tick);
  const auto& state = world_->published;
  return {state.crew.feet, glm_vec(world_->actor->GetLinearVelocity()), state.crew.heading, state.crew.pitch};
}
void cabin::leave_actor() {
  world_->actor = nullptr;
  world_->release_station();
  world_->published.crew.aboard = false;
  world_->published.crew.aimed_at = station_id::none;
}
void cabin::board_actor(const actor_pose& pose) {
  world_->board(pose);
  world_->publish(world_->published.motion);
}
const cabin_state& cabin::state() const noexcept { return world_->published; }

}
