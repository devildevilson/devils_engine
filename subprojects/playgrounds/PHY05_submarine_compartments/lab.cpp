#include "lab.h"

#include <Jolt/Core/Factory.h>
#include <Jolt/Core/JobSystemSingleThreaded.h>
#include <Jolt/Core/TempAllocator.h>
#include <Jolt/Physics/Body/BodyCreationSettings.h>
#include <Jolt/Physics/Character/CharacterVirtual.h>
#include <Jolt/Physics/Collision/RayCast.h>
#include <Jolt/Physics/Collision/CastResult.h>
#include <Jolt/Physics/Collision/BroadPhase/BroadPhaseLayerInterfaceTable.h>
#include <Jolt/Physics/Collision/BroadPhase/ObjectVsBroadPhaseLayerFilterTable.h>
#include <Jolt/Physics/Collision/ObjectLayerPairFilterTable.h>
#include <Jolt/Physics/Collision/Shape/BoxShape.h>
#include <Jolt/Physics/Collision/Shape/CapsuleShape.h>
#include <Jolt/Physics/Collision/Shape/MeshShape.h>
#include <Jolt/Physics/Collision/Shape/RotatedTranslatedShape.h>
#include <Jolt/Physics/PhysicsSystem.h>
#include <Jolt/RegisterTypes.h>

#include <algorithm>
#include <cmath>
#include <iostream>
#include <numbers>
#include <vector>

#include "devils_engine/utils/error.h"

namespace devils_engine::phy05 {
namespace {

constexpr float pi = std::numbers::pi_v<float>;
constexpr float actor_radius = .28f;
constexpr float standing_height = 1.76f;
constexpr float crouch_height = .99f;
constexpr float seal_tolerance = .05f;
constexpr JPH::ObjectLayer fixture_layer = 0;
constexpr JPH::ObjectLayer cargo_layer = 1;
using JPH::RVec3;

constexpr std::array leak_rate{0.0f, .20f, .60f, 1.55f};
constexpr std::array damage_colors{0u, 0xdcb965u, 0xe38148u, 0xe45843u};

JPH::RefConst<JPH::Shape> capsule(const float height) {
  const float half_height = height / 2;
  return new JPH::RotatedTranslatedShape(Vec3(0, half_height, 0), Quat::sIdentity(),
    new JPH::CapsuleShape(half_height - actor_radius, actor_radius));
}

bool overlap(const Vec3 a, const Vec3 a_half, const Vec3 b, const Vec3 b_half) {
  const Vec3 distance = (a - b).Abs();
  const Vec3 limit = a_half + b_half;
  return distance.GetX() < limit.GetX() && distance.GetY() < limit.GetY() && distance.GetZ() < limit.GetZ();
}

}

runtime::runtime() {
  if (JPH::Factory::sInstance) utils::error{}("PHY05: Jolt factory already exists");
  JPH::RegisterDefaultAllocator();
  JPH::Factory::sInstance = new JPH::Factory;
  JPH::RegisterTypes();
}

runtime::~runtime() {
  JPH::UnregisterTypes();
  delete JPH::Factory::sInstance;
  JPH::Factory::sInstance = nullptr;
}

struct lab::world {
  const boat_layout& layout;
  JPH::BroadPhaseLayerInterfaceTable broad{2, 1};
  JPH::ObjectLayerPairFilterTable pairs{2};
  std::unique_ptr<JPH::ObjectVsBroadPhaseLayerFilterTable> layers;
  JPH::PhysicsSystem physics;
  JPH::TempAllocatorImpl scratch{2 * 1024 * 1024};
  JPH::JobSystemSingleThreaded jobs{JPH::cMaxPhysicsJobs};
  std::vector<JPH::BodyID> fixed;
  std::vector<JPH::BodyID> shutters;
  std::vector<std::vector<JPH::BodyID>> aperture_bodies;
  JPH::BodyID cargo_id;
  JPH::RefConst<JPH::Shape> standing = capsule(standing_height);
  JPH::RefConst<JPH::Shape> crouching = capsule(crouch_height);
  JPH::Ref<JPH::CharacterVirtual> actor;
  std::vector<float> water;
  std::vector<uint8_t> cracks;
  bool low = false;
  bool wet = false;
  bool latched = false;
  bool fill_requested = false;
  bool reactor_on = true;
  bool relay_ok = true;
  bool local_ok = true;
  bool pump_on = true;
  bool head_ok = true;
  bool lamp_on = false;
  float heading = 0;
  float desired_heading = 0;
  uint64_t tick = 0;

  explicit world(const boat_layout& design)
    : layout(design), shutters(layout.passages.size()), aperture_bodies(layout.patches.size()),
      water(layout.compartments.size()), cracks(layout.patches.size()) {
    for (size_t i = 0; i < cracks.size(); ++i) {
      cracks[i] = layout.patches[i].initial_damage;
    }
    const auto working = [&](const device kind) {
      const auto& item = layout.devices[size_t(kind)];
      return !item || !item->initial_fault;
    };
    relay_ok = working(device::relay);
    local_ok = working(device::local);
    head_ok = working(device::head);
    broad.MapObjectToBroadPhaseLayer(fixture_layer, JPH::BroadPhaseLayer(0));
    broad.MapObjectToBroadPhaseLayer(cargo_layer, JPH::BroadPhaseLayer(0));
    pairs.EnableCollision(fixture_layer, cargo_layer);
    pairs.EnableCollision(cargo_layer, cargo_layer);
    layers = std::make_unique<JPH::ObjectVsBroadPhaseLayerFilterTable>(broad, 1, pairs, 2);
    physics.Init(320, 0, 512, 512, broad, *layers, pairs);
    JPH::TriangleList triangles;
    for (const auto& face : layout.shell) {
      for (const auto indices : {std::array{0, 1, 2}, std::array{0, 2, 3}}) {
        const auto a = face[indices[0]], b = face[indices[1]], c = face[indices[2]];
        if ((b - a).Cross(c - a).LengthSq() > .00001f)
          triangles.emplace_back(a, b, c);
      }
    }
    const auto shell = JPH::MeshShapeSettings(triangles).Create();
    if (shell.HasError()) utils::error{}("PHY05: could not build pressure hull: {}", shell.GetError().c_str());
    const auto hull_body = physics.GetBodyInterface().CreateAndAddBody(
      JPH::BodyCreationSettings(shell.Get(), RVec3::sZero(), Quat::sIdentity(), JPH::EMotionType::Static, fixture_layer),
      JPH::EActivation::DontActivate);
    if (hull_body.IsInvalid()) utils::error{}("PHY05: no body slot for pressure hull");
    fixed.push_back(hull_body);
    for (const auto& fixture : layout.fixtures) {
      fixed.push_back(add(fixture));
    }
    for (const auto& item : layout.devices) {
      if (item && item->collision) fixed.push_back(add(item->model));
    }
    for (size_t i = 0; i < layout.passages.size(); ++i) {
      if (!layout.passages[i].open_at_start) shutters[i] = add(layout.passages[i].shutter());
    }
    for (size_t i = 0; i < layout.patches.size(); ++i) {
      const auto& aperture = layout.patches[i].aperture;
      if (aperture) replace_aperture(i, aperture->solid(cracks[i]));
    }
    auto crate = cargo();
    crate.centre = layout.cargo_spawn;
    cargo_id = add(crate, true);
    JPH::CharacterVirtualSettings setting;
    setting.mShape = standing;
    setting.mCharacterPadding = .015f;
    setting.mSupportingVolume = JPH::Plane(Vec3::sAxisY(), -actor_radius);
    setting.mMaxStrength = 220.0f;
    actor = new JPH::CharacterVirtual(&setting, RVec3(layout.spawn), Quat::sIdentity(), 0, &physics);
    actor->RefreshContacts({}, {}, {}, {}, scratch);
  }

  ~world() {
    actor = nullptr;
    for (const auto body : fixed) {
      remove(body);
    }
    for (const auto body : shutters) {
      if (!body.IsInvalid()) remove(body);
    }
    for (const auto& cover : aperture_bodies) {
      for (const auto body : cover) {
        remove(body);
      }
    }
    remove(cargo_id);
  }

  static box cargo() { return {{0, 0, 0}, {.28f, .28f, .28f}, 0xbe8d55}; }

  JPH::BodyID add(const box& shape, const bool dynamic = false) {
    JPH::BodyCreationSettings settings(new JPH::BoxShape(shape.half, .020f), RVec3(shape.centre), shape.rotation,
      dynamic ? JPH::EMotionType::Dynamic : JPH::EMotionType::Static, dynamic ? cargo_layer : fixture_layer);
    settings.mFriction = .52f;
    if (dynamic) {
      settings.mOverrideMassProperties = JPH::EOverrideMassProperties::CalculateInertia;
      settings.mMassPropertiesOverride.mMass = 18.0f;
      settings.mMotionQuality = JPH::EMotionQuality::LinearCast;
    }
    const auto result = physics.GetBodyInterface().CreateAndAddBody(settings, dynamic ? JPH::EActivation::Activate
                                                                                     : JPH::EActivation::DontActivate);
    if (result.IsInvalid()) utils::error{}("PHY05: Jolt body pool exhausted at tick {}", tick);
    return result;
  }

  void remove(const JPH::BodyID body) {
    auto& bodies = physics.GetBodyInterface();
    bodies.RemoveBody(body);
    bodies.DestroyBody(body);
  }

  bool open(const passage which) const { return shutters[size_t(which)].IsInvalid(); }
  float height(const region area) const {
    if (area == region::outside) return layout.outer_water;
    if (size_t(area) >= water.size()) return 0;
    return layout.compartments[size_t(area)].depth_at(water[size_t(area)]);
  }

  bool occupied(const box& shape) const {
    const float half_height = (low ? crouch_height : standing_height) / 2;
    const Vec3 actor_centre = Vec3(actor->GetPosition()) + Vec3(0, half_height, 0);
    if (overlap(shape.centre, shape.half, actor_centre, Vec3(actor_radius, half_height, actor_radius))) return true;
    const auto& bodies = physics.GetBodyInterface();
    const auto crate_centre = Vec3(bodies.GetPosition(cargo_id));
    const auto crate_axes = bodies.GetRotation(cargo_id);
    const auto crate_extent = (crate_axes.RotateAxisX().Abs() + crate_axes.RotateAxisY().Abs() +
      crate_axes.RotateAxisZ().Abs()) * cargo().half.GetX();
    return overlap(shape.centre, shape.half, crate_centre, crate_extent);
  }

  void replace_aperture(const size_t i, const std::span<const box> panels) {
    auto& old = aperture_bodies[i];
    for (const auto body : old) {
      remove(body);
    }
    old.clear();
    for (const auto& panel : panels) {
      old.push_back(add(panel));
    }
  }

  bool set_damage(const size_t i, const uint8_t next) {
    if (const auto& aperture = layout.patches[i].aperture) {
      const auto old_open = aperture->stages[cracks[i]];
      const auto new_open = aperture->stages[next];
      if (old_open.width != new_open.width || old_open.height != new_open.height) {
        const auto solid = aperture->solid(next);
        if (next < cracks[i] && std::ranges::any_of(solid, [&](const box& panel) { return occupied(panel); }))
          return false;
        replace_aperture(i, solid);
      }
    }
    cracks[i] = next;
    return true;
  }

  float inflow(const size_t i) const {
    const auto& target = layout.patches[i];
    if (!target.aperture) return leak_rate[cracks[i]];
    const auto& opening = target.aperture->stages[cracks[i]];
    const auto& room = layout.compartments[size_t(target.owner)];
    if (target.aperture->inset.centre.GetY() - opening.height / 2 >= layout.outer_water ||
        room.floor + height(target.owner) >= layout.outer_water) return 0;
    return opening.inflow;
  }

  bool pass(const passage which) {
    const size_t i = size_t(which);
    const auto shape = layout.passages[i].shutter();
    if (!open(which)) {
      const auto& portal = layout.passages[i];
      if (portal.interlock && open(*portal.interlock)) return false;
      if (portal.require_dry && height(*portal.require_dry) > seal_tolerance) return false;
      if (portal.require_filled && (!fill_requested || height(*portal.require_filled) < layout.outer_water - seal_tolerance))
        return false;
      if ((portal.require_dock && !latched) || (portal.require_draining && fill_requested)) return false;
      remove(shutters[i]);
      shutters[i] = {};
      return true;
    }

    if (occupied(shape)) return false;
    shutters[i] = add(shape);
    return true;
  }

  void exchange(const doorway& door) {
    const auto a = door.a;
    const auto b = door.b;
    if (a == b) return;
    auto& va = water[size_t(a)];
    const float ha = height(a);
    const float hb = height(b);
    const auto& first = layout.compartments[size_t(a)];
    const auto* second = b == region::outside ? nullptr : &layout.compartments[size_t(b)];
    if (first.mesh || (second && second->mesh)) {
      const float sill = door.centre.GetY();
      const float lhs = std::max(0.0f, first.floor + ha - sill);
      const float rhs = std::max(0.0f, (second ? second->floor : 0.0f) + hb - sill);
      const float available_a = std::max(0.0f, va - first.volume_at(std::max(0.0f, sill - first.floor)));
      if (!second) {
        const float flow = (lhs - rhs) * 2.2f * tick_seconds;
        va -= std::clamp(flow, -std::max(0.0f, first.volume_at(layout.outer_water - first.floor) - va), available_a);
        return;
      }
      auto& vb = water[size_t(b)];
      const float available_b = std::max(0.0f, vb - second->volume_at(std::max(0.0f, sill - second->floor)));
      const float room_a = std::max(0.0f, first.volume_at(first.top - first.floor) - va);
      const float room_b = std::max(0.0f, second->volume_at(second->top - second->floor) - vb);
      const float flow = std::clamp((lhs - rhs) * 2.2f * tick_seconds, -std::min(available_b, room_a),
                                   std::min(available_a, room_b));
      va -= flow;
      vb += flow;
      return;
    }
    const float exchange_rate = (ha - hb) * 2.2f * tick_seconds;
    if (b == region::outside) {
      const auto equalize = (ha - hb) * layout.compartments[size_t(a)].area();
      va -= std::clamp(exchange_rate, std::min(0.0f, equalize), std::max(0.0f, equalize));
      return;
    }
    auto& vb = water[size_t(b)];
    // Limit a tick to equalization and conserve volume at the shared opening.
    const float equalize = (ha - hb) / (1 / layout.compartments[size_t(a)].area() + 1 / layout.compartments[size_t(b)].area());
    const float flow = std::clamp(exchange_rate, std::min(0.0f, equalize), std::max(0.0f, equalize));
    va -= flow;
    vb += flow;
  }

  bool powered(const std::vector<device>& feed) const {
    return std::ranges::all_of(feed, [&](const device kind) {
      switch (kind) {
        case device::reactor: return reactor_on;
        case device::relay: return relay_ok;
        case device::local: return local_ok;
        default: return false;
      }
    });
  }

  void advance_water() {
    for (size_t i = 0; i < layout.patches.size(); ++i) {
      const size_t area = size_t(layout.patches[i].owner);
      const auto& room = layout.compartments[area];
      const auto depth = layout.patches[i].aperture ? std::max(0.0f, layout.outer_water - room.floor) : layout.outer_water;
      const auto capacity = room.volume_at(depth);
      if (water[area] < capacity) water[area] = std::min(capacity, water[area] + inflow(i) * tick_seconds);
    }
    if (layout.pump && pump_on && powered(layout.pump_power)) {
      auto& volume = water[size_t(layout.pump->source)];
      volume = std::max(0.0f, volume - layout.pump->rate * tick_seconds);
    }
    const auto cycle = [&](const std::optional<lock_cycle>& lock, const bool fill) {
      if (!lock || open(lock->inner) || open(lock->outer)) return;
      const auto i = size_t(lock->chamber);
      const float goal = fill ? layout.compartments[i].volume_at(layout.outer_water) : 0.0f;
      water[i] += std::clamp(goal - water[i], -lock->rate * tick_seconds, lock->rate * tick_seconds);
    };
    cycle(layout.wet_lock, fill_requested);
    cycle(layout.dock_lock, false);
    for (size_t i = 0; i < layout.passages.size(); ++i) {
      const auto& door = layout.passages[i];
      if (shutters[i].IsInvalid() || door.kind == door_kind::door) exchange(door);
    }
  }

};

lab::lab(const boat_layout& layout) : data(std::make_unique<world>(layout)) {}
lab::~lab() = default;

void lab::step(const controls& input) {
  auto& w = *data;
  ++w.tick;
  w.advance_water();
  if (optic_ready())
    w.heading += std::clamp(w.desired_heading - w.heading, -.016f, .016f);

  if (input.crouch != w.low &&
      w.actor->SetShape(input.crouch ? w.crouching.GetPtr() : w.standing.GetPtr(), .041f, {}, {}, {}, {}, w.scratch))
    w.low = input.crouch;

  const auto gravity = w.physics.GetGravity();
  const auto place = w.layout.locate(feet());
  const float water = w.height(place);
  const float floor = size_t(place) < w.layout.compartments.size() ? w.layout.compartments[size_t(place)].floor : 0.0f;
  const float depth = water > 0 ? floor + water - feet().GetY() : 0.0f;
  const bool ladder = on_ladder();
  w.wet = depth > (w.wet ? .45f : .63f);
  const float speed = w.wet ? 1.5f : w.low ? 1.55f : 3.0f;
  const Vec3 direction = input.motion.LengthSq() > 1 ? input.motion.Normalized() : input.motion;
  auto velocity = direction * speed;
  if (ladder) velocity = direction * 1.65f;
  if (ladder && feet().GetY() >= w.layout.ladder_stop) velocity.SetY(std::min(0.0f, velocity.GetY()));
  if (!w.wet && !ladder) {
    const auto vertical = w.actor->GetGroundState() == JPH::CharacterBase::EGroundState::OnGround ?
      0.0f : w.actor->GetLinearVelocity().GetY();
    velocity.SetY(vertical + gravity.GetY() * tick_seconds);
  }
  w.actor->SetLinearVelocity(velocity);
  JPH::CharacterVirtual::ExtendedUpdateSettings step;
  step.mWalkStairsStepUp = Vec3::sZero();
  step.mStickToFloorStepDown = w.wet || ladder ? Vec3::sZero() : Vec3(0, -.18f, 0);
  w.actor->ExtendedUpdate(tick_seconds, w.wet || ladder ? Vec3::sZero() : gravity, step, {}, {}, {}, {}, w.scratch);
  const auto result = w.physics.Update(tick_seconds, 1, &w.scratch, &w.jobs);
  if (result != JPH::EPhysicsUpdateError::None)
    utils::error{}("PHY05: Jolt update flags {} at tick {}", uint32_t(result), w.tick);
}

bool lab::operated(const target item, const action operation) {
  auto& w = *data;
  if (item.kind == target_kind::door)
    return item.index < w.layout.passages.size() && operation == action::use && w.pass(passage(item.index));
  if (item.kind == target_kind::hull) {
    if (item.index >= w.cracks.size()) return false;
    const auto value = w.cracks[item.index];
    if (operation == action::damage && value < last_damage_stage) return w.set_damage(item.index, value + 1);
    if (operation == action::repair && value > 0) return w.set_damage(item.index, value - 1);
    return false;
  }

  const auto fault = [&](bool& working) {
    if (operation == action::use || (operation == action::repair) == working) return false;
    working = operation == action::repair;
    return true;
  };
  const auto toggle = [&](bool& active) {
    if (operation != action::use) return false;
    active = !active;
    return true;
  };
  if (item.index >= w.layout.devices.size() || !w.layout.devices[item.index]) return false;
  switch (device(item.index)) {
    case device::reactor: return toggle(w.reactor_on);
    case device::relay: return fault(w.relay_ok);
    case device::local: return fault(w.local_ok);
    case device::pump: return toggle(w.pump_on);
    case device::dock:
      if (!w.layout.dock_lock || w.open(w.layout.dock_lock->outer) ||
          location() == w.layout.passages[size_t(w.layout.dock_lock->outer)].b) return false;
      return toggle(w.latched);
    case device::dive_cycle:
      if (!w.layout.wet_lock || w.open(w.layout.wet_lock->inner) || w.open(w.layout.wet_lock->outer)) return false;
      return toggle(w.fill_requested);
    case device::light:
      return optic_ready() && toggle(w.lamp_on);
    case device::head: return fault(w.head_ok);
    case device::optics: return operation == action::use && optic_ready();
    case device::count: break;
  }
  return false;
}

std::optional<target> lab::aim(const Vec3 eye, const Vec3 direction) const {
  constexpr float reach = 2.35f;
  JPH::RayCastResult hit;
  const bool blocked = data->physics.GetNarrowPhaseQuery().CastRay({RVec3(eye), direction * reach}, hit);
  float best = reach + .15f;
  std::optional<target> result;
  const auto test = [&](const target item, const box& shape, const float pad) {
    const auto inverse = shape.rotation.Conjugated();
    const auto local_eye = inverse * (eye - shape.centre);
    const auto ray = inverse * direction;
    const auto half = shape.half + Vec3::sReplicate(pad);
    float near = 0;
    float far = reach;
    for (int axis = 0; axis < 3; ++axis) {
      if (std::abs(ray[axis]) < 1e-5f) {
        if (std::abs(local_eye[axis]) > half[axis]) return;
        continue;
      }
      const float a = (-half[axis] - local_eye[axis]) / ray[axis];
      const float b = (half[axis] - local_eye[axis]) / ray[axis];
      near = std::max(near, std::min(a, b));
      far = std::min(far, std::max(a, b));
    }
    if (near > far || near >= best || (blocked && near > hit.mFraction * reach + .12f)) return;
    best = near;
    result = item;
  };
  const auto& layout = data->layout;
  for (size_t i = 0; i < layout.devices.size(); ++i) {
    if (layout.devices[i]) test({target_kind::device, uint8_t(i)}, device_marker(device(i)), .02f);
  }
  for (size_t i = 0; i < layout.patches.size(); ++i) {
    test({target_kind::hull, uint8_t(i)}, layout.patches[i].panel, .04f);
  }
  for (size_t i = 0; i < layout.passages.size(); ++i) {
    test({target_kind::door, uint8_t(i)}, layout.passages[i].shutter(), .02f);
  }
  return result;
}

void lab::set_optic_heading(const float heading) {
  data->desired_heading = std::clamp(heading, -pi * .7f, pi * .7f);
}

std::span<const box> lab::fixtures() const { return data->layout.fixtures; }
Vec3 lab::feet() const { return Vec3(data->actor->GetPosition()); }
Vec3 lab::eye() const { return feet() + Vec3(0, data->low ? .84f : 1.59f, 0); }
box lab::cargo() const {
  auto shape = world::cargo();
  const auto& bodies = data->physics.GetBodyInterface();
  shape.centre = Vec3(bodies.GetPosition(data->cargo_id));
  shape.rotation = bodies.GetRotation(data->cargo_id);
  return shape;
}
box lab::hull_marker(const patch which) const {
  auto shape = data->layout.patches[size_t(which)].panel;
  if (const auto stage = damage(which)) shape.rgb = damage_colors[stage];
  return shape;
}
box lab::device_marker(const device which) const {
  auto mark = data->layout.devices[size_t(which)]->model;
  if (which == device::head) mark.rotation = Quat::sRotation(Vec3::sAxisY(), -optic_heading());
  return mark;
}
bool lab::crouched() const { return data->low; }
bool lab::grounded() const { return data->actor->GetGroundState() == JPH::CharacterBase::EGroundState::OnGround; }
bool lab::immersed() const { return data->wet; }
bool lab::on_ladder() const { return data->layout.ladder && data->layout.ladder->contains(feet()); }
region lab::location() const { return data->layout.locate(feet()); }
bool lab::opened(const passage which) const { return data->open(which); }
bool lab::docked() const { return data->latched; }
bool lab::filling() const { return data->fill_requested; }
bool lab::running(const device which) const {
  switch (which) {
    case device::reactor: return data->reactor_on;
    case device::relay: return data->reactor_on && data->relay_ok;
    case device::local: return data->reactor_on && data->local_ok;
    case device::pump: return data->layout.pump && data->powered(data->layout.pump_power) && data->pump_on;
    case device::dock: return docked();
    case device::dive_cycle: return filling();
    case device::optics: case device::head: return optic_ready();
    case device::light: return light();
    case device::count: break;
  }
  return false;
}
bool lab::needs_repair(const device which) const {
  switch (which) {
    case device::relay: return !data->relay_ok;
    case device::local: return !data->local_ok;
    case device::head: return !data->head_ok;
    default: return false;
  }
}

bool lab::optic_ready() const { return data->layout.devices[size_t(device::head)] && data->layout.devices[size_t(device::optics)] &&
  data->powered(data->layout.optic_power) && data->head_ok; }
bool lab::light() const { return optic_ready() && data->lamp_on; }
float lab::optic_heading() const { return data->heading; }
Vec3 lab::optic_pivot() const { return device_marker(device::head).centre; }
float lab::level(const region where) const { return data->height(where); }
uint8_t lab::damage(const patch which) const { return data->cracks[size_t(which)]; }
float lab::inflow(const patch which) const { return data->inflow(size_t(which)); }
uint64_t lab::tick() const { return data->tick; }

void verify_layout(const boat_layout& layout) {
  lab simulation(layout);
  for (int tick = 0; tick < 60; ++tick) {
    simulation.step();
  }
  const auto spawn_room = layout.locate(layout.spawn);
  if (!simulation.grounded() || simulation.location() != spawn_room)
    utils::error{}("PHY05 '{}': standing spawn did not settle on a floor in '{}'", layout.name, layout.region_name(spawn_room));

  size_t openings = 0;
  if (layout.imported_shell) {
    for (const auto& door : layout.passages) {
      if (door.a == door.b) continue;
      const auto centre = door.shutter().centre;
      auto offset = Vec3::sZero();
      offset.SetComponent(uint32_t(door.normal), .18f);
      const auto a = layout.locate(centre - offset);
      const auto b = layout.locate(centre + offset);
      if (!((a == door.a && b == door.b) || (a == door.b && b == door.a)))
        utils::error{}("PHY05 '{}': opening '{}' touches '{}' and '{}', expected '{}' and '{}'",
          layout.name, door.id, layout.region_name(a), layout.region_name(b), layout.region_name(door.a), layout.region_name(door.b));
      ++openings;
    }
  }
  size_t checked = 0;
  const auto probe = [&](const target expectation, const Vec3 point, const std::optional<repair_access>& access) {
    if (!access) return;
    for (const auto height : {1.59f, .84f}) {
      const auto eye = access->feet + Vec3(0, height, 0);
      const auto to_target = point - eye;
      if (to_target.IsNearZero()) continue;
      const auto hit = simulation.aim(eye, to_target.Normalized());
      if (hit && hit->kind == expectation.kind && hit->index == expectation.index) {
        ++checked;
        return;
      }
    }
    utils::error{}("PHY05 '{}': repair '{}' is out of reach from its access point on deck '{}'",
      layout.name, layout.name_of(expectation), layout.decks[access->deck].name);
  };
  for (size_t i = 0; i < layout.patches.size(); ++i) {
    const auto& hull = layout.patches[i];
    if (const auto& aperture = hull.aperture) {
      const auto centre = aperture->inset.centre;
      const Vec3 offset(aperture->inward_x * .18f, 0, 0);
      const auto interior = layout.locate(centre + offset);
      const auto exterior = layout.locate(centre - offset);
      if (interior != hull.owner || exterior != region::outside)
        utils::error{}("PHY05 '{}': damaged opening '{}' touches '{}' and '{}', expected '{}' and outside",
          layout.name, hull.id, layout.region_name(interior), layout.region_name(exterior), layout.region_name(hull.owner));
      ++openings;
    }
    probe({target_kind::hull, uint8_t(i)}, hull.panel.centre, hull.access);
  }
  for (size_t i = 0; i < layout.devices.size(); ++i) {
    const auto& item = layout.devices[i];
    if (item) probe({target_kind::device, uint8_t(i)}, simulation.device_marker(device(i)).centre, item->access);
  }
  std::cout << "PHY05: standing spawn, " << openings << " imported opening endpoints and "
            << checked << " declared repair sightlines verified\n";
}

}
