#pragma once

#include "console.h"
#include "interior.h"
#include "primitive_view.h"

namespace submarine_coop::interior {

using vertices = std::vector<devils_engine::phy03::primitive_view::vertex>;

struct optic_pose {
  glm::vec3 eye;
  glm::vec3 direction;
};

optic_pose remote_view(const optics_system&, const optic_mounts&);
surface optic_glass(const optic_pose&);

// The cabin drawn from the boat set (the plating by cell state, the deck, the furniture, the equipment, closed doors and
// deck sheets) and from the published state (the crate, the crew member in the overview, the reticle, the posts'
// equipment). The structure's mesh is rebuilt only when its version changes.
class cabin_mesh {
public:
  cabin_mesh();
  const vertices& update(const cabin_state&, const structure_view&, const operator_state&, bool overview);

private:
  void build_structure(const structure_view&, bool overview);
  void draw_reticle(const crew_state&, bool aiming);
  void draw_lamps(const structure_view&, const interior::cabin_state&);
  void draw_figure(const interior::crew_figure&, glm::vec3 feet);
  void draw_water(const structure_view&);

  vertices structure_;
  std::optional<uint64_t> built_version_;
  bool built_overview_ = false;
  vertices frame_;
  std::vector<devils_engine::phy03::primitive_view::triangle> cargo_mesh_;
  std::vector<devils_engine::phy03::primitive_view::triangle> cargo_band_;
  std::vector<devils_engine::phy03::primitive_view::triangle> actor_mesh_;
  std::vector<devils_engine::phy03::primitive_view::triangle> lamp_mesh_;
  std::array<std::vector<devils_engine::phy03::primitive_view::triangle>, boat::limb_count> limb_meshes_;
};

class station_camera {
public:
  glm::vec3 eye(bool overview) const;
  glm::vec3 direction(bool overview) const;
  // Moves the eye towards the crew member's view or the focused post; the overview eye is fixed.
  void update(const cabin_state&, bool overview, float dt, float aspect);

private:
  inline static const glm::vec3 overview_eye{-13.0f, 15.0f, 11.0f};
  inline static const glm::vec3 overview_target{1.0f, 0.0f, 0.0f};
  glm::vec3 eye_{-4, 1.59f, 0};
  glm::vec3 target_{-3, 1.59f, 0};
};

}
