#pragma once

#include <memory>

#include "model_asset.h"

namespace devils_engine::pf11 {

class pose_player {
public:
  pose_player(const model& asset, uint32_t clip_number);
  ~pose_player();

  void sample(float time, std::span<glm::mat4> matrices, std::span<float> weights);
  bool uses_ozz() const noexcept;

private:
  struct ozz_state;
  const model& asset_;
  uint32_t clip_number_;
  std::vector<node_transform> locals_;
  std::unique_ptr<ozz_state> ozz_;
};

} // namespace devils_engine::pf11
