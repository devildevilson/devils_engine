#pragma once

#include <vector>

#include "devils_engine/aesthetics/world.h"

#include "console.h"
#include "screen_types.h"
#include "interior.h"
#include "simulation.h"
#include "sonar.h"

namespace submarine_coop {

inline const glm::vec3 cabin_origin{0, -1.30f, 0};

interior::cabin_motion cabin_sample(const hull_state& before, const hull_state& after);

struct outpost_dock {
  launch_site mate;
  glm::dvec3 approach;
  glm::dvec3 beacon;
};

std::optional<outpost_dock> local_outpost(gn09_next::runtime&, uint64_t seed);
launch_site dock_approach(const outpost_dock&);

class voyage {
public:
  voyage(const devils_engine::kinesis::runtime&, gn09_next::runtime&, const interior::cabin_sources&, uint64_t seed, const launch_site&,
         chunks::chunk_window, std::optional<outpost_dock> dock = std::nullopt);
  void tick(const interior::actor_input&);
  glm::dvec3 to_world(glm::vec3 cabin_point) const;
  glm::vec3 to_cabin(glm::dvec3 world_point) const;
  const std::optional<outpost_dock>& dock() const { return dock_; }

  // The session's entities and components (components.h). Declared first: the cabin keeps references into it.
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
  std::optional<outpost_dock> dock_;
  bool release_pending_ = false;
};

class voyage_replay {
public:
  interior::actor_input next(const voyage&);
  uint64_t cut_tick() const { return cut_tick_; }

private:
  size_t waypoint_ = 0;
  uint64_t start_tick_ = 0;
  uint64_t cut_tick_ = 0;
  glm::dvec3 start_position_{0};
};

class docking_replay {
public:
  interior::actor_input next(const voyage&);
  bool complete() const { return complete_; }
  double walk_distance() const { return walk_distance_; }

private:
  size_t to_helm_ = 0;
  size_t to_hatch_ = 0;
  uint32_t walk_ticks_ = 0;
  double walk_distance_ = 0;
  bool docked_ = false;
  bool complete_ = false;
};

}
