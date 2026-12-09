#pragma once

#include <optional>
#include <vector>

#include "devils_engine/aesthetics/world.h"

#include "boat_design.h"
#include "console.h"
#include "screen_types.h"
#include "interior.h"
#include "simulation.h"
#include "sonar.h"

namespace submarine_coop {

// Where the cabin's origin (the set's origin on its floor) lies from the hull's centre, in the hull's axes: the hull's
// centre is the middle of the set's outer form.
glm::vec3 cabin_origin_of(const boat::boat_layout&);
// The hull's outer form for the world, from the set, around the hull's centre in the hull's axes.
std::vector<glm::vec3> hull_form_of(const boat::boat_layout&);

interior::cabin_motion cabin_sample(const hull_state& before, const hull_state& after, glm::vec3 cabin_origin);

// A side dock of a GN09 outpost for the boat's dock lock: the pose where the boat's collar seam meets the outpost's
// hatch (`mate`, the hull's centre and heading), a point off it to come from, and the outpost's beacon.
struct outpost_dock {
  launch_site mate;
  glm::dvec3 approach;
  glm::dvec3 beacon;
};

// The first outpost of the sectors around the start whose dock is on its side, mated to the boat's dock lock.
std::optional<outpost_dock> local_outpost(gn09_next::runtime&, uint64_t seed, const interior::dock_hatch&,
                                          glm::vec3 cabin_origin);
// Just off the dock, with a small offset and yaw error: where a docking test starts.
launch_site dock_approach(const outpost_dock&);

// One boat in GN09 with its cabin. With a dock the captain's DOCK captures the boat at it; the latched dock lock's outer
// hatch then opens onto the outpost, and a crew member walking out past the collar's seam walks in the outpost.
class voyage {
public:
  voyage(const devils_engine::kinesis::runtime&, gn09_next::runtime&, const boat::boat_layout&,
         const interior::cabin_sources&, uint64_t seed, const launch_site&, chunks::chunk_window,
         std::optional<outpost_dock> dock = std::nullopt);
  // A live tick takes the console's commands (its own and its panels'); a replayed tick takes the recorded ones instead
  // and drops the console's, which still follows the input.
  void tick(const interior::actor_input&, const std::vector<interior::command>* replayed = nullptr);
  // The post commands the last tick handed to the cabin.
  const std::vector<interior::command>& commands() const { return commands_; }
  glm::dvec3 to_world(glm::vec3 cabin_point) const;
  glm::vec3 to_cabin(glm::dvec3 world_point) const;
  glm::vec3 cabin_origin() const { return cabin_origin_; }
  const std::optional<outpost_dock>& dock() const { return dock_; }

private:
  // Declared first: the hull and the cabin are built from it.
  glm::vec3 cabin_origin_;

public:
  // The session's entities and components (components.h). Declared before the cabin: it keeps references into it.
  devils_engine::aesthetics::world ecs;
  devils_engine::aesthetics::entityid_t boat_entity;
  simulation boat;
  interior::cabin room;
  interior::sonar_history sonar;
  // The console of the local player. With remote players each client keeps its own. Its Lua panels send commands
  // from the frames of the renderer (cabin_screens), which this class does not draw.
  interior::console desk;

private:
  void step_cabin(const interior::actor_input&, const std::vector<interior::command>* replayed, const interior::cabin_motion&);

  void dock_cabin(const interior::cabin_motion&);
  void walk_outpost(const interior::actor_input&, const interior::cabin_motion&);

  glm::dvec3 beacon_;
  std::vector<interior::command> commands_;
  std::vector<interior::command> dropped_;
  std::optional<outpost_dock> dock_;
  bool release_pending_ = false;
};

}
