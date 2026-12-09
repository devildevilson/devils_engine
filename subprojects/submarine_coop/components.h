#pragma once

#include <array>
#include <cstdint>
#include <optional>

#include <glm/gtc/quaternion.hpp>
#include <glm/vec3.hpp>

#include "devils_engine/aesthetics/serialization.h"
#include "devils_engine/aesthetics/world.h"
#include "devils_engine/kinesis/bodies.h"
#include "devils_engine/utils/serial_glm.h"

#include "boat_hull.h"
#include "boat_water.h"
#include "ship.h"

// Components of the session's aesthetics::world (decisions of the author, 2026-12-08):
// - the boat: each system of its equipment (ship.h) is a component of the boat's entity, plus the cabin's clock. Posts
//   and nodes become entities of their own with the PHY05 compartments;
// - a crew member: an entity with the components below (one crew member for now, more come with the network);
// - the cargo crate: an entity with its pose and the handle of its body.
// - the boat's structure from its set (boat_hull.h): plating cells, casing, damage stages of the repairs, open doors and
//   deck sheets, on the boat's entity; a crew member's stance (crouch, own vertical speed) on the crew entity.
// - the water (boat_water.h): the volume in each compartment, the memory of the sources' surges and the leaks' cells,
//   the pump switch and the dive lock's fill request on the boat; the worn suit and the pressure exposure on the crew.
// The physics (the cabin's Jolt world, its body registry, the actor's character) stays with the cabin; a loose body is
// bound to its entity by a physical_body component. cabin_state is the copy of these
// components the cabin publishes after each tick. Every component except the tick's input and the body handle is registered for the world
// snapshot (aesthetics::serial).
namespace submarine_coop::interior {

using devils_engine::aesthetics::entityid_t;
using boat::boat_openings;
using boat::compartment_water;
using boat::crew_pressure;
using boat::water_controls;
using boat::water_memory;
using boat::crew_stance;
using boat::deck_sheets;
using boat::hull_casing;
using boat::hull_patches;
using boat::hull_plating;

struct cabin_clock {
  uint64_t tick = 0;
};

// Where the crew member stands and looks. The cabin's character moves the feet; the eye, the view and grounded follow.
struct crew_body {
  glm::vec3 feet{0};
  glm::vec3 eye{0};
  glm::vec3 view_direction{1, 0, 0};
  float heading = 0;
  float pitch = 0;
  bool grounded = false;
  bool aboard = true;
};

// The post the crew member aims at and the one they operate; remote: looking through an optic from that post.
struct crew_post {
  station_id aimed_at = station_id::none;
  station_id focused = station_id::none;
  bool remote = false;
  // A door or a deck sheet of the boat under the eye when no post is (boat_hull.h target, the set's numbering).
  std::optional<boat::target> structure;
};

struct crew_pockets {
  std::array<uint8_t, 2> items{};
};

// The crew member's motion between ticks in the cabin's axes: the walking velocity, the slip after the hull's jolts, the
// vertical speed and where the feet stood when the crew member took the post.
struct crew_motion {
  glm::vec3 locomotion{0};
  glm::vec3 slip{0};
  glm::vec3 work_feet{0};
  float fall_speed = 0;
};

struct cargo_body {
  glm::quat rotation{1, 0, 0, 0};
  glm::vec3 centre{0};
  bool aboard = true; // A crate that fell out of the cabin past the lost radius is gone.
};

// The entity's body in the cabin's body registry; empty once the body is removed. Not in the snapshot: a handle names a
// body of this run's registry, and restoring the physics from a snapshot is not built yet.
struct physical_body {
  devils_engine::kinesis::body_handle handle;
};

SERIALIZABLE_COMPONENT(helm_system)
SERIALIZABLE_COMPONENT(power_system)
SERIALIZABLE_COMPONENT(sonar_system)
SERIALIZABLE_COMPONENT(radio_system)
SERIALIZABLE_COMPONENT(breaker_box)
SERIALIZABLE_COMPONENT(status_display)
SERIALIZABLE_COMPONENT(locker_system)
SERIALIZABLE_COMPONENT(optics_system)
SERIALIZABLE_COMPONENT(airlock_system)
SERIALIZABLE_COMPONENT(cabin_clock)
SERIALIZABLE_COMPONENT(crew_body)
SERIALIZABLE_COMPONENT(crew_post)
SERIALIZABLE_COMPONENT(crew_work)
SERIALIZABLE_COMPONENT(crew_pockets)
SERIALIZABLE_COMPONENT(crew_motion)
SERIALIZABLE_COMPONENT(cargo_body)
SERIALIZABLE_COMPONENT(hull_plating)
SERIALIZABLE_COMPONENT(hull_casing)
SERIALIZABLE_COMPONENT(hull_patches)
SERIALIZABLE_COMPONENT(boat_openings)
SERIALIZABLE_COMPONENT(deck_sheets)
SERIALIZABLE_COMPONENT(crew_stance)
SERIALIZABLE_COMPONENT(compartment_water)
SERIALIZABLE_COMPONENT(water_memory)
SERIALIZABLE_COMPONENT(water_controls)
SERIALIZABLE_COMPONENT(crew_pressure)

}
