#pragma once

#include "devils_engine/playground/chunk_viewer.h"

#include "simulation.h"

namespace submarine_coop {

class chase_camera {
public:
  explicit chase_camera(const simulation&, float elevation = .27f);
  chunks::controlled_view frame(const devils_engine::playground::camera_motion&);

private:
  struct face {
    std::array<glm::vec3, 3> points;
    glm::vec3 paint;
  };

  void append_box(glm::vec3 low, glm::vec3 high, glm::vec3 paint);

  const simulation& boat_;
  std::vector<face> faces_;
  float orbit_ = .43f;
  float elevation_;
};

}
