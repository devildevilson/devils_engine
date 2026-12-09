#pragma once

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

// One boat in GN09 with its cabin. Docking at an outpost waits for the boat set's lock (slice P5 of the PHY05 port):
// until then the voyage has no dock.
class voyage {
public:
  voyage(const devils_engine::kinesis::runtime&, gn09_next::runtime&, const boat::boat_layout&,
         const interior::cabin_sources&, uint64_t seed, const launch_site&, chunks::chunk_window);
  void tick(const interior::actor_input&);
  glm::dvec3 to_world(glm::vec3 cabin_point) const;
  glm::vec3 to_cabin(glm::dvec3 world_point) const;
  glm::vec3 cabin_origin() const { return cabin_origin_; }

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
  void step_cabin(const interior::actor_input&, const interior::cabin_motion&);

  glm::dvec3 beacon_;
  std::vector<interior::command> commands_;
};

}
