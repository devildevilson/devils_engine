#pragma once

#include "frames.h"

#include <Jolt/Jolt.h>
#include <Jolt/Physics/PhysicsSystem.h>

#include "devils_engine/kinesis/world.h"

namespace devils_engine::phy04 {

constexpr JPH::ObjectLayer fixed_layer = 0;
constexpr JPH::ObjectLayer hull_layer = 1;
constexpr JPH::ObjectLayer dynamic_layer = 2;
constexpr float continuity_tolerance = .0002f;

// Worlds stepped one after another on the same thread share one kinesis::step_context.
struct physics_world {
  kinesis::world space;
  JPH::PhysicsSystem& system = space.system();

  // `frame` — начало мира в большом мире; без него мир живёт в своих координатах (отсек).
  explicit physics_world(std::string_view name, std::optional<kinesis::chunk_frame> frame = std::nullopt);
  JPH::BodyInterface& bodies() { return system.GetBodyInterface(); }
  const JPH::BodyInterface& bodies() const { return system.GetBodyInterface(); }

  JPH::BodyID add(const JPH::Shape* shape, JPH::RVec3Arg position, bool moving);
  void step(kinesis::step_context& context);
};

body_state read_body(const JPH::BodyInterface& bodies, JPH::BodyID id);
void accumulate(continuity& error, const body_state& first, const body_state& second);
void require_continuous(const continuity& error, std::string_view event);

}
