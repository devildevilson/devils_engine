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

optic_pose remote_view(const optics_system&);
surface optic_glass(const optic_pose&);

class cabin_mesh {
public:
  cabin_mesh();
  const vertices& update(const cabin_state&, const operator_state&, bool overview);
  const vertices& flange() const { return flange_; }
  const vertices& station_frame() const { return station_frame_; }

private:
  void draw_reticle(const crew_state&);

  vertices shell_;
  vertices overhead_;
  vertices frame_;
  vertices flange_;
  vertices station_frame_;
  std::vector<devils_engine::phy03::primitive_view::triangle> cargo_mesh_;
  std::vector<devils_engine::phy03::primitive_view::triangle> cargo_band_;
  std::vector<devils_engine::phy03::primitive_view::triangle> actor_mesh_;
};

class station_camera {
public:
  glm::vec3 eye(bool overview) const;
  glm::vec3 direction(bool overview) const;
  // Moves the eye towards the crew member's view or the focused post; the overview eye is fixed.
  void update(const cabin_state&, bool overview, float dt, float aspect);

private:
  inline static const glm::vec3 overview_eye{-4.2f, 7.6f, 5.6f};
  glm::vec3 eye_{-4, 1.59f, 0};
  glm::vec3 target_{-3, 1.59f, 0};
};

}
