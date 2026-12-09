#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>
#include <vector>

#include <glm/vec3.hpp>

#include "devils_engine/kinesis/bodies.h"
#include "devils_engine/kinesis/character.h"
#include "devils_engine/kinesis/world.h"

#include "boat_design.h"

// The boat's structure in its interior physics world (slice P2 of the PHY05 port, docs/SUBMARINE_COOP_SHIP.md): the
// bodies of the set (shell and decking, appendages, furniture, equipment, closed openings, damaged apertures, plating
// and casing pieces, deck sheets) and the PHY05 walk. Everything is in the set's frame: +Z forward, +Y up, floor at 0.
// The state that changes in a voyage lives in the components below on the boat's and the crew member's entities; the
// bodies are rebuilt from it. The water is boat_water.h; the ragdoll and swimming come with slice P4.
namespace submarine_coop::boat {

inline constexpr devils_engine::kinesis::object_layer fixture_layer = 0;
inline constexpr devils_engine::kinesis::object_layer cargo_layer = 1;
inline constexpr devils_engine::kinesis::object_layer actor_layer = 2;

// The interior world for one set: its layers and room for every body the set can have at once.
devils_engine::kinesis::world_desc interior_world(const boat_layout&, std::string_view name);
// Places of the structure in a body registry: every body hull_bodies can hold at once.
uint32_t structure_bodies(const boat_layout&);

// Components of the boat's entity. Their sizes come from the set; hull_bodies fills them at the start of a voyage.
struct hull_plating {
  std::vector<uint8_t> cells; // 2 bits a cell (plating), four cells a byte.
};
struct hull_casing {
  std::vector<uint8_t> faces; // 1: the casing triangle is whole.
};
struct hull_patches {
  std::vector<uint8_t> stages; // Damage stage of each repair patch (0..last_damage_stage).
};
struct boat_openings {
  std::vector<uint8_t> open; // 1: the opening has no shutter.
};
struct deck_sheets {
  std::vector<panel_state> state;
};

// The components of the boat's structure, taken once per tick.
struct hull_view {
  hull_plating& plating;
  hull_casing& casing;
  hull_patches& patches;
  boat_openings& openings;
  deck_sheets& sheets;
};

plating cell_state(const hull_plating&, tile);

// What a closing shutter, a lowered sheet or a weld must not cover: the crew and the loose bodies.
struct occupants {
  std::span<const devils_engine::kinesis::character* const> crew;
  std::span<const devils_engine::kinesis::body_handle> loose;
};

// What opens a lock door besides its interlock: the docking clamp, the dive lock's fill request and the water over the
// floor of each compartment with the depth a lock fills to (boat_water.h). Without levels every room is dry.
struct lock_conditions {
  bool docked = false;
  bool filling = false;
  std::span<const float> levels;
  std::span<const float> fill_goals;
  float tolerance = .05f;
};

struct collision_stats {
  size_t bodies = 0;
  size_t triangles = 0;
  size_t bytes = 0;
};

class hull_bodies {
public:
  // Starts the state of the components from the set (initial damage and hits, opening shutters, laid sheets) and puts
  // the bodies into the registry. The layout, the world and the registry outlive this object.
  hull_bodies(const boat_layout&, devils_engine::kinesis::world&, devils_engine::kinesis::body_registry&, const hull_view&);
  ~hull_bodies();
  hull_bodies(const hull_bodies&) = delete;
  hull_bodies& operator=(const hull_bodies&) = delete;

  const boat_layout& layout() const noexcept { return layout_; }

  // Operations of a crew member. A refusal (somebody stands there, the interlock holds) is false.
  bool cut(const hull_view&, tile);
  bool weld(const hull_view&, tile, const occupants&);
  bool damage_cell(const hull_view&, tile);
  bool toggle_opening(const hull_view&, passage, const occupants&, const lock_conditions&);
  bool turn_sheet(const hull_view&, size_t sheet, const occupants&);
  bool set_patch_stage(const hull_view&, size_t patch, uint8_t stage, const occupants&);
  // A jet from below tore a laid deck sheet off: it lies torn until somebody lays it again.
  void tear_sheet(const hull_view&, size_t sheet);

  // What a ray from the eye reaches within arm's length: a device, a repair patch, a door, a deck sheet or a plating
  // cell. A tool sees the plating through the decking.
  std::optional<target> aim(const hull_view&, Vec3 eye, Vec3 direction, bool tool) const;
  // The floor under a point: a ray down over the still structure.
  std::optional<float> floor_under(Vec3 at, float reach = 3) const;
  // The free path of water from a point: the still structure stops it, the deck sheets and the casing do not.
  float free_path(Vec3 from, Vec3 direction, float limit) const;
  const ladder_zone* ladder_at(Vec3 feet) const;
  // Whether a shape at this pose is free of the still structure (penetration within 2 cm).
  bool fits(const JPH::Shape*, Vec3 position, Quat rotation) const;
  collision_stats plating_collision() const;
  Vec3 gravity() const;
  const JPH::BodyInterface& bodies() const;

private:
  struct state;
  const boat_layout& layout_;
  std::unique_ptr<state> state_;
};

// The crew member's stance on the crew entity: crouched and the own vertical speed of a jump or a fall. The eye's offset
// fades after the body changed (stood up, crouched).
struct crew_stance {
  glm::vec3 eye_offset{0};
  float climb = 0;
  bool low = false;
};

// One tick of walking, in the set's frame: the wished direction (length up to 1), the crouch and jump keys, the velocity
// the walk carries besides (the slip after the hull's jolts) and the water over the floor under the crew member as a share
// of the neck depth (water_handling::neck_m): the deeper, the slower, down to `neck_mps`, and the lower the jump.
struct walk_input {
  Vec3 direction = Vec3::sZero();
  Vec3 carried = Vec3::sZero();
  bool crouch = false;
  bool jump = false;
  float immersion = 0;
};

inline constexpr float standing_eye = 1.59f;
inline constexpr float crouching_eye = .84f;

// The PHY05 walk: standing and crouching capsules, steps up to 0.45 m (0.25 m crouched), a 0.7 m jump, ladders without
// gravity. Swimming and the ragdoll come with slice P4.
class crew_walker {
public:
  crew_walker();
  devils_engine::kinesis::character_desc character(std::string_view name, const JPH::BodyFilter* filter) const;
  void step(devils_engine::kinesis::character&, crew_stance&, const walk_input&, const hull_bodies&,
            std::span<const devils_engine::kinesis::body_handle> pushed, devils_engine::kinesis::step_context&,
            const devils_engine::kinesis::body_registry&) const;
  static Vec3 eye(const devils_engine::kinesis::character&, const crew_stance&);

private:
  devils_engine::kinesis::shape_ref standing_;
  devils_engine::kinesis::shape_ref crouching_;
};

}
