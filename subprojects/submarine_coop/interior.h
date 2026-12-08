#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string_view>

#include <glm/gtc/quaternion.hpp>

#include "devils_engine/aesthetics/common.h"

#include "cabin_geometry.h"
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

// One player's input for a tick. The cabin reads the body fields (movement, look, use and leave);
// the console turns the pointer fields into commands.
struct actor_input {
  float forward = 0;
  float right = 0;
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

// The local cabin as the simulation publishes it: a copy of the components (components.h) after each tick. The boat's
// equipment and the crew member are separate sections: the equipment belongs to the boat, the crew section to one player.
struct cabin_state {
  uint64_t tick = 0;
  ship_state ship;
  crew_state crew;
  glm::vec3 cargo_centre{0};
  glm::quat cargo_rotation{1, 0, 0, 0};
  bool cargo_aboard = true; // A crate that fell out of the cabin past cargo_lost_radius is gone.
  cabin_motion motion;

  helm command() const { return steer(ship.helm, ship.power, motion); }
};

glm::vec3 cargo_half_extent();

// The cabin's physics and rules over the components of the session's ECS world. It puts the equipment on the boat's
// entity and creates the crew member and the cargo crate; the world and the boat outlive the cabin.
class cabin {
public:
  cabin(const devils_engine::kinesis::runtime&, devils_engine::aesthetics::world& ecs,
        devils_engine::aesthetics::entityid_t boat, const cabin_motion& initial, float cargo_friction);
  ~cabin();

  // Commands come from the console of the crew member and are checked here against the reachable post.
  void step(const actor_input& input, std::span<const command> commands, const cabin_motion& motion);
  // Valid commands of the last step that the owner of the hull carries out, such as the docking clamp.
  std::span<const command> outside() const noexcept;
  void show_dock(dock_panel);
  void mark_port(glm::dvec3 position);
  void secure_helm();
  void update_hatch(bool open);
  actor_pose actor() const;
  void leave_actor();
  void board_actor(const actor_pose&);
  const cabin_state& state() const noexcept;
  devils_engine::aesthetics::entityid_t crew() const noexcept;
  devils_engine::aesthetics::entityid_t cargo() const noexcept;

private:
  struct world;
  std::unique_ptr<world> world_;
};

}
