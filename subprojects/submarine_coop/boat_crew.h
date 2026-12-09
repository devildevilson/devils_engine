#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

#include <glm/gtc/quaternion.hpp>
#include <glm/vec3.hpp>

#include <Jolt/Jolt.h>
#include <Jolt/Physics/Ragdoll/Ragdoll.h>

#include "devils_engine/kinesis/bodies.h"
#include "devils_engine/kinesis/character.h"
#include "devils_engine/kinesis/prototype_doll.h"
#include "devils_engine/kinesis/world.h"

#include "boat_hull.h"
#include "boat_water.h"

// A crew member's body in the boat (slices P2 and P4 of the PHY05 port, docs/SUBMARINE_COOP_SHIP.md), in the set's frame:
// the PHY05 walk (standing and crouching capsules, steps, jump, ladders), the water on the body (the primary surge of a
// jet knocks down, a steady flow drifts by the body's state, a mouth pulls), the swimmer lying along the stroke, and the
// ragdoll: knocked down, out of action or fallen on purpose the crew member is the prototype doll of kinesis; it rises
// once it rests and a floor with water no higher than the neck is near, or comes up as a swimmer over deep water. The
// state that lasts between ticks is the crew_stance component; the character and the doll's bodies stay with the cabin.
namespace submarine_coop::boat {

inline constexpr float standing_eye = 1.59f;
inline constexpr float crouching_eye = .84f;

using limb = devils_engine::kinesis::prototype_doll::part;
inline constexpr size_t limb_count = devils_engine::kinesis::prototype_doll::part_count;

// Upright (walking, crouching, swimming), lying as the doll, or rising from it.
enum class crew_mode : uint8_t { upright, fallen, rising };

struct limb_state {
  glm::quat rotation{1, 0, 0, 0};
  glm::vec3 position{0};
};

// Component of a crew member: the stance and everything the next tick needs of the body besides the bodies themselves.
// The pose the doll rose from, the pelvis' and chest's last velocities (a sharp change is a blow), ticks of the last blow
// and of the next try to rise, the swimmer's head (+1 along the capsule, −1 back), the jet force on the body this tick.
struct crew_stance {
  std::array<limb_state, limb_count> rise_from{};
  std::array<glm::vec3, 4> core_motion{};
  uint64_t last_impact = 0;
  uint64_t next_try = 0;
  glm::vec3 eye_offset{0};
  glm::vec3 facing{0, 0, 1};
  float eye_tau = .12f;
  float climb = 0;
  float head = 1;
  float force = 0;
  float last_surge = 0; // The primary surge on the lying doll before the physics step, for its rest after it.
  int32_t stalled = 0;
  int32_t upright_hold = 0;
  int32_t quiet = 0;
  int32_t rise_age = 0;
  int32_t rise_length = 0;
  crew_mode mode = crew_mode::upright;
  bool low = false;
  bool swim = false;
  bool wet = false;
};

// One tick of a crew member, in the set's frame: the wished direction (length up to 1; a swimmer goes up and down too),
// the crouch and jump keys, falling on purpose, and the velocity the walk carries besides (the slip after the hull's
// jolts).
struct walk_input {
  Vec3 direction = Vec3::sZero();
  Vec3 carried = Vec3::sZero();
  bool crouch = false;
  bool jump = false;
  bool fall = false;
};

class crew_walker {
public:
  // What the walk reads and moves this tick. The tick numbers the blows of the doll.
  struct context {
    devils_engine::kinesis::world& space;
    devils_engine::kinesis::step_context& stepping;
    const devils_engine::kinesis::body_registry& registry;
    const hull_bodies& hull;
    const water_model& water;
    uint64_t tick;
  };

  crew_walker();
  devils_engine::kinesis::character_desc character(std::string_view name, const JPH::BodyFilter* filter) const;
  // The crew member's doll: it lives as long as the crew member and is in the world only while the crew member lies.
  JPH::Ref<JPH::Ragdoll> make_doll(JPH::PhysicsSystem&) const;

  // Before the world's physics step. `disabled`: out of action by pressure, the crew member falls and does not rise.
  void step(devils_engine::kinesis::character&, JPH::Ragdoll&, crew_stance&, const walk_input&,
            std::span<const devils_engine::kinesis::body_handle> pushed, bool disabled, const context&) const;
  // After the world's physics step: the lying doll's rest and the try to rise.
  void settle(devils_engine::kinesis::character&, JPH::Ragdoll&, crew_stance&, bool disabled, const context&) const;
  // The crew member comes into the world standing; where the standing body does not fit, crouched.
  void board(devils_engine::kinesis::character&, crew_stance&, const context&) const;
  // The crew member leaves the world (the cabin's actor goes): a lying doll is taken out of it.
  static void leave(JPH::Ragdoll&, crew_stance&);

  // The doll's limbs are bodies of `physics`, the world the doll was made in.
  static Vec3 eye(const JPH::PhysicsSystem& physics, const devils_engine::kinesis::character&, const JPH::Ragdoll&,
                  const crew_stance&);
  // Where the water pressure is felt: the chest standing, crouched or as the doll, the swimmer's centre.
  static Vec3 chest(const JPH::PhysicsSystem& physics, const devils_engine::kinesis::character&, const JPH::Ragdoll&,
                    const crew_stance&);
  // The feet: under the pelvis of the doll, under the swimmer's centre.
  static Vec3 feet(const JPH::PhysicsSystem& physics, const devils_engine::kinesis::character&, const JPH::Ragdoll&,
                   const crew_stance&);
  // The limbs for drawing: the doll lying, blending into the body's pose rising, the body's pose otherwise.
  std::array<limb_state, limb_count> pose(const JPH::PhysicsSystem& physics, const devils_engine::kinesis::character&,
                                          const JPH::Ragdoll&, const crew_stance&) const;
  // The limbs of a lying doll in the world; empty otherwise.
  static std::span<const JPH::BodyID> limbs(const JPH::Ragdoll&, const crew_stance&);

private:
  struct member;
  std::array<limb_state, limb_count> body_pose(const devils_engine::kinesis::character&, const crew_stance&) const;
  devils_engine::kinesis::shape_ref standing_;
  devils_engine::kinesis::shape_ref crouching_;
  JPH::RefConst<JPH::Shape> swimming_;
  JPH::Ref<JPH::RagdollSettings> recipe_;
};

}
