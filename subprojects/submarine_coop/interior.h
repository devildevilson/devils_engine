#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <glm/gtc/quaternion.hpp>

#include "devils_engine/aesthetics/common.h"

#include "boat_crew.h"
#include "boat_hull.h"
#include "boat_water.h"
#include "cabin_geometry.h"
#include "fixture.h"
#include "frame.h"
#include "interior_station.h"
#include "devils_engine/kinesis/runtime.h"

namespace devils_engine::aesthetics { class world; }

namespace submarine_coop::interior {

struct actor_pose {
  glm::vec3 feet;
  glm::vec3 velocity;
  float heading;
  float pitch;
};

// One player's input for a tick. The cabin reads the body fields (movement, crouch and jump, look, use and leave);
// the console turns the pointer fields into commands.
struct actor_input {
  float forward = 0;
  float right = 0;
  bool crouch = false; // Held: the crew member stays crouched while it is down; a swimmer sinks.
  bool jump = false;
  bool rise = false; // The jump key held: a swimmer rises.
  bool fall = false; // Fall as the doll on purpose.
  float turn_delta = 0; // Radians, positive to starboard.
  float pitch_delta = 0;
  bool use = false;
  bool leave = false;
  glm::vec2 cursor_delta{0};
  bool primary = false;
  bool primary_held = false;
  bool repair = false;
  bool aim_held = false;
  bool optic_back = false;
};

// Where the optics look from in the cabin's axes: the external head and the periscope above the hull.
struct optic_mounts {
  glm::vec3 head{0};
  glm::vec3 periscope{0};
};

// The water as the crew member feels it: the water over the floor of each compartment (the set's order), the room of the
// feet and the water over the floor there, the pressure at the chest against the limit of the worn suit, out of action
// past it, and the pump and dive lock controls. `sea_depth` is the sea over the boat's floor.
struct water_readout {
  std::vector<float> levels;
  std::string room;
  float level = 0;
  float pressure = 0;
  float limit = 0;
  float sea_depth = 0;
  bool disabled = false;
  bool pump = true;
  bool fill = false;
};

// The dock lock's outer hatch, in the cabin's axes: the middle of its sill on the hull, the direction out of the boat
// (along an axis), across the hatch, its half width and clearance, and the seam: the plane, `collar` metres out of
// the hull, where the dock collar meets an outpost's hatch.
struct dock_hatch {
  glm::vec3 sill{0};
  glm::vec3 outward{0};
  glm::vec3 across{0};
  float half_width = 0;
  float clearance = 0;
  float collar = 0;

  glm::vec3 seam() const { return sill + outward * collar; }
  // How far past the seam (negative: short of it) the feet are, and whether they are within the hatch's width and on
  // its floor.
  float past_seam(glm::vec3 feet) const;
  bool in_collar(glm::vec3 feet, float floor_band) const;
};
// The collar's boxes while the boat is latched: a floor from `inside` metres in from the sill out past the seam (`reach`
// metres onto the outpost's side), the walls and, with `lintel`, the lintel between the hull and the seam. Cabin's axes.
// The outpost's walker cannot crouch and looks for the floor ahead: its world gets the collar without the lintel and
// with the floor deeper under the hull, and a crew member boarding under the lintel crouches.
std::vector<fixture> dock_collar(const dock_hatch&, float inside, float reach, bool lintel = true);
// The set's dock lock hatch, if it has a dock lock.
std::optional<dock_hatch> dock_hatch_of(const boat::boat_layout&);

// The crew member's body for drawing from outside, in the cabin's axes: the doll's limbs (lying, rising, or posed after the
// standing, crouching or swimming body), the stance, and the jet's force on the body this tick, N.
struct crew_figure {
  std::array<boat::limb_state, boat::limb_count> limbs{};
  boat::crew_mode mode = boat::crew_mode::upright;
  bool swimming = false;
  float force = 0;
};

// The local cabin as the simulation publishes it: a copy of the components (components.h) after each tick. The boat's
// equipment and the crew member are separate sections: the equipment belongs to the boat, the crew section to one player.
// The boat's structure (plating, doors, deck sheets) is read from the cabin directly (cabin::structure), not copied.
struct cabin_state {
  uint64_t tick = 0;
  ship_state ship;
  crew_state crew;
  bool crouched = false;
  crew_figure figure;
  // What of the boat's structure the crew member aims at when no post is under the eye: a door or a deck sheet.
  std::optional<boat::target> structure_aim;
  glm::vec3 cargo_centre{0};
  glm::quat cargo_rotation{1, 0, 0, 0};
  bool cargo_aboard = true; // A crate that fell out of the boat is gone.
  cabin_motion motion;
  optic_mounts optics;
  water_readout water;
  std::vector<std::string> suits; // Names of the suits the boat's locker holds.
  std::vector<uint8_t> lamps;      // The set's indicator lamps (its `indicators`), lit while their device runs.
  std::vector<fixture> collar;     // The dock collar's boxes while the boat is latched (dock_collar).

  helm command() const { return steer(ship.helm, ship.power, motion); }
};

// The boat's structure as the cabin holds it this tick, for drawing. `version` grows with every change of the plating,
// the casing, the doors or the deck sheets.
struct structure_view {
  const boat::boat_layout& layout;
  const boat::hull_plating& plating;
  const boat::hull_casing& casing;
  const boat::boat_openings& openings;
  const boat::deck_sheets& sheets;
  // Levels and jets of the water this tick (not part of `version`: they change every tick).
  const boat::water_model& water;
  uint64_t version = 0;
};

glm::vec3 cargo_half_extent();

// The cabin's physics and rules over the components of the session's ECS world: the boat set's structure (boat_hull.h) in
// the set's axes, turned into the cabin's axes for everything it publishes. It puts the equipment and the structure on
// the boat's entity and creates the crew member at the set's spawn and the cargo crate; the world, the boat and the set
// outlive the cabin.
class cabin {
public:
  cabin(const devils_engine::kinesis::runtime&, devils_engine::aesthetics::world& ecs,
        devils_engine::aesthetics::entityid_t boat, const boat::boat_layout&, const cabin_motion& initial,
        float cargo_friction);
  ~cabin();

  // Commands come from the console of the crew member and are checked here against the reachable post.
  void step(const actor_input& input, std::span<const command> commands, const cabin_motion& motion);
  // Valid commands of the last step that the owner of the hull carries out, such as the docking clamp.
  std::span<const command> outside() const noexcept;
  void show_dock(dock_panel);
  // The boat's dock lock, if the set has one.
  const std::optional<dock_hatch>& dock() const;
  // The collar holds the boat at an outpost or lets go: the dock lock's outer hatch may open only while latched; the
  // collar's floor and walls stand in the cabin's world meanwhile. Letting go needs the outer hatch shut.
  bool latch_dock(bool latched);
  // A blow from outside: the set's impact profile `profile` (by id) stamps the plating cell nearest to `point`, with
  // `direction` the run of a scrape. Cabin's axes. A set without that profile is a critical error.
  void strike(std::string_view profile, glm::vec3 point, glm::vec3 direction, uint32_t seed);
  void mark_port(glm::dvec3 position);
  void secure_helm();
  actor_pose actor() const;
  void leave_actor();
  void board_actor(const actor_pose&);
  const cabin_state& state() const noexcept;
  structure_view structure() const;
  devils_engine::aesthetics::entityid_t crew() const noexcept;
  devils_engine::aesthetics::entityid_t cargo() const noexcept;

private:
  struct world;
  std::unique_ptr<world> world_;
};

}
