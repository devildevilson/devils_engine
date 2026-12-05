#pragma once

#include <array>
#include <functional>
#include <vector>

#include "interior.h"

namespace submarine_coop::interior {

struct sonar_return {
  glm::vec2 uv;
  float strength;
  bool passive;
};

class sonar_history {
public:
  using trace = std::function<std::optional<glm::dvec3>(glm::vec3)>;

  void step(const cabin_state&, const trace& = {}, std::optional<glm::dvec3> beacon = {});
  float wave_radius(const cabin_state&) const;
  void visible(const cabin_state&, sonar_view, std::vector<sonar_return>&) const;

private:
  static constexpr uint64_t sweep_ticks = 36;
  static constexpr uint64_t persistence_ticks = 210;
  struct ping {
    uint64_t tick = 0;
    float range = 0;
    cabin_motion pose;
    std::array<std::vector<glm::dvec3>, 2> echoes;
  };
  // A sweep can occupy its slot until the latest return has finished fading.
  std::array<ping, 1 + (sweep_ticks + persistence_ticks) / (sweep_ticks + 1)> pings_;
  const ping& last_ping() const { return pings_[(next_ + pings_.size() - 1) % pings_.size()]; }
  size_t next_ = 0;
  bool was_active_ = false;
  bool ping_requested_ = false;
  size_t scale_ = 0;
  uint64_t listen_tick_ = 0;
  std::optional<glm::dvec3> signal_;
  cabin_motion listen_pose_;
};

}
